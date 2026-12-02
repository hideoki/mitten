#include "tui_style.hpp"

#include <gtest/gtest.h>

#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>
#include <span>

#include "tui_glyphs.hpp"

namespace mitten::tui {
namespace {

using namespace ftxui;

TEST(TuiGlyphs, AnimationGlyphsOccupyOneColumn) {
  for (const auto line : {glyph::PROMPT_HEADER_SEPARATOR, glyph::PROMPT_TRANSITION, glyph::PROMPT_WAITING,
                          glyph::PROMPT_ERROR}) {
    EXPECT_EQ(string_width(line), 1) << line;
  }
  for (const auto frames : {std::span<const std::string_view>{glyph::SPINNER_BRAILLE},
                            std::span<const std::string_view>{glyph::SPINNER_LINE},
                            std::span<const std::string_view>{glyph::SPINNER_CIRCLE}}) {
    for (const auto frame : frames) EXPECT_EQ(string_width(frame), 1) << frame;
  }
}

TEST(TuiStyle, EchoUsesDefaultColors) {
  const auto previous_palette = Terminal::ColorSupport();
  for (const auto palette : {Terminal::Palette1, Terminal::Palette16, Terminal::Palette256, Terminal::TrueColor}) {
    SCOPED_TRACE(palette);
    Terminal::SetColorSupport(palette);
    Screen echo(1, 1);
    Render(echo, text("s") | style(StyleRole::EchoStatus));
    EXPECT_EQ(echo.CellAt(0, 0).foreground_color, Color::Default);
    EXPECT_EQ(echo.CellAt(0, 0).background_color, Color::Default);
    EXPECT_FALSE(echo.CellAt(0, 0).inverted);
    EXPECT_TRUE(echo.CellAt(0, 0).bold);
  }
  Terminal::SetColorSupport(previous_palette);
}

}  // namespace
}  // namespace mitten::tui
