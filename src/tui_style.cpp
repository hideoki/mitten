#include "tui_style.hpp"

#include <ftxui/screen/terminal.hpp>
#include <utility>

namespace mitten::tui {
namespace {

using namespace ftxui;

struct Appearance {
  Color foreground = Color::Default;
  Color background = Color::Default;
  bool bold = false;
  bool dim = false;
  bool inverted = false;
};

Appearance resolve(StyleRole role, bool extended_palette) {
  switch (role) {
    case StyleRole::Plain:
    case StyleRole::AgentReply:
      return {};
    case StyleRole::Secondary:
    case StyleRole::Thinking:
      return {.dim = true};
    case StyleRole::Heading:
    case StyleRole::PromptMarker:
      return {.foreground = Color::CyanLight, .bold = true};
    case StyleRole::Action:
    case StyleRole::ToolStatus:
    case StyleRole::Spinner:
    case StyleRole::RunningBuffer:
      return {.foreground = Color::CyanLight};
    case StyleRole::Warning:
    case StyleRole::ActivityRunning:
      return {.foreground = Color::YellowLight};
    case StyleRole::Error:
    case StyleRole::DiffRemoved:
      return {.foreground = Color::RedLight};
    case StyleRole::ActivitySucceeded:
    case StyleRole::DiffAdded:
      return {.foreground = Color::GreenLight};
    case StyleRole::ActivitySummarySucceeded:
      return {.foreground = Color::Yellow};
    case StyleRole::UserMessage:
      if (extended_palette) return {.foreground = Color::Grey93, .background = Color::Grey15};
      return {};
    case StyleRole::PromptPreview:
      if (extended_palette) return {.foreground = Color::Cyan2, .background = Color::Grey15};
      return {};
    case StyleRole::ToolAction:
    case StyleRole::StatusLabel:
    case StyleRole::HintLabel:
      return {.bold = true};
    case StyleRole::Selection:
    case StyleRole::SearchMatch:
      return {.inverted = true};
    case StyleRole::StatusBar:
    case StyleRole::PrefixHints:
      if (extended_palette) return {.foreground = Color::Grey11, .background = Color::Grey93};
      return {.inverted = true};
    case StyleRole::StatusSettings:
      if (extended_palette) return {.foreground = Color::DeepSkyBlue4};
      return {};
    case StyleRole::StatusDirectory:
      if (extended_palette) return {.foreground = Color::DarkGreen};
      return {};
    case StyleRole::StatusAttention:
      if (extended_palette) return {.foreground = Color::DarkRedBis, .bold = true};
      return {.bold = true};
  }
  std::unreachable();
}

}  // namespace

ftxui::Decorator style(StyleRole role, bool emphasized) {
  return [role, emphasized](Element element) {
    const auto palette = Terminal::ColorSupport();
    const auto appearance = resolve(role, palette >= Terminal::Palette256);
    if (appearance.foreground != Color::Default && palette != Terminal::Palette1)
      element |= color(appearance.foreground);
    if (appearance.background != Color::Default) element |= bgcolor(appearance.background);
    if (appearance.bold || emphasized) element |= bold;
    if (appearance.dim) element |= dim;
    if (appearance.inverted) element |= inverted;
    return element;
  };
}

}  // namespace mitten::tui
