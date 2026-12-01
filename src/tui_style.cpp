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
  bool underlined = false;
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
      return {.foreground = Color::CyanLight, .bold = true};
    case StyleRole::PromptDirectory:
      return {.foreground = Color::YellowLight, .bold = true};
    case StyleRole::PromptBranch:
      return {.foreground = Color::GreenLight};
    case StyleRole::PromptMarker:
      return {.foreground = Color::GreenLight, .bold = true};
    case StyleRole::Action:
    case StyleRole::ToolStatus:
    case StyleRole::Spinner:
    case StyleRole::RunningBuffer:
      return {.foreground = Color::CyanLight};
    case StyleRole::Warning:
    case StyleRole::ActivityRunning:
      return {.foreground = Color::YellowLight};
    case StyleRole::Permission:
      return {.foreground = Color::YellowLight, .bold = true};
    case StyleRole::Elicitation:
      return {.foreground = Color::MagentaLight, .bold = true};
    case StyleRole::Error:
    case StyleRole::DiffRemoved:
      return {.foreground = Color::RedLight};
    case StyleRole::ActivitySucceeded:
    case StyleRole::ReadyBuffer:
    case StyleRole::DiffAdded:
      return {.foreground = Color::GreenLight};
    case StyleRole::UserMessage:
      if (extended_palette) return {.foreground = Color::Grey93, .background = Color::Grey15};
      return {};
    case StyleRole::PromptPreview:
      if (extended_palette) return {.foreground = Color::Cyan2, .background = Color::Grey15};
      return {};
    case StyleRole::SettingsAgent:
      return {.foreground = Color::Cyan};
    case StyleRole::SettingsModel:
    case StyleRole::PendingBuffer:
      return {.foreground = Color::BlueLight};
    case StyleRole::SettingsSpeed:
      return {.foreground = Color::Yellow};
    case StyleRole::SettingsReview:
      return {.foreground = Color::Magenta};
    case StyleRole::ToolAction:
    case StyleRole::EchoStatus:
    case StyleRole::PromptActivity:
    case StyleRole::HelpCommand:
    case StyleRole::ActivitySummaryLabel:
      return {.bold = true};
    case StyleRole::Selection:
    case StyleRole::SearchMatch:
      return {.inverted = true};
    case StyleRole::MarkdownLink:
      return {.foreground = Color::BlueLight, .underlined = true};
    case StyleRole::HintDescription:
      if (extended_palette) return {.foreground = Color::Grey66};
      return {.foreground = Color::GrayLight};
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
    if (appearance.underlined) element |= underlined;
    return element;
  };
}

}  // namespace mitten::tui
