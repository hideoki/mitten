#include "vi_prompt.hpp"

#include <algorithm>
#include <cctype>
#include <string_view>
#include <utility>

namespace mitten {
namespace {

bool continuation(char ch) { return (static_cast<unsigned char>(ch) & 0xc0) == 0x80; }

int next(std::string_view text, int pos) {
  const int size = static_cast<int>(text.size());
  if (pos < size) ++pos;
  while (pos < size && continuation(text[pos])) ++pos;
  return pos;
}

int previous(std::string_view text, int pos) {
  if (pos > 0) --pos;
  while (pos > 0 && continuation(text[pos])) --pos;
  return pos;
}

int line_start(std::string_view text, int pos) {
  if (pos == 0) return 0;
  const auto newline = text.rfind('\n', pos - 1);
  return newline == text.npos ? 0 : static_cast<int>(newline + 1);
}

int line_end(std::string_view text, int pos) {
  return static_cast<int>(std::min(text.find('\n', pos), text.size()));
}

int word_class(unsigned char ch) {
  if (std::isspace(ch)) return 0;
  return (std::isalnum(ch) || ch == '_' || ch >= 0x80) ? 1 : 2;
}

int motion(char key, std::string_view text, int pos) {
  switch (key) {
    case 'h': return std::max(line_start(text, pos), previous(text, pos));
    case 'l': return std::min(line_end(text, pos), next(text, pos));
    case '0': return line_start(text, pos);
    case '$': return line_end(text, pos);
    case 'w': {
      const int size = static_cast<int>(text.size());
      if (pos == size) return pos;
      const int kind = word_class(text[pos]);
      while (pos < size && word_class(text[pos]) == kind) pos = next(text, pos);
      while (pos < size && word_class(text[pos]) == 0) pos = next(text, pos);
      return pos;
    }
    case 'b': {
      pos = previous(text, pos);
      while (pos > 0 && word_class(text[pos]) == 0) pos = previous(text, pos);
      while (pos > 0 && word_class(text[previous(text, pos)]) == word_class(text[pos])) pos = previous(text, pos);
      return pos;
    }
    default: return pos;
  }
}

}  // namespace

void ViPrompt::reset() {
  inserting_ = true;
  pending_ = 0;
}

void ViPrompt::normalize(const std::string& draft, int& cursor) const {
  if (!inserting_ && cursor > line_start(draft, cursor) && cursor == line_end(draft, cursor)) {
    cursor = previous(draft, cursor);
  }
}

void ViPrompt::escape(const std::string& draft, int& cursor) {
  pending_ = 0;
  if (inserting_) {
    inserting_ = false;
    if (cursor > line_start(draft, cursor)) cursor = previous(draft, cursor);
  }
}

void ViPrompt::command(char key, std::string& draft, int& cursor) {
  const int start = line_start(draft, cursor);
  const int end = line_end(draft, cursor);
  const int size = static_cast<int>(draft.size());
  const char pending = std::exchange(pending_, 0);
  if (pending || key == 'x' || key == 'D') {
    const bool whole_line = pending && key == pending;
    int first = whole_line ? start : cursor;
    int last = whole_line ? end : key == 'x' && !pending ? std::min(end, next(draft, cursor))
                                                        : motion(key == 'D' && !pending ? '$' : key, draft, cursor);
    if (first > last) std::swap(first, last);
    if (!whole_line && first == last) return;
    register_ = draft.substr(first, last - first);
    linewise_ = whole_line;
    if (pending != 'y') {
      if (whole_line && last < size) ++last;
      else if (whole_line && first > 0) --first;
      draft.erase(first, last - first);
      cursor = whole_line ? line_start(draft, first) : first;
    }
  } else {
    switch (key) {
      case 'd':
      case 'y': pending_ = key; break;
      case 'i': inserting_ = true; break;
      case 'a': cursor = std::min(end, next(draft, cursor)); inserting_ = true; break;
      case 'I': cursor = start; inserting_ = true; break;
      case 'A': cursor = end; inserting_ = true; break;
      case 'o': draft.insert(end, 1, '\n'); cursor = end + 1; inserting_ = true; break;
      case 'O': draft.insert(start, 1, '\n'); cursor = start; inserting_ = true; break;
      case 'p':
      case 'P':
        if (linewise_) {
          if (key == 'P') {
            draft.insert(start, register_ + '\n');
            cursor = start;
          } else {
            draft.insert(end, '\n' + register_);
            cursor = end + 1;
          }
        } else if (!register_.empty()) {
          const int pos = key == 'p' ? std::min(end, next(draft, cursor)) : cursor;
          draft.insert(pos, register_);
          cursor = previous(draft, pos + static_cast<int>(register_.size()));
        }
        break;
      default: cursor = motion(key, draft, cursor); break;
    }
  }
  normalize(draft, cursor);
}

}  // namespace mitten
