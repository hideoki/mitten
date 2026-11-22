#include "prompt_history.hpp"

#include <utility>

namespace mitten {

void PromptHistory::submitted(std::string_view prompt) {
  if (!prompt.empty()) entries_.emplace_back(prompt);
  browse_.reset();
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

}  // namespace mitten
