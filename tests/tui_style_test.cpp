#include "tui_style.hpp"

#include <gtest/gtest.h>

#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>
#include <span>

#include "session_time.hpp"
#include "tui_glyphs.hpp"

namespace mitten::tui {
namespace {

using namespace ftxui;

TEST(SessionTime, FormatsElapsedWholeUnitsAndRejectsInvalidDates) {
  const std::optional<std::string> timestamp{"2025-01-01T00:00:00Z"};
  const auto start = mitten::tui::activity_time(timestamp).value().first;
  for (const auto& [seconds, expected] : std::vector<std::pair<int, std::string_view>>{{-1, "now"},
                                                                                       {59, "now"},
                                                                                       {60, "1m"},
                                                                                       {3599, "59m"},
                                                                                       {3600, "1h"},
                                                                                       {86399, "23h"},
                                                                                       {86400, "1d"},
                                                                                       {31535999, "364d"},
                                                                                       {31536000, "1y"}}) {
    EXPECT_EQ(mitten::tui::relative_age(timestamp, start + seconds), expected);
  }
  EXPECT_EQ(mitten::tui::relative_age({}, start), "-");
  EXPECT_EQ(mitten::tui::relative_age("2025-02-30T01:00:00Z", start), "-");
}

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
