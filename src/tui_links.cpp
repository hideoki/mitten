#include <algorithm>
#include <cstdlib>
#include <utility>

#include "interactive_command.hpp"
#include "tui_app.hpp"

namespace mitten::tui {
namespace {

std::expected<void, std::string> open_in_pager(std::string_view cwd, const std::filesystem::path& file,
                                              std::optional<unsigned> line, std::span<const std::string> pager_args) {
  AgentCommand command;
  std::string_view executable;
  if (pager_args.empty()) {
    const auto* configured = std::getenv("PAGER");
    std::string_view pager = configured ? configured : "";
    const auto start = pager.find_first_not_of(" \t");
    pager = start == std::string_view::npos ? "less" : pager.substr(start);
    executable = pager.substr(0, pager.find_first_of(" \t"));
    command.argv = {"/bin/sh", "-c", std::string(pager) + " \"$@\"", "mitten-pager"};
  } else {
    executable = pager_args.front();
    command.argv.assign(pager_args.begin(), pager_args.end());
  }
  if (line && std::filesystem::path(executable).filename() == "less") {
    command.argv.push_back("+" + std::to_string(*line));
  }
  command.argv.push_back(file.string());
  return run_interactive_command(std::move(command), "Pager", {}, cwd);
}

}  // namespace

void Tui::update_link_openers() {
  for (auto& failure : link_openers_.take_failures()) {
    if (failure.operation == 0) {
      binding_notice_ = std::move(failure.message);
      continue;
    }
    const auto view = std::ranges::find_if(views_, [&](const auto& entry) {
      return entry.second.link_operation == failure.operation;
    });
    if (view == views_.end()) continue;
    if (view->second.link_browser) {
      view->second.link_browser->error = std::move(failure.message);
    } else if (view->first == active_handle_) {
      binding_notice_ = std::move(failure.message);
    }
  }
}

std::expected<void, std::string> Tui::run_external(std::vector<std::string> argv, bool terminal, std::string cwd,
                                                   std::uint64_t operation) {
  AgentCommand command{.argv = std::move(argv), .env = {}};
  if (!terminal) return link_openers_.open(std::move(command), cwd, operation);
  std::expected<void, std::string> result;
  with_external_terminal([&] { result = run_interactive_command(std::move(command), "External opener", {}, cwd); });
  return result;
}

void Tui::launch(const ExternalOpener& launcher) {
  if (!active_handle_ || active_session().cwd().empty()) {
    binding_notice_ = "Launcher requires a session working directory";
    return;
  }
  const auto context = snippet_context();
  auto argv = launcher.command;
  for (auto& arg : std::span(argv).subspan(1)) {
    auto expanded = expand_prompt_snippet({.text = std::move(arg), .form = {}}, context);
    if (!expanded || expanded->contains('\0')) {
      binding_notice_ = expanded ? "Invalid launcher argument" : std::move(expanded.error());
      return;
    }
    arg = std::move(*expanded);
  }
  if (auto result = run_external(std::move(argv), launcher.terminal, std::string(context.cwd), 0); !result)
    binding_notice_ = std::move(result.error());
}

void Tui::handle_links(const ftxui::Event& event) {
  using namespace ftxui;
  auto& browser = *active_view().link_browser;
  if (event == Event::Escape || event == Event::CtrlC) {
    active_view().link_browser.reset();
    return;
  }
  const int reply_start = static_cast<int>(browser.links.reply_start);
  if (event == Event::Tab) {
    browser.selected += browser.all ? -reply_start : reply_start;
    browser.all = !browser.all;
    browser.selected = std::clamp(browser.selected, 0, std::max(0, static_cast<int>(browser.choices().size()) - 1));
    browser.error.clear();
    return;
  }

  const auto links = browser.choices();
  if (links.empty()) return;
  const int selected =
      move_selection(event, browser.selected, static_cast<int>(links.size()), std::max(1, (pane_height_ - 1) / 2));
  if (selected != browser.selected) {
    browser.selected = selected;
    browser.error.clear();
  }
  if (event == Event::Return) {
    const auto link = links[browser.selected];
    const auto handle = active_handle_;
    const auto operation = ++link_operation_;
    active_view().link_operation = operation;
    const auto cwd = std::string(active_session().cwd());
    const auto open_external = [&](std::vector<std::string> argv, bool terminal) {
      return run_external(std::move(argv), terminal, cwd, operation);
    };
    const auto open_target = [&]() -> std::expected<void, std::string> {
      if (const auto* url = std::get_if<std::string>(&link.target)) {
        return open_external(desktop_open_command(settings_.open_url_command, *url), false);
      }
      const auto& target = std::get<MarkdownFileTarget>(link.target);
      std::error_code error;
      const auto file = std::filesystem::canonical(std::filesystem::path(cwd) / target.path, error);
      const auto status = error ? std::filesystem::file_status{} : std::filesystem::status(file, error);
      if (error || (!std::filesystem::is_directory(status) && !std::filesystem::is_regular_file(status))) {
        return std::unexpected("Could not open a file or directory at " + target.path.string());
      }
      if (std::filesystem::is_directory(status)) {
        const auto& rule = settings_.directory_opener;
        const auto args = rule ? std::span<const std::string>(rule->command) : std::span<const std::string>{};
        return open_external(desktop_open_command(args, file.string()), rule && rule->terminal);
      }
      if (!target.line) {
        if (const auto* rule = settings_.file_opener(target.path)) {
          return open_external(desktop_open_command(rule->command, file.string()), rule->terminal);
        }
      }
      std::expected<void, std::string> result;
      with_external_terminal([&] { result = open_in_pager(cwd, file, target.line, settings_.pager); });
      return result;
    };
    auto opened = open_target();
    if (auto found = views_.find(handle);
        found != views_.end() && found->second.link_operation == operation && found->second.link_browser) {
      found->second.link_browser->error = opened ? std::string{} : std::move(opened.error());
    }
  }
}

ftxui::Element Tui::render_links(int width) const {
  using namespace ftxui;
  const auto& browser = *active_view().link_browser;
  const auto title = browser.all ? "Links · entire conversation" : "Links · current reply";
  Elements view{text(fit_head(title, width)) | style(StyleRole::Heading)};
  int menu_height = pane_height_ - 1;
  if (!browser.error.empty() && menu_height > 1) {
    view.push_back(text(fit_head(display_text(browser.error, false), width)) | style(StyleRole::Warning));
    --menu_height;
  }
  if (menu_height > 0) {
    const auto links = browser.choices();
    std::vector<Row> rows;
    for (const auto& link : links) {
      const auto* url = std::get_if<std::string>(&link.target);
      std::string type;
      std::string target;
      std::string label = link.label;
      if (url) {
        type = link.image ? "[Web image] " : "[Web] ";
        target = *url;
        if (label.empty()) label = target;
      } else {
        const auto& file = std::get<MarkdownFileTarget>(link.target);
        type = file.path.filename().empty() ? "[Directory] " : link.image ? "[Image] " : "[Path] ";
        target = file.path.string();
        if (file.line) target += ':' + std::to_string(*file.line);
        if (label.empty()) label = file.path.filename().empty() ? target : file.path.filename().string();
      }
      rows.push_back({fit_head(type + display_text(label, false), width)});
      rows.push_back({fit_tail(display_text(target, false), width), StyleRole::Secondary});
    }
    if (rows.empty()) rows.push_back({"No links found", StyleRole::Secondary});
    view.push_back(render_menu(rows, menu_height, links.empty() ? -1 : browser.selected * 2, 2));
  }
  return vbox(std::move(view));
}

}  // namespace mitten::tui
