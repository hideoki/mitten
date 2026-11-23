#include "prompt_history.hpp"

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

bool PromptHistory::search_previous(std::string& draft, int& cursor) {
  if (entries_.empty()) return false;
  if (!search_) search_.emplace(draft, cursor, std::string{}, std::nullopt);
  find_match(search_->match.value_or(entries_.size()), draft, cursor);
  return true;
}

void PromptHistory::search_edit(std::string query, std::string& draft, int& cursor) {
  search_->query = std::move(query);
  if (!find_match(entries_.size(), draft, cursor)) {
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
  while (before > 0) {
    const auto& entry = entries_[--before];
    if (entry.contains(search_->query)) {
      search_->match = before;
      draft = entry;
      cursor = static_cast<int>(draft.size());
      return true;
    }
  }
  return false;
}

}  // namespace mitten
