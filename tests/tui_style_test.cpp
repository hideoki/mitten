#include "tui_style.hpp"

#include <gtest/gtest.h>

#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>

namespace mitten::tui {
namespace {

using namespace ftxui;

TEST(TuiStyle, StatusAndHintsUsePairedColorsOrReverseVideo) {
  const auto previous_palette = Terminal::ColorSupport();
  for (const auto palette : {Terminal::Palette1, Terminal::Palette16, Terminal::Palette256, Terminal::TrueColor}) {
    SCOPED_TRACE(palette);
    Terminal::SetColorSupport(palette);
    const bool extended = palette >= Terminal::Palette256;

    Screen status(3, 1);
    Render(status, hbox({text("c"), text("m") | style(StyleRole::StatusSettings),
                         text("!") | style(StyleRole::StatusAttention)}) |
                       style(StyleRole::StatusBar));
    for (int x = 0; x < status.dimx(); ++x) {
      EXPECT_EQ(status.CellAt(x, 0).background_color, extended ? Color(Color::Grey93) : Color::Default);
      EXPECT_EQ(status.CellAt(x, 0).inverted, !extended);
    }
    EXPECT_EQ(status.CellAt(0, 0).foreground_color, extended ? Color(Color::Grey11) : Color::Default);
    EXPECT_EQ(status.CellAt(1, 0).foreground_color, extended ? Color(Color::DeepSkyBlue4) : Color::Default);
    EXPECT_EQ(status.CellAt(2, 0).foreground_color, extended ? Color(Color::DarkRedBis) : Color::Default);
    EXPECT_TRUE(status.CellAt(2, 0).bold);

    Screen hints(1, 1);
    Render(hints, text("k") | style(StyleRole::HintLabel) | style(StyleRole::PrefixHints));
    EXPECT_EQ(hints.CellAt(0, 0).foreground_color, status.CellAt(0, 0).foreground_color);
    EXPECT_EQ(hints.CellAt(0, 0).background_color, status.CellAt(0, 0).background_color);
    EXPECT_EQ(hints.CellAt(0, 0).inverted, !extended);
    EXPECT_TRUE(hints.CellAt(0, 0).bold);
  }
  Terminal::SetColorSupport(previous_palette);
}

}  // namespace
}  // namespace mitten::tui
