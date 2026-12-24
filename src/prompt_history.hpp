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

  bool searching() const { return search_.has_value(); }
  std::string_view search_query() const { return search_->query; }
  bool search_matched() const { return search_->match.has_value(); }
  bool search_previous(std::string& draft, int& cursor,
                       std::optional<std::vector<std::string>> archive = std::nullopt);
  void begin_archive_search(std::string& draft, int& cursor);
  bool finish_archive_load(std::vector<std::string> entries, std::size_t repeats, std::string& draft, int& cursor);
  void search_edit(std::string query, std::string& draft, int& cursor);
  void finish_search(bool accept, std::string& draft, int& cursor);
  void clear(std::string& draft, int& cursor);
  void clear_prefix(std::size_t count, std::string& draft, int& cursor, bool keep_search = false);
  std::size_t size() const { return entries_.size(); }

private:
  struct Browse {
    std::size_t index;
    std::string draft;
    int cursor;
  };

  struct Search {
    std::string draft;
    int cursor;
    std::string query;
    std::optional<std::size_t> match;
    std::optional<std::vector<std::string>> archive;
  };

  void recall(std::string& draft, int& cursor) const;
  bool find_match(std::size_t before, std::string& draft, int& cursor);
  const std::vector<std::string>& search_entries() const;

  std::vector<std::string> entries_;
  std::optional<Browse> browse_;
  std::optional<Search> search_;
};

}  // namespace mitten
