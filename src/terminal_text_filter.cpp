#include "terminal_text_filter.hpp"

namespace mitten {

std::string TerminalTextFilter::consume(std::string_view bytes) {
  std::string text;
  for (const unsigned char byte : bytes) {
    switch (escape_) {
      case Escape::Text:
        if (byte == 0x1b)
          escape_ = Escape::Initial;
        else if (byte == '\n' || byte == '\t' || (byte >= 32 && byte != 127))
          text += static_cast<char>(byte);
        break;
      case Escape::Initial:
        if (byte == '[')
          escape_ = Escape::Csi;
        else if (byte == ']' || byte == 'P' || byte == '^' || byte == '_' || byte == 'X')
          escape_ = Escape::String;
        else if (byte >= 0x20 && byte <= 0x2f)
          escape_ = Escape::Intermediate;
        else if (byte != 0x1b)
          escape_ = Escape::Text;
        break;
      case Escape::Intermediate:
      case Escape::Csi:
        if (byte == 0x1b)
          escape_ = Escape::Initial;
        else if (byte >= (escape_ == Escape::Csi ? 0x40 : 0x30) && byte <= 0x7e)
          escape_ = Escape::Text;
        break;
      case Escape::String:
        if (byte == 0x07)
          escape_ = Escape::Text;
        else if (byte == 0x1b)
          escape_ = Escape::StringEnd;
        break;
      case Escape::StringEnd:
        if (byte == '\\' || byte == 0x07)
          escape_ = Escape::Text;
        else if (byte != 0x1b)
          escape_ = Escape::String;
        break;
    }
  }
  return text;
}

void TerminalTextFilter::reset() { escape_ = Escape::Text; }

}  // namespace mitten
