#include "prompt_history.hpp"

#include <algorithm>
#include <utility>

namespace mitten {

void PromptHistory::submitted(std::string_view prompt) {
  if (!prompt.empty()) entries_.emplace_back(prompt);
  browse_.reset();
  search_.reset();
}

bool PromptHistory::previous(std::string& draft, int& cursor) {
  if (entries_.empty()) return false;
  if (!browse_) {
    if (std::string_view(draft).substr(0, static_cast<std::size_t>(cursor)).contains('\n')) return false;
    browse_.emplace(entries_.size(), std::move(draft), cursor);
  }
  if (browse_->index > 0) {
    --browse_->index;
    recall(draft, cursor);
  }
  return true;
}

bool PromptHistory::next(std::string& draft, int& cursor) {
  if (!browse_) return false;
  if (++browse_->index == entries_.size()) {
    draft = std::move(browse_->draft);
    cursor = browse_->cursor;
    browse_.reset();
  } else {
    recall(draft, cursor);
  }
  return true;
}

void PromptHistory::recall(std::string& draft, int& cursor) const {
  draft = entries_[browse_->index];
  cursor = static_cast<int>(draft.size());
}

bool PromptHistory::search_previous(std::string& draft, int& cursor,
                                    std::optional<std::vector<std::string>> archive) {
  if (!search_) {
    if (archive ? archive->empty() : entries_.empty()) return false;
    search_.emplace(draft, cursor, std::string{}, std::nullopt, std::move(archive));
  }
  find_match(search_->match.value_or(search_entries().size()), draft, cursor);
  return true;
}

void PromptHistory::begin_archive_search(std::string& draft, int& cursor) {
  search_.emplace(draft, cursor, std::string{}, std::nullopt, std::nullopt);
  find_match(entries_.size(), draft, cursor);
}

bool PromptHistory::finish_archive_load(std::vector<std::string> entries, std::size_t repeats, std::string& draft,
                                       int& cursor) {
  if (!entries.empty()) search_->archive = std::move(entries);
  if (search_entries().empty()) {
    finish_search(false, draft, cursor);
    return false;
  }
  search_edit(search_->query, draft, cursor);
  for (; repeats > 0 && search_->match; --repeats) {
    if (!find_match(*search_->match, draft, cursor)) break;
  }
  return true;
}

void PromptHistory::search_edit(std::string query, std::string& draft, int& cursor) {
  search_->query = std::move(query);
  if (!find_match(search_entries().size(), draft, cursor)) {
    search_->match.reset();
    draft = search_->draft;
    cursor = search_->cursor;
  }
}

void PromptHistory::finish_search(bool accept, std::string& draft, int& cursor) {
  if (accept && search_->match) {
    browse_.reset();
  } else {
    draft = std::move(search_->draft);
    cursor = search_->cursor;
  }
  search_.reset();
}

bool PromptHistory::find_match(std::size_t before, std::string& draft, int& cursor) {
  const auto& entries = search_entries();
  while (before > 0) {
    const auto& entry = entries[--before];
    if (entry.contains(search_->query)) {
      search_->match = before;
      draft = entry;
      cursor = static_cast<int>(draft.size());
      return true;
    }
  }
  return false;
}

const std::vector<std::string>& PromptHistory::search_entries() const {
  return search_->archive ? *search_->archive : entries_;
}

void PromptHistory::clear(std::string& draft, int& cursor) {
  clear_prefix(entries_.size(), draft, cursor);
}

void PromptHistory::clear_prefix(std::size_t count, std::string& draft, int& cursor, bool keep_search) {
  if (search_ && !keep_search) finish_search(false, draft, cursor);
  browse_.reset();
  entries_.erase(entries_.begin(), entries_.begin() + std::min(count, entries_.size()));
  if (search_) search_edit(search_->query, draft, cursor);
}

}  // namespace mitten
