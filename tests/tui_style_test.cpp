#include "tui_style.hpp"

#include <gtest/gtest.h>

#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>

namespace mitten::tui {
namespace {

using namespace ftxui;

TEST(TuiStyle, EchoUsesDefaultColorsAndPrefixHintsHaveAHighlight) {
  const auto previous_palette = Terminal::ColorSupport();
  for (const auto palette : {Terminal::Palette1, Terminal::Palette16, Terminal::Palette256, Terminal::TrueColor}) {
    SCOPED_TRACE(palette);
    Terminal::SetColorSupport(palette);
    const bool extended = palette >= Terminal::Palette256;

    Screen echo(1, 1);
    Render(echo, text("s") | style(StyleRole::EchoStatus));
    EXPECT_EQ(echo.CellAt(0, 0).foreground_color, Color::Default);
    EXPECT_EQ(echo.CellAt(0, 0).background_color, Color::Default);
    EXPECT_FALSE(echo.CellAt(0, 0).inverted);
    EXPECT_TRUE(echo.CellAt(0, 0).bold);

    Screen hints(1, 1);
    Render(hints, text("k") | style(StyleRole::HintLabel) | style(StyleRole::PrefixHints));
    EXPECT_EQ(hints.CellAt(0, 0).foreground_color, extended ? Color(Color::Grey11) : Color::Default);
    EXPECT_EQ(hints.CellAt(0, 0).background_color, extended ? Color(Color::Grey93) : Color::Default);
    EXPECT_EQ(hints.CellAt(0, 0).inverted, !extended);
    EXPECT_TRUE(hints.CellAt(0, 0).bold);
  }
  Terminal::SetColorSupport(previous_palette);
}

}  // namespace
}  // namespace mitten::tui
