#include "vi_prompt.hpp"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/string_internal.hpp>

namespace mitten::tui {
namespace {

constexpr int MAX_COUNT = 9999;
constexpr std::size_t MAX_INSERTED_BYTES = 1024 * 1024;
constexpr std::size_t MAX_UNDO = 100;
constexpr std::string_view REDO = "\x12";

int size_of(std::string_view text) { return static_cast<int>(text.size()); }

bool is_control(char ch) { return static_cast<unsigned char>(ch) < 0x20; }

// FTXUI joins a zero-width control character such as a tab to its neighbor. Here it is a glyph of its own.
int next(std::string_view text, int pos) {
  if (pos >= size_of(text)) return size_of(text);
  if (is_control(text[pos])) return pos + 1;
  const int end = static_cast<int>(ftxui::GlyphNext(text, pos));
  const auto control = std::ranges::find_if(text.substr(pos, end - pos), is_control);
  return pos + static_cast<int>(control - text.substr(pos, end - pos).begin());
}

int previous(std::string_view text, int pos) {
  if (pos <= 0) return 0;
  if (static_cast<unsigned char>(text[pos - 1]) < 0x80) return pos - 1;
  return static_cast<int>(ftxui::GlyphPrevious(text, pos));
}

int glyph_count(std::string_view text) {
  int count = 0;
  for (int at = 0; at < size_of(text); at = next(text, at)) ++count;
  return count;
}

// The start of the code point that contains the byte at `pos`.
int glyph_start(std::string_view text, int pos) {
  while (pos > 0 && pos < size_of(text) && (static_cast<unsigned char>(text[pos]) & 0xc0) == 0x80) --pos;
  return pos;
}

int line_start(std::string_view text, int pos) {
  if (pos == 0) return 0;
  const auto newline = text.rfind('\n', pos - 1);
  return newline == text.npos ? 0 : static_cast<int>(newline + 1);
}

int line_end(std::string_view text, int pos) { return static_cast<int>(std::min(text.find('\n', pos), text.size())); }

// The last glyph of the line, or the line start when the line is empty.
int line_last(std::string_view text, int pos) {
  const int end = line_end(text, pos);
  return std::max(line_start(text, pos), previous(text, end));
}

int first_nonblank(std::string_view text, int pos) {
  const int end = line_end(text, pos);
  pos = line_start(text, pos);
  while (pos < end && (text[pos] == ' ' || text[pos] == '\t')) ++pos;
  return pos;
}

bool blank_line(std::string_view text, int pos) { return line_start(text, pos) == line_end(text, pos); }

// Counts a tab, which has no width of its own here, as one column.
int glyph_width(std::string_view text, int pos) {
  return std::max(1, ftxui::string_width(text.substr(pos, next(text, pos) - pos)));
}

int column_of(std::string_view text, int pos) {
  int column = 0;
  for (int at = line_start(text, pos); at < pos; at = next(text, at)) column += glyph_width(text, at);
  return column;
}

int at_column(std::string_view text, int pos, int column) {
  const int last = line_last(text, pos);
  pos = line_start(text, pos);
  int width = 0;
  while (pos < last) {
    width += glyph_width(text, pos);
    if (width > column) break;
    pos = next(text, pos);
  }
  return pos;
}

// Word classes follow Vim, which also separates Japanese text where the script changes.
int glyph_class(std::string_view text, int pos, bool big) {
  std::size_t end{};
  std::uint32_t code{};
  if (pos >= size_of(text) || !ftxui::EatCodePoint(text, pos, &end, &code)) return 0;
  if (code == ' ' || code == '\t' || code == '\n' || code == '\r' || code == 0xa0 || code == 0x3000) return 0;
  if (big) return 2;
  if (code < 0x80) {
    const bool word =
        (code >= '0' && code <= '9') || (code >= 'A' && code <= 'Z') || (code >= 'a' && code <= 'z') || code == '_';
    return word ? 2 : 1;
  }
  const auto in = [code](std::uint32_t first, std::uint32_t last) { return code >= first && code <= last; };
  if (in(0x80, 0xbf) || in(0x2000, 0x206f) || in(0x3001, 0x3020) || in(0xff01, 0xff0f) || in(0xff1a, 0xff20) ||
      in(0xff3b, 0xff40) || in(0xff5b, 0xff65))
    return 1;
  if (in(0x3040, 0x309f)) return 3;
  if (in(0x30a0, 0x30ff) || in(0xff66, 0xff9f)) return 4;
  if (in(0x3400, 0x4dbf) || in(0x4e00, 0x9fff) || in(0xf900, 0xfaff) || in(0x20000, 0x3ffff)) return 5;
  if (in(0xac00, 0xd7a3)) return 6;
  if (in(0x2190, 0x2bff) || in(0x1f000, 0x1faff)) return 7;
  return 2;
}

int run_end(std::string_view text, int pos, bool big) {
  const int kind = glyph_class(text, pos, big);
  const int end = line_end(text, pos);
  while (pos < end && glyph_class(text, pos, big) == kind) pos = next(text, pos);
  return pos;
}

int run_start(std::string_view text, int pos, bool big) {
  const int kind = glyph_class(text, pos, big);
  const int start = line_start(text, pos);
  while (pos > start && glyph_class(text, previous(text, pos), big) == kind) pos = previous(text, pos);
  return pos;
}

// An empty line is a word. With `stop_at_line_end`, trailing space at the end of a line is not crossed.
int word_forward(std::string_view text, int pos, bool big, bool stop_at_line_end) {
  if (glyph_class(text, pos, big))
    pos = run_end(text, pos, big);
  else if (blank_line(text, pos) && stop_at_line_end)
    return next(text, pos);
  else
    pos = next(text, pos);
  while (pos < size_of(text) && !glyph_class(text, pos, big)) {
    if (text[pos] == '\n' && stop_at_line_end) break;
    if (blank_line(text, pos)) break;
    pos = next(text, pos);
  }
  return pos;
}

int word_backward(std::string_view text, int pos, bool big) {
  pos = previous(text, pos);
  while (pos > 0 && !glyph_class(text, pos, big) && !blank_line(text, pos)) pos = previous(text, pos);
  return glyph_class(text, pos, big) ? run_start(text, pos, big) : pos;
}

int word_end(std::string_view text, int pos, bool big) {
  int target = next(text, pos);
  while (target < size_of(text) && !glyph_class(text, target, big)) target = next(text, target);
  if (target >= size_of(text)) return line_last(text, size_of(text));
  return previous(text, run_end(text, target, big));
}

int word_end_backward(std::string_view text, int pos, bool big) {
  if (glyph_class(text, pos, big)) pos = run_start(text, pos, big);
  pos = previous(text, pos);
  while (pos > 0 && !glyph_class(text, pos, big) && !blank_line(text, pos)) pos = previous(text, pos);
  return pos;
}

int paragraph(std::string_view text, int pos, bool forward) {
  const auto step = [&](int from) {
    if (!forward) return from == 0 ? -1 : line_start(text, from - 1);
    const int end = line_end(text, from);
    return end == size_of(text) ? -1 : end + 1;
  };
  bool content = false;
  for (int line = line_start(text, pos); line >= 0; line = step(line)) {
    if (!blank_line(text, line))
      content = true;
    else if (content)
      return line;
  }
  return forward ? size_of(text) : 0;
}

constexpr std::string_view OPENING = "([{<";
constexpr std::string_view CLOSING = ")]}>";

std::optional<int> matching_bracket(std::string_view text, int pos) {
  const char here = text[pos];
  const auto open = OPENING.find(here);
  const bool forward = open != OPENING.npos;
  const char other = forward ? CLOSING[open] : OPENING[CLOSING.find(here)];
  int depth = 0;
  for (; pos >= 0 && pos < size_of(text); pos += forward ? 1 : -1) {
    if (text[pos] == here) ++depth;
    if (text[pos] == other && --depth == 0) return pos;
  }
  return std::nullopt;
}

struct Object {
  int first;
  int last;
  bool linewise = false;
};

std::optional<Object> word_object(std::string_view text, int pos, bool around, bool big) {
  if (blank_line(text, pos)) return Object{pos, pos};
  int first = run_start(text, pos, big);
  int last = run_end(text, pos, big);
  if (!around) return Object{first, last};
  const int end = line_end(text, pos);
  if (!glyph_class(text, pos, big)) {
    if (last < end) last = run_end(text, last, big);
  } else if (last < end && !glyph_class(text, last, big)) {
    last = run_end(text, last, big);
  } else if (first > line_start(text, pos) && !glyph_class(text, previous(text, first), big)) {
    const int before = run_start(text, previous(text, first), big);
    // Keep the indentation, as Vim does.
    if (before > line_start(text, pos)) first = before;
  }
  return Object{first, last};
}

std::optional<Object> quote_object(std::string_view text, int pos, bool around, char quote) {
  const int end = line_end(text, pos);
  int open = -1;
  for (int at = line_start(text, pos); at < end; ++at) {
    if (text[at] == '\\') {
      ++at;
    } else if (text[at] == quote) {
      if (open < 0) {
        open = at;
      } else if (at < pos) {
        open = -1;
      } else {
        if (!around) return Object{open + 1, at};
        int last = at + 1;
        while (last < end && (text[last] == ' ' || text[last] == '\t')) ++last;
        if (last == at + 1) {
          while (open > line_start(text, pos) && (text[open - 1] == ' ' || text[open - 1] == '\t')) --open;
        }
        return Object{open, last};
      }
    }
  }
  return std::nullopt;
}

std::optional<Object> bracket_object(std::string_view text, int pos, bool around, char open) {
  const char close = CLOSING[OPENING.find(open)];
  int first = pos;
  if (pos >= size_of(text) || text[pos] != open) {
    int depth = pos < size_of(text) && text[pos] == close ? 0 : 1;
    for (first = depth ? pos - 1 : pos; first >= 0; --first) {
      if (text[first] == close) ++depth;
      if (text[first] == open && --depth == 0) break;
    }
    if (first < 0) {
      // Outside any block, the next one on the line is used.
      const auto following = text.find(open, pos);
      if (following >= static_cast<std::size_t>(line_end(text, pos))) return std::nullopt;
      first = static_cast<int>(following);
    }
  }
  const auto match = matching_bracket(text, first);
  if (!match) return std::nullopt;
  if (around) return Object{first, *match + 1};
  // Brackets that enclose whole lines keep their own lines.
  if (text[first + 1] == '\n' && first_nonblank(text, *match) == *match && line_start(text, *match) > first + 2) {
    return Object{first + 2, line_start(text, *match) - 1, true};
  }
  return Object{first + 1, *match};
}

Object paragraph_object(std::string_view text, int pos, bool around) {
  const auto extend = [&](int from, bool blank) {
    int end = line_end(text, from);
    while (end < size_of(text) && blank_line(text, end + 1) == blank) end = line_end(text, end + 1);
    return end;
  };
  const bool blank = blank_line(text, pos);
  int first = line_start(text, pos);
  while (first > 0 && blank_line(text, first - 1) == blank) first = line_start(text, first - 1);
  int last = extend(pos, blank);
  if (around && last < size_of(text)) {
    last = extend(last + 1, !blank);
  } else if (around) {
    while (first > 0 && blank_line(text, first - 1) != blank) first = line_start(text, first - 1);
  }
  return {first, last, true};
}

std::optional<Object> text_object(std::string_view name, std::string_view text, int pos) {
  const bool around = name.front() == 'a';
  switch (name.back()) {
    case 'w':
    case 'W':
      return word_object(text, pos, around, name.back() == 'W');
    case '"':
    case '\'':
    case '`':
      return quote_object(text, pos, around, name.back());
    case '(':
    case ')':
    case 'b':
      return bracket_object(text, pos, around, '(');
    case '{':
    case '}':
    case 'B':
      return bracket_object(text, pos, around, '{');
    case '[':
    case ']':
      return bracket_object(text, pos, around, '[');
    case '<':
    case '>':
      return bracket_object(text, pos, around, '<');
    case 'p':
      return paragraph_object(text, pos, around);
    default:
      return std::nullopt;
  }
}

void toggle_case(std::string& text, int first, int last, std::string_view mode = "~") {
  for (int at = first; at < last; ++at) {
    char& ch = text[at];
    const bool lower = ch >= 'a' && ch <= 'z';
    const bool upper = ch >= 'A' && ch <= 'Z';
    if ((lower && mode != "u") || (upper && mode != "U")) ch ^= 0x20;
  }
}

void replace_glyphs(std::string& text, int first, int last, std::string_view glyph) {
  std::string replaced;
  for (int at = first; at < last; at = next(text, at)) {
    if (text[at] == '\n')
      replaced += '\n';
    else
      replaced += glyph;
  }
  text.replace(first, last - first, replaced);
}

void join_lines(std::string& text, int& cursor, int lines) {
  for (; lines > 1; --lines) {
    const int end = line_end(text, cursor);
    if (end == size_of(text)) return;
    const int rest = first_nonblank(text, end + 1);
    const bool space = end > line_start(text, end) && text[end - 1] != ' ' && text[end - 1] != '\t' &&
                       rest < line_end(text, end + 1) && text[rest] != ')';
    text.replace(end, rest - end, space ? " " : "");
    cursor = end;
  }
}

}  // namespace

std::string ViPrompt::pending() const {
  std::string result;
  for (const auto& key : keys_) result += key;
  return result;
}

std::optional<std::pair<int, int>> ViPrompt::selection(std::string_view text, int cursor) const {
  if (!visual()) return std::nullopt;
  const auto [first, last] = std::minmax({std::min(anchor_, size_of(text)), std::min(cursor, size_of(text))});
  if (mode_ == Mode::VisualLine) return std::pair{line_start(text, first), line_end(text, last)};
  return std::pair{first, next(text, last)};
}

void ViPrompt::reset() { *this = {}; }

void ViPrompt::normalize(std::string_view text, int& cursor) const {
  if (inserting()) return;
  cursor = std::clamp(cursor, 0, size_of(text));
  cursor = std::min(cursor, line_last(text, cursor));
}

void ViPrompt::checkpoint(Draft draft) {
  if (draft.text != last_.text) {
    undo_.push_back(std::move(last_));
    if (undo_.size() > MAX_UNDO) undo_.erase(undo_.begin());
    redo_.clear();
  }
  last_ = {draft.text, draft.cursor};
}

void ViPrompt::begin_insert(Draft draft) {
  mode_ = Mode::Insert;
  insert_start_ = {draft.text, draft.cursor};
  insertion_ = {};
}

void ViPrompt::apply_insertion(const Insertion& insertion, Draft draft) const {
  int first = draft.cursor;
  for (int count = insertion.erased_glyphs; count > 0; --count) first = previous(draft.text, first);
  draft.text.replace(first, draft.cursor - first, insertion.text);
  draft.cursor = first + size_of(insertion.text);
}

void ViPrompt::finish_insert(Draft draft) {
  // The insertion is what replaced the text just before its start. Edits elsewhere cannot be repeated.
  const std::string_view before = std::string_view(insert_start_.text).substr(0, insert_start_.cursor);
  const std::string_view after = std::string_view(insert_start_.text).substr(insert_start_.cursor);
  insertion_ = {};
  if (draft.text.ends_with(after)) {
    const auto inserted = std::string_view(draft.text).substr(0, draft.text.size() - after.size());
    int kept = static_cast<int>(std::ranges::mismatch(before, inserted).in1 - before.begin());
    kept = glyph_start(before, kept);
    insertion_.erased_glyphs = glyph_count(before.substr(kept));
    insertion_.text = inserted.substr(kept);
  }
  const int count = std::exchange(insert_count_, 1);
  if (count > 1 && insertion_.erased_glyphs == 0 && draft.cursor == insert_start_.cursor + size_of(insertion_.text) &&
      insertion_.text.size() * count <= MAX_INSERTED_BYTES) {
    const bool opened = change_ && (change_->name == "o" || change_->name == "O");
    for (int index = 1; index < count; ++index) {
      const auto text = (opened ? "\n" : "") + insertion_.text;
      draft.text.insert(draft.cursor, text);
      draft.cursor += size_of(text);
    }
  }
  mode_ = Mode::Normal;
  if (draft.cursor > line_start(draft.text, draft.cursor)) draft.cursor = previous(draft.text, draft.cursor);
}

void ViPrompt::escape(Draft draft) {
  if (!keys_.empty()) {
    keys_.clear();
    return;
  }
  if (inserting()) {
    finish_insert(draft);
    checkpoint(draft);
  }
  mode_ = Mode::Normal;
  column_.reset();
  normalize(draft.text, draft.cursor);
}

ViPrompt::Parse ViPrompt::parse(Command& command) const {
  std::size_t at = 0;
  const auto prefix = [&] {
    if (at < keys_.size() && keys_[at] == "\"") {
      if (at + 1 == keys_.size()) return Parse::Incomplete;
      const auto& reg = keys_[at + 1];
      if (reg != "\"" && reg != "_" && reg != "+" && reg != "*") return Parse::Invalid;
      command.reg = reg.front();
      at += 2;
    }
    int count = 0;
    for (; at < keys_.size() && keys_[at].size() == 1 && keys_[at] >= (count ? "0" : "1") && keys_[at] <= "9"; ++at) {
      count = std::min(MAX_COUNT, count * 10 + keys_[at].front() - '0');
    }
    if (count) {
      command.count = std::min(MAX_COUNT, command.count * count);
      command.counted = true;
    }
    return at == keys_.size() ? Parse::Incomplete : Parse::Complete;
  };
  // A register can follow a count, as in 2"_dd.
  if (const auto result = prefix(); result != Parse::Complete) return result;
  if (const auto result = prefix(); result != Parse::Complete) return result;

  const auto one_of = [&](std::string_view names) { return keys_[at].size() == 1 && names.contains(keys_[at]); };
  if (!visual() && one_of("dcy")) {
    command.op = keys_[at++].front();
    if (const auto result = prefix(); result != Parse::Complete) return result;
  }
  command.name = keys_[at++];
  const bool object = (command.op || visual()) && (command.name == "i" || command.name == "a");
  if (object || command.name == "g" || command.name == "z" || command.name == "Z") {
    if (at == keys_.size()) return Parse::Incomplete;
    command.name += keys_[at++];
  } else if (command.name.size() == 1 && std::string_view("fFtTr").contains(command.name)) {
    if (at == keys_.size()) return Parse::Incomplete;
    command.arg = keys_[at++];
  }
  return Parse::Complete;
}

std::optional<ViPrompt::Motion> ViPrompt::motion(const Command& command, std::string_view text, int cursor,
                                                 bool operating) {
  using enum Motion::Kind;
  const auto& name = command.name;
  const auto repeat = [&](auto step) {
    int target = cursor;
    for (int count = command.count; count > 0; --count) {
      const int moved = step(target, count == 1);
      if (moved == target) break;
      target = moved;
    }
    return target;
  };
  const auto moved = [&](int target, Motion::Kind kind = Exclusive) -> std::optional<Motion> {
    if (target == cursor && kind == Exclusive) return std::nullopt;
    return Motion{target, kind};
  };

  if (name == "h") {
    const int start = line_start(text, cursor);
    return moved(repeat([&](int pos, bool) { return std::max(start, previous(text, pos)); }));
  }
  if (name == "l" || name == " ") {
    const int end = operating ? line_end(text, cursor) : line_last(text, cursor);
    return moved(repeat([&](int pos, bool) { return std::min(end, next(text, pos)); }));
  }
  if (name == "j" || name == "k" || name == "+" || name == "-" || name == "\n") {
    const bool down = name != "k" && name != "-";
    const int target = repeat([&](int pos, bool) {
      const int start = line_start(text, pos);
      const int end = line_end(text, pos);
      return down ? (end == size_of(text) ? pos : end + 1) : (start == 0 ? pos : line_start(text, start - 1));
    });
    if (target == cursor) return std::nullopt;
    if (name != "j" && name != "k") return Motion{first_nonblank(text, target), Linewise};
    if (!column_) column_ = column_of(text, cursor);
    return Motion{at_column(text, target, *column_), Linewise};
  }
  if (name == "0") return Motion{line_start(text, cursor)};
  if (name == "^") return Motion{first_nonblank(text, cursor)};
  if (name == "_") return Motion{first_nonblank(text, cursor), Linewise};
  if (name == "$") {
    int line = cursor;
    for (int count = command.count; count > 1; --count) {
      if (line_end(text, line) == size_of(text)) return std::nullopt;
      line = line_end(text, line) + 1;
    }
    column_ = INT_MAX;
    return Motion{operating ? line_end(text, line) : line_last(text, line)};
  }
  if (name == "w" || name == "W") {
    return moved(repeat([&](int pos, bool last) { return word_forward(text, pos, name == "W", operating && last); }));
  }
  if (name == "b" || name == "B") {
    return moved(repeat([&](int pos, bool) { return word_backward(text, pos, name == "B"); }));
  }
  if (name == "e" || name == "E") {
    return moved(repeat([&](int pos, bool) { return word_end(text, pos, name == "E"); }), Inclusive);
  }
  if (name == "ge" || name == "gE") {
    const int target = repeat([&](int pos, bool) { return word_end_backward(text, pos, name == "gE"); });
    return target == cursor ? std::nullopt : std::optional{Motion{target, Inclusive}};
  }
  if (name == "gg" || name == "G") {
    int target = name == "G" && !command.counted ? line_start(text, size_of(text)) : 0;
    if (command.counted) {
      for (int line = 1; line < command.count && line_end(text, target) < size_of(text); ++line) {
        target = line_end(text, target) + 1;
      }
    }
    return Motion{first_nonblank(text, target), Linewise};
  }
  if (name == "{" || name == "}") {
    const int target = repeat([&](int pos, bool) { return paragraph(text, pos, name == "}"); });
    return name == "{" && target == cursor ? std::nullopt : std::optional{Motion{target}};
  }
  if (name == "%") {
    const int end = line_end(text, cursor);
    for (int pos = cursor; pos < end; ++pos) {
      // < and > are comparison signs more often than brackets.
      if (!std::string_view("()[]{}").contains(text[pos])) continue;
      const auto match = matching_bracket(text, pos);
      return match ? std::optional{Motion{*match, Inclusive}} : std::nullopt;
    }
    return std::nullopt;
  }
  const bool find = !command.arg.empty() && std::string_view("fFtT").contains(name);
  if (find || name == ";" || name == ",") {
    if (find) find_ = {name.front(), command.arg};
    if (!find_.kind) return std::nullopt;
    char kind = find_.kind;
    if (name == ",") kind ^= 0x20;
    const bool forward = kind == 'f' || kind == 't';
    const bool till = kind == 't' || kind == 'T';
    const int start = line_start(text, cursor);
    const int end = line_end(text, cursor);
    int count = command.count;
    int before = cursor;
    // A repeated t or T would otherwise stay beside the glyph it already found.
    if (till && !find) before = forward ? next(text, cursor) : previous(text, cursor);
    for (int pos = before; forward ? pos < end : pos > start;) {
      pos = forward ? next(text, pos) : previous(text, pos);
      if (pos >= end || !text.substr(pos).starts_with(find_.glyph) || --count > 0) continue;
      if (till) pos = forward ? previous(text, pos) : next(text, pos);
      return Motion{pos, forward ? Inclusive : Exclusive};
    }
  }
  return std::nullopt;
}

std::optional<ViPrompt::Range> ViPrompt::motion_range(const Command& command, std::string_view text, int cursor) {
  if (command.name.size() == 1 && command.name.front() == command.op) {
    int last = line_end(text, cursor);
    if (command.count > 1 && last == size_of(text)) return std::nullopt;
    for (int count = command.count; count > 1 && last < size_of(text); --count) last = line_end(text, last + 1);
    return Range{line_start(text, cursor), last, true, cursor};
  }
  if (command.name.size() == 2 && (command.name.front() == 'i' || command.name.front() == 'a')) {
    const auto object = text_object(command.name, text, cursor);
    return object ? std::optional{Range{object->first, object->last, object->linewise, object->first}} : std::nullopt;
  }
  // On a word, cw changes to the end of the word and leaves the following space.
  const bool word = command.name == "w" || command.name == "W";
  if (const bool big = command.name == "W"; command.op == 'c' && word && glyph_class(text, cursor, big)) {
    int last = run_end(text, cursor, big);
    for (int count = command.count; count > 1; --count) last = next(text, word_end(text, previous(text, last), big));
    return Range{cursor, last};
  }
  const auto found = motion(command, text, cursor, true);
  if (!found) {
    // An empty change still starts inserting.
    if (command.op == 'c' && (word || command.name == "l" || command.name == "h" || command.name == "{"))
      return Range{cursor, cursor};
    return std::nullopt;
  }
  auto [first, last] = std::minmax({cursor, found->target});
  if (found->kind == Motion::Kind::Linewise) return Range{line_start(text, first), line_end(text, last), true, first};
  // An exclusive motion that ends at a line start leaves that line alone.
  if (found->kind == Motion::Kind::Inclusive) {
    last = next(text, last);
  } else if (last > first && text[last - 1] == '\n') {
    if (first <= first_nonblank(text, first)) return Range{line_start(text, first), last - 1, true, first};
    --last;
  }
  // A deletion that empties its first and last lines takes the lines themselves.
  if (command.op == 'd' && first <= first_nonblank(text, first) && line_end(text, first) < last &&
      text.substr(last, line_end(text, last) - last).find_first_not_of(" \t") == text.npos) {
    return Range{line_start(text, first), line_end(text, last), true, first};
  }
  return Range{first, last};
}

void ViPrompt::operate(char op, Range range, char reg, Draft draft) {
  auto& [text, cursor, shared] = draft;
  if (reg != '_') {
    auto taken = text.substr(range.first, range.last - range.first);
    if (range.linewise && !text.empty()) taken += '\n';
    if (reg == '+' || reg == '*') clipboard_ = taken;
    // An empty change keeps the register.
    if (!taken.empty()) shared = std::move(taken);
  }
  if (op == 'y') {
    cursor = range.linewise ? range.cursor : range.first;
    return;
  }
  if (range.linewise && op == 'd') {
    // Undo returns to the start of the deleted lines, as in Vim.
    last_.cursor = first_nonblank(text, range.first);
    if (range.last < size_of(text))
      ++range.last;
    else if (range.first > 0)
      --range.first;
  }
  text.erase(range.first, range.last - range.first);
  cursor = std::min(range.first, size_of(text));
  if (op == 'c')
    begin_insert(draft);
  else if (range.linewise)
    cursor = first_nonblank(text, cursor);
}

void ViPrompt::put(const Command& command, Draft draft) {
  auto& [text, cursor, shared] = draft;
  // Mitten can copy to the system clipboard but cannot read it.
  if (command.reg == '+' || command.reg == '*' || command.reg == '_') return;
  if (shared.empty() || shared.size() * command.count > MAX_INSERTED_BYTES) return;
  const bool after = command.name == "p";
  std::string inserted;
  for (int count = command.count; count > 0; --count) inserted += shared;
  if (shared.back() == '\n') {
    if (after) {
      const int end = line_end(text, cursor);
      inserted.pop_back();
      text.insert(end, "\n" + inserted);
      cursor = first_nonblank(text, end + 1);
    } else {
      const int start = line_start(text, cursor);
      text.insert(start, inserted);
      cursor = first_nonblank(text, start);
    }
    return;
  }
  const int first = after ? std::min(line_end(text, cursor), next(text, cursor)) : cursor;
  text.insert(first, inserted);
  cursor = inserted.contains('\n') ? first : previous(text, first + size_of(inserted));
}

void ViPrompt::restore(std::vector<Snapshot>& from, std::vector<Snapshot>& to, int count, Draft draft) {
  const bool redoing = &from == &redo_;
  for (; count > 0 && !from.empty(); --count) {
    auto snapshot = std::move(from.back());
    from.pop_back();
    if (redoing) {
      const auto changed = std::ranges::mismatch(draft.text, snapshot.text).in2 - snapshot.text.begin();
      snapshot.cursor = glyph_start(snapshot.text, static_cast<int>(changed));
    }
    to.push_back({std::move(draft.text), draft.cursor});
    draft.text = std::move(snapshot.text);
    draft.cursor = snapshot.cursor;
  }
  last_ = {draft.text, draft.cursor};
}

void ViPrompt::repeat(const Command& command, Draft draft) {
  if (!change_) return;
  auto change = *change_;
  if (command.counted) {
    change.count = command.count;
    change.counted = true;
  }
  const auto insertion = insertion_;
  if (extent_) {
    auto& [text, cursor, shared] = draft;
    const auto extent = *extent_;
    mode_ = extent.mode;
    anchor_ = cursor;
    for (int line = extent.lines; line > 0 && line_end(text, cursor) < size_of(text); --line) {
      cursor = line_end(text, cursor) + 1;
    }
    const int end = line_last(text, cursor);
    for (int glyph = extent.glyphs; glyph > 1 && cursor < end; --glyph) cursor = next(text, cursor);
    run_visual(change, draft);
    extent_ = extent;
  } else {
    run_normal(change, draft);
  }
  if (inserting()) {
    apply_insertion(insertion, draft);
    finish_insert(draft);
    insertion_ = insertion;
  }
}

ViAction ViPrompt::run_normal(const Command& command, Draft draft) {
  auto& [text, cursor, shared] = draft;
  const auto& name = command.name;
  // Short forms of an operator and a motion.
  static constexpr std::pair<std::string_view, std::string_view> SHORTCUTS[]{
      {"x", "dl"}, {"X", "dh"}, {"D", "d$"}, {"C", "c$"}, {"s", "cl"}, {"S", "cc"}, {"Y", "yy"},
  };
  auto expanded = command;
  if (!command.op) {
    if (const auto found = std::ranges::find(SHORTCUTS, name, &std::pair<std::string_view, std::string_view>::first);
        found != std::end(SHORTCUTS)) {
      expanded.op = found->second.front();
      expanded.name = found->second.substr(1);
    }
  }
  if (expanded.op) {
    const auto range = motion_range(expanded, text, cursor);
    column_.reset();
    if (!range) return ViAction::None;
    if (expanded.op != 'y') record(command);
    // An empty range happens on an empty line or between empty quotes. Only a change has something to do.
    if (range->first == range->last && !range->linewise && expanded.op != 'c') {
      cursor = range->first;
      return ViAction::None;
    }
    operate(expanded.op, *range, expanded.reg, draft);
    return ViAction::None;
  }

  if (name == "i" || name == "a" || name == "I" || name == "A" || name == "o" || name == "O" || name == "gi") {
    if (name == "a") cursor = std::min(line_end(text, cursor), next(text, cursor));
    if (name == "I") cursor = first_nonblank(text, cursor);
    if (name == "A") cursor = line_end(text, cursor);
    // Undo returns to where the insertion began.
    last_.cursor = cursor;
    if (name == "o") {
      cursor = line_end(text, cursor) + 1;
      text.insert(cursor - 1, 1, '\n');
    }
    if (name == "O") {
      cursor = line_start(text, cursor);
      text.insert(cursor, 1, '\n');
    }
    record(command);
    begin_insert(draft);
    insert_count_ = command.count;
  } else if (name == "p" || name == "P") {
    record(command);
    put(command, draft);
  } else if (name == "r") {
    int last = cursor;
    const int end = line_end(text, cursor);
    for (int count = command.count; count > 0; --count) {
      if (last == end) return ViAction::None;
      last = next(text, last);
    }
    record(command);
    if (command.arg == "\n") {
      text.replace(cursor, last - cursor, "\n");
      ++cursor;
    } else {
      const int kept = size_of(text) - last;
      replace_glyphs(text, cursor, last, command.arg);
      cursor = previous(text, size_of(text) - kept);
    }
  } else if (name == "~") {
    int last = cursor;
    for (int count = command.count; count > 0; --count) last = std::min(line_end(text, cursor), next(text, last));
    record(command);
    toggle_case(text, cursor, last);
    cursor = last;
  } else if (name == "J") {
    record(command);
    join_lines(text, cursor, std::max(2, command.count));
  } else if (name == "v" || name == "V") {
    mode_ = name == "v" ? Mode::Visual : Mode::VisualLine;
    anchor_ = cursor;
  } else if (name == ":") {
    return ViAction::CommandLine;
  } else if (name == "/") {
    return ViAction::SearchForward;
  } else if (name == "?") {
    return ViAction::SearchBackward;
  } else if (name == "n") {
    return ViAction::SearchNext;
  } else if (name == "N") {
    return ViAction::SearchPrevious;
  } else if (name == "gx") {
    return ViAction::Links;
  } else if (name == "za") {
    return ViAction::ToggleDetails;
  } else if (name == "zR") {
    return ViAction::ExpandDetails;
  } else if (name == "zM") {
    return ViAction::CollapseDetails;
  } else if (name == "ZZ" || name == "ZQ") {
    return ViAction::Quit;
  } else if ((name == "gg" || name == "G") && !text.contains('\n')) {
    // A single-line draft has no other line to reach, so these keys move through the conversation.
    return name == "gg" ? ViAction::FirstPage : ViAction::LastPage;
  } else if (const auto found = motion(command, text, cursor, false)) {
    cursor = found->target;
  } else if (name == "k") {
    return ViAction::HistoryOlder;
  } else if (name == "j") {
    return ViAction::HistoryNewer;
  }
  return ViAction::None;
}

void ViPrompt::record(const Command& command) {
  change_ = command;
  extent_.reset();
}

void ViPrompt::run_visual(const Command& command, Draft draft) {
  auto& [text, cursor, shared] = draft;
  const auto& name = command.name;
  if (name == "v" || name == "V") {
    const auto wanted = name == "v" ? Mode::Visual : Mode::VisualLine;
    mode_ = mode_ == wanted ? Mode::Normal : wanted;
    return;
  }
  if (name == "o" || name == "O") {
    std::swap(anchor_, cursor);
    return;
  }
  if (name.size() == 2 && (name.front() == 'i' || name.front() == 'a')) {
    if (const auto object = text_object(name, text, cursor); object && object->first < object->last) {
      mode_ = object->linewise ? Mode::VisualLine : Mode::Visual;
      anchor_ = object->first;
      cursor = previous(text, object->last);
    }
    return;
  }

  const auto [first, last] = *selection(text, cursor);
  const Range range{first, last, mode_ == Mode::VisualLine};
  const Range lines{line_start(text, first), line_end(text, std::min(std::max(anchor_, cursor), size_of(text))), true};
  // What `.` selects again from the cursor: whole lines, glyphs in one line, or glyphs in the last of several lines.
  Extent extent{.mode = mode_, .lines = 0, .glyphs = 0};
  extent.lines = static_cast<int>(std::ranges::count(std::string_view(text).substr(first, last - first), '\n'));
  const int last_line = std::max(first, line_start(text, std::max(anchor_, cursor)));
  extent.glyphs = glyph_count(std::string_view(text).substr(last_line, std::max(0, last - last_line)));
  const auto finish = [&](bool changed) {
    if (!inserting()) mode_ = Mode::Normal;
    if (changed) {
      change_ = command;
      extent_ = extent;
    }
  };
  if (name == "d" || name == "x") {
    operate('d', range, command.reg, draft);
  } else if (name == "D" || name == "X") {
    operate('d', lines, command.reg, draft);
  } else if (name == "c" || name == "s") {
    operate('c', range, command.reg, draft);
  } else if (name == "C" || name == "S" || name == "R") {
    operate('c', lines, command.reg, draft);
  } else if (name == "y" || name == "Y") {
    operate('y', name == "y" ? range : lines, command.reg, draft);
    cursor = name == "y" ? first : lines.first;
    return finish(false);
  } else if (name == "p" || name == "P") {
    if (command.reg == '+' || command.reg == '*' || shared.size() * command.count > MAX_INSERTED_BYTES)
      return finish(false);
    auto inserted = std::string{};
    for (int count = command.count; count > 0; --count) inserted += shared;
    const bool register_lines = shared.ends_with('\n');
    auto replaced = text.substr(first, last - first);
    if (range.linewise) replaced += '\n';
    if (range.linewise && register_lines) inserted.pop_back();
    if (!range.linewise && register_lines) inserted.insert(0, 1, '\n');
    text.replace(first, last - first, inserted);
    cursor = range.linewise || register_lines ? first + (!range.linewise && register_lines)
                                              : previous(text, first + size_of(inserted));
    if (name == "p") shared = std::move(replaced);
  } else if (name == "r") {
    replace_glyphs(text, first, last, command.arg);
    cursor = first;
  } else if (name == "~" || name == "u" || name == "U") {
    toggle_case(text, first, last, name);
    cursor = first;
  } else if (name == "J") {
    const auto count = std::ranges::count(std::string_view(text).substr(first, last - first), '\n');
    cursor = first;
    join_lines(text, cursor, std::max(2, static_cast<int>(count) + 1));
  } else {
    if (const auto found = motion(command, text, cursor, false)) cursor = found->target;
    return;
  }
  finish(true);
}

ViAction ViPrompt::run(const Command& command, Draft draft) {
  const bool vertical = command.name == "j" || command.name == "k" || command.name == "$";
  if (!vertical || command.op) column_.reset();
  if (visual()) {
    run_visual(command, draft);
  } else if (!command.op && command.name == "u") {
    restore(undo_, redo_, command.count, draft);
  } else if (!command.op && command.name == REDO) {
    restore(redo_, undo_, command.count, draft);
  } else if (!command.op && command.name == ".") {
    repeat(command, draft);
  } else {
    return run_normal(command, draft);
  }
  return ViAction::None;
}

ViAction ViPrompt::key(std::string_view glyph, Draft draft) {
  if (inserting()) return ViAction::None;
  if (draft.text != last_.text) {
    // The application replaced the draft, for example with a recalled prompt. Make that one undo step.
    checkpoint(draft);
    keys_.clear();
    mode_ = Mode::Normal;
  }
  normalize(draft.text, draft.cursor);
  last_.cursor = draft.cursor;
  keys_.emplace_back(glyph);
  Command command;
  const auto parsed = parse(command);
  if (parsed == Parse::Incomplete) return ViAction::None;
  keys_.clear();
  if (parsed == Parse::Invalid) return ViAction::None;
  const auto action = run(command, draft);
  if (inserting()) return action;
  normalize(draft.text, draft.cursor);
  checkpoint(draft);
  return action;
}

}  // namespace mitten::tui
