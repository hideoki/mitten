#pragma once

#include <string>

namespace mitten {

class ViPrompt {
public:
  bool inserting() const { return inserting_; }
  void reset();
  void escape(const std::string& draft, int& cursor);
  void command(char key, std::string& draft, int& cursor);
  void normalize(const std::string& draft, int& cursor) const;

private:
  bool inserting_ = true;
  char pending_ = 0;
  bool linewise_ = false;
  std::string register_;
};

}  // namespace mitten
