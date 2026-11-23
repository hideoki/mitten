#include <algorithm>
#include <cstdlib>
#include <utility>

#include "interactive_command.hpp"
#include "tui_app.hpp"

namespace mitten::tui {
namespace {

std::expected<void, std::string> open_in_pager(std::string_view cwd, const MarkdownFileLink& link,
                                               std::span<const std::string> pager_args) {
  std::error_code error;
  const auto file = std::filesystem::canonical(std::filesystem::path(cwd) / link.path, error);
  if (error || !std::filesystem::is_regular_file(file, error)) {
    return std::unexpected("Could not open a regular file at " + link.path.string());
  }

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
  if (link.line && std::filesystem::path(executable).filename() == "less") {
    command.argv.push_back("+" + std::to_string(*link.line));
  }
  command.argv.push_back(file.string());
  return run_interactive_command(std::move(command), "Pager", {}, cwd);
}

}  // namespace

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
    const auto operation = ++active_view().pager_operation;
    std::expected<void, std::string> opened;
    const auto cwd = std::string(active_session().cwd());
    with_external_terminal([&] { opened = open_in_pager(cwd, link, settings_.pager); });
    if (auto found = views_.find(handle);
        found != views_.end() && found->second.pager_operation == operation && found->second.link_browser) {
      found->second.link_browser->error = opened ? std::string{} : std::move(opened.error());
    }
  }
}

ftxui::Element Tui::render_links(int width) const {
  using namespace ftxui;
  const auto& browser = *active_view().link_browser;
  const auto title = browser.all ? "Links · entire conversation" : "Links · current reply";
  Elements view{text(fit_head(title, width)) | color(ACCENT) | bold};
  int menu_height = pane_height_ - 1;
  if (!browser.error.empty() && menu_height > 1) {
    view.push_back(text(fit_head(display_text(browser.error, false), width)) | color(ATTENTION));
    --menu_height;
  }
  if (menu_height > 0) {
    const auto links = browser.choices();
    std::vector<Row> rows;
    for (const auto& link : links) {
      auto path = link.path.string();
      if (link.line) path += ':' + std::to_string(*link.line);
      rows.push_back(
          {fit_head(display_text(link.label.empty() ? link.path.filename().string() : link.label, false), width)});
      rows.push_back({fit_tail(display_text(path, false), width), MUTED});
    }
    if (rows.empty()) rows.push_back({"No file links found", MUTED});
    view.push_back(render_menu(rows, menu_height, links.empty() ? -1 : browser.selected * 2, 2));
  }
  return vbox(std::move(view));
}

}  // namespace mitten::tui
