#pragma once

#include <string>
#include <string_view>

namespace mitten {

class TerminalTextFilter {
public:
  // Preserve escape state between chunks from the same stream.
  std::string consume(std::string_view bytes);
  void reset();

private:
  enum class Escape { Text, Initial, Intermediate, Csi, String, StringEnd };
  Escape escape_ = Escape::Text;
};

}  // namespace mitten
