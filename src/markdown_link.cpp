#include "markdown_link.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <utility>

#include "http_url.hpp"

namespace mitten {
namespace {

bool escaped(std::string_view text, std::size_t index) {
  return text[index] == '\\' && index + 1 < text.size() && std::ispunct(static_cast<unsigned char>(text[index + 1]));
}

std::string unescape(std::string_view text) {
  std::string result;
  for (std::size_t index = 0; index < text.size(); ++index) {
    if (escaped(text, index)) ++index;
    result.push_back(text[index]);
  }
  return result;
}

std::optional<unsigned> line_number(std::string_view text) {
  unsigned number = 0;
  const auto end = text.data() + text.size();
  const auto [next, error] = std::from_chars(text.data(), end, number);
  if (error != std::errc{} || next != end || number == 0) return std::nullopt;
  return number;
}

std::optional<MarkdownFileTarget> file_target(std::string_view path) {
  if (path.starts_with("file://")) {
    path.remove_prefix(7);
    if (path.starts_with("localhost/")) path.remove_prefix(9);
    if (!path.starts_with('/')) return std::nullopt;
  }
  if (path.starts_with("//")) return std::nullopt;

  std::optional<unsigned> line;
  if (const auto fragment = path.find('#'); fragment != std::string_view::npos) {
    auto anchor = path.substr(fragment + 1);
    if (!anchor.starts_with('L')) return std::nullopt;
    anchor.remove_prefix(1);
    const auto split = anchor.find("-L");
    line = line_number(anchor.substr(0, split));
    if (!line || (split != std::string_view::npos && !line_number(anchor.substr(split + 2)))) return std::nullopt;
    path = path.substr(0, fragment);
  } else if (const auto colon = path.rfind(':'); colon != std::string_view::npos) {
    line = line_number(path.substr(colon + 1));
    if (line) path = path.substr(0, colon);
  }

  const auto colon = path.find(':');
  if (path.empty() || colon < path.find('/') || path.contains('?')) return std::nullopt;

  std::string decoded;
  for (std::size_t index = 0; index < path.size(); ++index) {
    unsigned char byte = path[index];
    if (byte == '%' && path.size() - index >= 3) {
      unsigned value = 0;
      const auto end = path.data() + index + 3;
      const auto [next, error] = std::from_chars(end - 2, end, value, 16);
      if (error == std::errc{} && next == end) {
        byte = static_cast<unsigned char>(value);
        index += 2;
      }
    }
    if (byte < 32 || byte == 127) return std::nullopt;
    decoded.push_back(static_cast<char>(byte));
  }
  return MarkdownFileTarget{std::move(decoded), line};
}

std::optional<MarkdownLink> make_link(std::string_view label, std::string_view target, std::size_t offset) {
  auto url = unescape(target);
  if (const auto scheme_end = url.find("://"); scheme_end == 4 || scheme_end == 5) {
    const auto scheme = std::string_view(url).substr(0, scheme_end);
    std::string lowercase(scheme);
    for (auto& ch : lowercase) {
      if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    }
    if (lowercase == "http" || lowercase == "https") {
      url.replace(0, scheme_end, lowercase);
      if (!http_url_host(url)) return std::nullopt;
      return MarkdownLink{unescape(label), std::move(url), offset};
    }
  }
  if (auto file = file_target(url)) return MarkdownLink{unescape(label), std::move(*file), offset};
  return std::nullopt;
}

struct Destination {
  std::string_view path;
  std::size_t end;
};

std::optional<Destination> destination(std::string_view source, std::size_t start) {
  const auto skip_space = [&](std::size_t index) { return source.find_first_not_of(" \t", index); };
  auto index = skip_space(start);
  if (index == std::string_view::npos) return std::nullopt;
  const bool angle = source[index] == '<';
  if (angle) ++index;
  const auto begin = index;
  int depth = 0;
  for (; index < source.size(); ++index) {
    if (escaped(source, index)) {
      ++index;
      continue;
    }
    const auto ch = source[index];
    if (angle) {
      if (ch == '<') return std::nullopt;
      if (ch == '>') break;
    } else if (ch == '(') {
      if (++depth > 32) return std::nullopt;
    } else if (ch == ')') {
      if (depth == 0) break;
      --depth;
    } else if (ch == ' ' || ch == '\t') {
      break;
    }
  }
  if (index == source.size() || depth != 0) return std::nullopt;
  const auto target = source.substr(begin, index - begin);
  if (angle) ++index;
  const auto closing = skip_space(index);
  if (closing == std::string_view::npos) return std::nullopt;
  if (source[closing] == ')') return Destination{target, closing + 1};
  if (closing == index) return std::nullopt;
  const auto quote = source[closing];
  if (quote != '\'' && quote != '"' && quote != '(') return std::nullopt;
  for (index = closing + 1; index < source.size(); ++index) {
    if (escaped(source, index)) {
      ++index;
    } else if (source[index] == (quote == '(' ? ')' : quote)) {
      const auto end = skip_space(index + 1);
      if (end != std::string_view::npos && source[end] == ')') return Destination{target, end + 1};
      break;
    }
  }
  return std::nullopt;
}

std::size_t code_span_end(std::string_view text, std::size_t start) {
  const auto width_at = [&](std::size_t at) { return text.substr(at).find_first_not_of('`'); };
  const auto width = width_at(start);
  if (width == std::string_view::npos) return text.size();
  for (auto next = text.find('`', start + width); next != std::string_view::npos;) {
    const auto closing_width = std::min(width_at(next), text.size() - next);
    next += closing_width;
    if (width == closing_width) return next;
    next = text.find('`', next);
  }
  return start + width;
}

void read_line(std::vector<MarkdownLink>& links, std::string_view text, std::size_t offset) {
  struct Label {
    std::size_t start;
    bool image;
  };
  std::vector<Label> labels;
  for (std::size_t index = 0; index < text.size();) {
    const auto ch = text[index];
    if (escaped(text, index)) {
      index += 2;
      continue;
    }
    if (ch == '`') {
      index = code_span_end(text, index);
      continue;
    }
    if (ch == '[') {
      labels.push_back({index, false});
    } else if (ch == '!' && text.substr(index + 1).starts_with('[')) {
      labels.push_back({++index, true});
    } else if (ch == ']' && !labels.empty()) {
      const auto [start, image] = labels.back();
      labels.pop_back();
      if (text.substr(index + 1).starts_with('(')) {
        if (const auto dest = destination(text, index + 2)) {
          if (!image) {
            if (auto link = make_link(text.substr(start + 1, index - start - 1), dest->path, offset + start)) {
              links.push_back(std::move(*link));
            }
            labels.clear();
          }
          index = dest->end;
          continue;
        }
      }
    }
    ++index;
  }
}

}  // namespace

std::vector<MarkdownLink> markdown_links(std::string_view text) {
  std::vector<MarkdownLink> links;
  std::string_view fence;
  for (std::size_t start = 0; start < text.size();) {
    const auto end = std::min(text.find('\n', start), text.size());
    auto line = text.substr(start, end - start);
    if (line.ends_with('\r')) line.remove_suffix(1);
    const auto indent = line.find_first_not_of(' ');
    if (indent < 4 && line[indent] != '\t') {
      const auto rest = line.substr(indent);
      const auto marker = rest.front();
      const auto length = std::min(rest.find_first_not_of(marker), rest.size());
      const auto after = rest.substr(length);
      if (!fence.empty()) {
        if (rest.starts_with(fence) && after.find_first_not_of(" \t") == std::string_view::npos) fence = {};
      } else if (length >= 3 && (marker == '~' || (marker == '`' && !after.contains('`')))) {
        fence = rest.substr(0, length);
      } else {
        read_line(links, line, start);
      }
    }
    start = end + 1;
  }
  return links;
}

}  // namespace mitten
