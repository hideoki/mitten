#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mitten {

class PromptHistory {
public:
  void submitted(std::string_view prompt);
  bool previous(std::string& draft, int& cursor);
  bool next(std::string& draft, int& cursor);

private:
  struct Browse {
    std::size_t index;
    std::string draft;
    int cursor;
  };

  void recall(std::string& draft, int& cursor) const;

  std::vector<std::string> entries_;
  std::optional<Browse> browse_;
};

}  // namespace mitten
