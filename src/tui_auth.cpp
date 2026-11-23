#include <unistd.h>

#include <algorithm>
#include <utility>

#include "tui_app.hpp"
#include "tui_view.hpp"

namespace mitten::tui {
namespace {

bool valid_terminal_method(const acp_v1::AuthMethod& method) {
  if (method.args && std::ranges::any_of(*method.args, [](const auto& arg) { return arg.contains('\0'); })) {
    return false;
  }
  return !method.env || std::ranges::all_of(*method.env, [](const auto& entry) {
    const auto& [name, value] = entry;
    return !name.empty() && !name.contains('=') && !name.contains('\0') && !value.contains('\0');
  });
}

std::string json_string(const std::string& value) { return glz::write_json(value).value_or("\"<unprintable>\""); }

}  // namespace

bool Tui::terminal_auth_available(const AgentCommand& command) {
  if (command.argv.empty()) return false;
  const auto program = std::filesystem::path(command.argv.front()).filename().string();
  constexpr std::string_view wrappers[] = {"ash",  "bash",   "busybox",    "csh",   "dash",  "doas", "docker",
                                           "env",  "fish",   "ksh",        "login", "mosh",  "node", "nu",
                                           "perl", "podman", "powershell", "pwsh",  "rsh",   "ruby", "sh",
                                           "ssh",  "su",     "sudo",       "tcsh",  "xargs", "zsh"};
  return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) && !std::ranges::contains(wrappers, program) &&
         !program.starts_with("python");
}

void Tui::authenticate(std::string_view id) {
  auto& interaction = *interaction_view();
  const auto& snapshot = *interaction.snapshot;
  const auto& methods = snapshot.auth_methods();
  if (id.empty()) {
    std::string text;
    for (const auto& method : methods) {
      if (method.type == "terminal" && !valid_terminal_method(method)) continue;
      if (!text.empty()) text += '\n';
      text += "M-x auth " + display_text(method.id, false) + "  " + display_text(method.name, false);
      if (method.type == "terminal") text += " (terminal)";
      if (method.description) text += "  " + display_text(*method.description, false);
    }
    say(text.empty() ? "Sign in with the agent outside mitten, then use M-x restart-agent." : std::move(text));
    return;
  }

  const auto method = std::ranges::find(methods, id, &acp_v1::AuthMethod::id);
  if (method == methods.end() || method->type != "terminal" || !snapshot.can_authenticate()) {
    auto result = manager_.command(snapshot.target(), [&](auto& session) { session.authenticate(id); });
    if (!result) report_auth_review(std::move(result.error()));
  } else if (!valid_terminal_method(*method)) {
    report_auth_review("The agent provided invalid terminal sign-in arguments or environment variables.");
  } else {
    auto command = manager_.connection_command(snapshot.target());
    if (!command || command->argv.empty()) {
      report_auth_review("The session connection changed.");
      return;
    }
    interaction.auth_review = AuthReview{*method, std::move(*command)};
  }
}

std::vector<const acp_v1::AuthMethod*> Tui::catalog_auth_methods() const {
  const auto& snapshot = session_browser_->snapshot;
  std::vector<const acp_v1::AuthMethod*> methods;
  if (snapshot && snapshot->catalog_only() && snapshot->state() == State::AuthenticationRequired) {
    for (const auto& method : snapshot->auth_methods()) {
      if (method.type != "terminal" || valid_terminal_method(method)) methods.push_back(&method);
    }
  }
  return methods;
}

void Tui::report_auth_review(std::string message) {
  if (session_browser_) {
    session_browser_->error = std::move(message);
  } else {
    say(std::move(message));
  }
}

void Tui::handle_auth_review(const ftxui::Event& event) {
  using ftxui::Event;
  auto& interaction = *interaction_view();
  auto& review = *interaction.auth_review;
  const auto page = std::max(1, pane_height_ - 1);
  if (event == Event::PageUp) review.top = std::max(0, review.top - page);
  if (event == Event::PageDown) review.top = std::min(review.bottom, review.top + page);
  if (event == Event::Escape || event == Event::CtrlC || event == Event::Character('n')) {
    interaction.auth_review.reset();
    return;
  }
  if (event != Event::Character('y') || !review.reviewed) return;

  AgentCommand command{review.command.argv, review.command.env};
  if (const auto& args = review.method.args) {
    command.argv.insert(command.argv.end(), args->begin(), args->end());
  }
  if (review.method.env) {
    for (const auto& [name, value] : *review.method.env) command.env.insert_or_assign(name, value);
  }
  interaction.auth_review.reset();

  const auto target = interaction.snapshot->target();
  if (auto reserved = manager_.begin_terminal_auth(target); !reserved) {
    report_auth_review(std::move(reserved.error()));
    return;
  }
  std::expected<void, std::string> result;
  with_external_terminal([&] { result = run_interactive_command(std::move(command), "Terminal sign-in"); });
  auto reopened = manager_.finish_terminal_auth(target, result.has_value());
  if (!result) {
    report_auth_review(std::move(result.error()));
    return;
  }
  if (!reopened) {
    report_auth_review(std::move(reopened.error()));
    return;
  }
  if (!session_browser_) {
    restart_session_ = std::move(*reopened);
    say("Terminal sign-in completed. Reconnecting to the agent.");
  }
}

ftxui::Element Tui::render_auth_review(int width) {
  auto& review = *interaction_view()->auth_review;
  std::vector<Row> rows;
  wrap(rows, "Run terminal sign-in for " + review.method.name, width, ACCENT, true);
  if (review.method.description) wrap(rows, *review.method.description, width);
  wrap(rows, json_string(review.command.argv.front()), width, ftxui::Color::Default, false, "Program  ");
  if (review.method.args && !review.method.args->empty()) {
    rows.push_back({"Additional arguments", ACCENT, true});
    for (const auto& arg : *review.method.args) wrap(rows, json_string(arg), width);
  }
  if (review.method.env && !review.method.env->empty()) {
    rows.push_back({"Environment overrides", ACCENT, true});
    for (const auto& [name, value] : *review.method.env) {
      const bool sensitive = name.ends_with("_TOKEN") || name.ends_with("_KEY") || name.ends_with("_PASSWORD") ||
                             name.ends_with("_SECRET");
      wrap(rows, json_string(name) + " = " + (sensitive ? "<hidden>" : json_string(value)), width);
    }
  }
  review.bottom = last_page(rows.size(), pane_height_);
  review.top = std::clamp(review.top, 0, review.bottom);
  review.reviewed = review.top == review.bottom || review.reviewed;
  return render_rows(rows, review.top, pane_height_);
}

}  // namespace mitten::tui
