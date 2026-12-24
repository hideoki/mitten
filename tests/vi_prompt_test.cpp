#include "vi_prompt.hpp"

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

namespace mitten::tui {
namespace {

bool continuation(char ch) { return (static_cast<unsigned char>(ch) & 0xc0) == 0x80; }

// Types keys as the prompt does: insertion and erasure happen outside the engine. "\x1b" is Escape.
struct Editor {
  std::string text;
  int cursor = 0;
  std::string reg = "REG";
  ViPrompt vi;

  explicit Editor(std::string_view initial) : text(initial) { vi.escape(draft()); }

  ViPrompt::Draft draft() { return {text, cursor, reg}; }

  ViAction type(std::string_view keys) {
    auto action = ViAction::None;
    for (std::size_t at = 0; at < keys.size();) {
      auto end = at + 1;
      while (end < keys.size() && continuation(keys[end])) ++end;
      const auto glyph = keys.substr(at, end - at);
      at = end;
      if (glyph == "\x1b") {
        vi.escape(draft());
      } else if (!vi.inserting()) {
        action = vi.key(glyph, draft());
      } else if (glyph == "\b") {
        int start = cursor - 1;
        while (continuation(text[start])) --start;
        text.erase(start, cursor - start);
        cursor = start;
      } else {
        text.insert(cursor, glyph);
        cursor += static_cast<int>(glyph.size());
      }
    }
    return action;
  }
};

struct Case {
  std::string_view text;
  std::string_view keys;
  std::string_view expected;
  int cursor;
};

// These results match Vim 9.1.
void expect_edits(const std::vector<Case>& cases) {
  for (const auto& [text, keys, expected, cursor] : cases) {
    SCOPED_TRACE(testing::Message() << text << " <- " << keys);
    Editor editor(text);
    editor.type(keys);
    EXPECT_EQ(editor.text, expected);
    EXPECT_EQ(editor.cursor, cursor);
  }
}

TEST(ViPrompt, MovesByGlyphWordLineAndMatch) {
  constexpr std::string_view WORDS = "foo bar.baz  qux";
  constexpr std::string_view LINES = "one two\n\n  three";
  expect_edits({
      {"a猫b", "ll", "a猫b", 4},
      {"a猫b", "$h", "a猫b", 1},
      {WORDS, "ww", WORDS, 7},
      {WORDS, "3w", WORDS, 8},
      {WORDS, "W", WORDS, 4},
      {WORDS, "$b", WORDS, 13},
      {WORDS, "ee", WORDS, 6},
      {WORDS, "$ge", WORDS, 10},
      {WORDS, "fa;", WORDS, 9},
      {WORDS, "$Fb;,", WORDS, 8},
      {WORDS, "ta;", WORDS, 8},
      {LINES, "$jj", LINES, 15},
      {LINES, "4ljj", LINES, 13},
      {LINES, "G", LINES, 11},
      {LINES, "G0", LINES, 9},
      {LINES, "Ggg", LINES, 0},
      {LINES, "}", LINES, 8},
      {"f(a, [b])", "%", "f(a, [b])", 8},
      {"漢字とカナ。", "w", "漢字とカナ。", 6},
      {"漢字とカナ。", "3w", "漢字とカナ。", 15},
  });
}

TEST(ViPrompt, AppliesOperatorsToMotionsAndTextObjects) {
  expect_edits({
      {"foo bar baz", "dw", "bar baz", 0},
      {"foo bar baz", "d2w", "baz", 0},
      {"foo bar baz", "2dw", "baz", 0},
      {"foo bar baz", "wdb", "bar baz", 0},
      {"foo bar baz", "de", " bar baz", 0},
      {"foo bar baz", "wD", "foo ", 3},
      {"foo bar baz", "cwnew\x1b", "new bar baz", 2},
      {"foo bar baz", "wcaw\x1b", "foo baz", 3},
      {"foo bar baz", "wwdaw", "foo bar", 6},
      {"foo bar\nbaz", "wdw", "foo \nbaz", 3},
      {"one\ntwo\nthree", "dd", "two\nthree", 0},
      {"one\ntwo\nthree", "Gdd", "one\ntwo", 4},
      {"one\ntwo\nthree", "dj", "three", 0},
      {"one\ntwo\nthree", "Gdj", "one\ntwo\nthree", 8},
      {"one\ntwo\nthree", "jccnew\x1b", "one\nnew\nthree", 6},
      {"say \"hello world\" now", "ci\"bye\x1b", "say \"bye\" now", 7},
      {"say \"hello world\" now", "da\"", "say now", 4},
      {"call(a, (b))", "fadi(", "call()", 5},
      {"call(a, (b))", "fada(", "call", 3},
      {"f {\n  body\n}", "jdi{", "f {\n}", 4},
      {"a\nb\n\nc", "dap", "c", 0},
      {"abc", "d\x1bl", "abc", 1},
      {"abc", "dzx", "abc", 0},
  });
}

TEST(ViPrompt, EditsCharactersAndPutsTheRegister) {
  expect_edits({
      {"a猫b", "lx", "ab", 1},
      {"abcd", "2x", "cd", 0},
      {"abcd", "xp", "bacd", 1},
      {"abcd", "2rZ", "ZZcd", 1},
      {"abcd", "9rZ", "abcd", 0},
      {"abcd", "2~", "ABcd", 2},
      {"one\n  two", "J", "one two", 3},
      {"one\ntwo", "yyp", "one\none\ntwo", 4},
      {"one\ntwo", "ddP", "one\ntwo", 0},
      {"one two", "wyw0P", "twoone two", 2},
      {"one two", "\"_dwP", "REGtwo", 2},
      {"\tab", "x", "ab", 0},
  });
}

TEST(ViPrompt, RepeatsAndUndoesWholeCommands) {
  expect_edits({
      {"a b c d", "dw..", "d", 0},
      {"a b c d", "dw2.", "d", 0},
      {"one two three", "cwx\x1bw.", "x x three", 2},
      {"one", "A!\x1b..", "one!!!", 5},
      {"one", "3ix\x1b", "xxxone", 2},
      {"one", "2onew\x1b", "one\nnew\nnew", 10},
      {"a\nb\nc\nd", "Vjd.", "", 0},
      {"one two", "dwxu", "two", 0},
      {"one two", "dwxuu", "one two", 0},
      {"one two", "dwxuu\x12", "two", 0},
      {"one two", "cwnew words\x1bu", "one two", 0},
      {"one two", "dwux\x12", "ne two", 0},
  });
}

TEST(ViPrompt, SelectsCharactersAndLines) {
  expect_edits({
      {"foo bar baz", "wved", "foo  baz", 4},
      {"foo bar baz", "wviwcnew\x1b", "foo new baz", 6},
      {"foo bar baz", "eevbod", "foo  baz", 4},
      {"one\ntwo\nthree", "Vjd", "three", 0},
      {"one\ntwo", "vjJ", "one two", 3},
      {"abc", "vlU", "ABc", 0},
      {"abc", "v\x1bx", "bc", 0},
  });

  Editor editor("one\ntwo");
  editor.type("jV");
  EXPECT_EQ(editor.vi.mode(), ViPrompt::Mode::VisualLine);
  EXPECT_EQ(editor.vi.selection(editor.text, editor.cursor), (std::pair{4, 7}));
  editor.type("v");
  EXPECT_EQ(editor.vi.selection(editor.text, editor.cursor), (std::pair{4, 5}));
}

TEST(ViPrompt, ReportsPendingKeysAndClipboardYanks) {
  Editor editor("one two");
  editor.type("\"+2y");
  EXPECT_EQ(editor.vi.pending(), "\"+2y");
  editor.type("w");
  EXPECT_EQ(editor.vi.pending(), "");
  EXPECT_EQ(editor.vi.take_clipboard(), "one two");
  EXPECT_FALSE(editor.vi.take_clipboard());
}

TEST(ViPrompt, LeavesHistoryPagingAndViewsToTheApplication) {
  Editor single("draft");
  EXPECT_EQ(single.type("k"), ViAction::HistoryOlder);
  EXPECT_EQ(single.type("j"), ViAction::HistoryNewer);
  EXPECT_EQ(single.type("gg"), ViAction::FirstPage);
  EXPECT_EQ(single.type("G"), ViAction::LastPage);
  EXPECT_EQ(single.type("dk"), ViAction::None);
  EXPECT_EQ(single.text, "draft");
  EXPECT_EQ(single.type("ZZ"), ViAction::Quit);
  EXPECT_EQ(single.type("gx"), ViAction::Links);

  Editor lines("a\nb");
  EXPECT_EQ(lines.type("j"), ViAction::None);
  EXPECT_EQ(lines.type("j"), ViAction::HistoryNewer);
  EXPECT_EQ(lines.type("gg"), ViAction::None);
}

TEST(ViPrompt, UndoesAReplacementByTheApplication) {
  Editor editor("");
  editor.type("idraft\x1b");
  editor.text = "recalled";
  editor.type("u");
  EXPECT_EQ(editor.text, "draft");
}

}  // namespace
}  // namespace mitten::tui
