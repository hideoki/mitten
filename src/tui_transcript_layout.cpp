// Entry-to-row layout, incremental cache invalidation, detail expansion, compact activity grouping, and the
// layout-dependent viewport restoration. Viewport, search, selection, and link handling are in tui_transcript.cpp.
#include <algorithm>
#include <array>
#include <format>
#include <ftxui/screen/string.hpp>
#include <utility>

#include "tui_glyphs.hpp"
#include "tui_tool_details.hpp"
#include "tui_transcript.hpp"

namespace mitten::tui {

using namespace ftxui;

using acp::ActivityKind;
using acp::Message;
using acp::ToolCall;

namespace {

std::string interaction_outcome(const acp::InteractionEntry& entry) {
  using enum acp::InteractionResolved::Outcome;
  if (!entry.response) return "Pending";
  switch (entry.response->outcome) {
    case Answered:
      return "Answered";
    case Declined:
      return "Declined";
    case Cancelled:
      return "Cancelled";
    case Withdrawn:
      return "Withdrawn";
    case Interrupted:
      return "Interrupted";
    case OpenApproved:
      return "Open approved";
    case Selected: {
      const auto& option = *entry.response->option;
      if (option.kind == "allow_once") return "Allow once";
      if (option.kind == "allow_always") return "Allow always";
      if (option.kind == "reject_once") return "Reject once";
      if (option.kind == "reject_always") return "Reject always";
      return "Selected " + permission_label(option.name);
    }
  }
  std::unreachable();
}

std::string interaction_value(const acp::FormValue& value) {
  return std::visit(
      [](const auto& item) -> std::string {
        using T = std::remove_cvref_t<decltype(item)>;
        if constexpr (std::same_as<T, std::string>) {
          return permission_value(item, true);
        } else if constexpr (std::same_as<T, std::vector<std::string>>) {
          std::string result = "[";
          for (const auto& choice : item) {
            if (result.size() > 1) result += ", ";
            result += permission_value(choice);
          }
          return result + "]";
        } else {
          return std::format("{}", item);
        }
      },
      value);
}

constexpr std::size_t INLINE_TOOL_LINES = 12;

bool is_user_message(const acp::TranscriptContent::Entry& entry) {
  const auto* message = std::get_if<Message>(&entry);
  return message && message->role == Message::Role::User;
}

bool is_compact_activity(const acp::TranscriptContent::Entry& entry) {
  if (const auto* tool = std::get_if<ToolCall>(&entry)) {
    return tool->source == ActivityKind::Tool || tool->source == ActivityKind::Terminal;
  }
  return std::holds_alternative<acp::ThoughtGroup>(entry);
}

ToolOutcome compact_tool_outcome(const acp::TranscriptContent& content, std::size_t index, const ToolCall& tool,
                                 ToolOutcome outcome) {
  if (outcome != ToolOutcome::Succeeded || !tool.content) return outcome;
  for (const auto& item : *tool.content) {
    const auto terminal_id = item.terminal_reference();
    if (!terminal_id || content.terminal_owner(*terminal_id) != index) continue;
    const auto* terminal = content.tool({ActivityKind::Terminal, std::string(*terminal_id)});
    if (terminal && tool_heading_status(*terminal).outcome == ToolOutcome::Failed) return ToolOutcome::Failed;
  }
  return outcome;
}

std::optional<ActivityKind> command_counterpart(ActivityKind source) {
  if (source == ActivityKind::Tool) return ActivityKind::Terminal;
  if (source == ActivityKind::Terminal) return ActivityKind::Tool;
  return std::nullopt;
}

Row thought_heading(const acp::ThoughtGroup& group, std::string_view arrow, int width, bool expanded) {
  if (width == string_width(arrow)) return {std::string(arrow), StyleRole::Thinking, true};
  std::string title = std::string(arrow) + " Thinking(" + std::to_string(group.messages.size()) + ")";
  if (!expanded && width - string_width(title) > 2) {
    const auto preview = display_text(group.messages.back().text, false);
    if (!preview.empty()) title += "  " + preview;
  }
  return {fit_head(std::move(title), width), StyleRole::Thinking, true};
}

}  // namespace

void Transcript::add(acp::Event event) {
  const auto& entries = content_.entries();
  const auto previous_size = entries.size();
  const bool user_message =
      std::holds_alternative<Message>(event) && std::get<Message>(event).role == Message::Role::User;
  const bool output_chunk =
      std::holds_alternative<acp::TerminalOutputChunk>(event) || std::holds_alternative<acp::ToolContentChunk>(event);
  const auto [index, append, related_activity] = content_.add(std::move(event));
  if (index == entries.size()) return;
  const bool added = entries.size() != previous_size;
  if (detail_level_ == TranscriptDetailLevel::Compact) {
    if (added) {
      // The former tail can become the first entry of an activity group.
      compact_thought_expanded_ = false;
      if (selected_details_ && compact_thought_heading_ == selected_details_) leave_details();
      if (scroll_anchor_ && compact_thought_heading_ == scroll_anchor_->entry) scroll_anchor_.reset();
    }
    if (related_activity) invalidate_compact_activity(*related_activity);
    if (added && index > 0 && is_compact_activity(entries[index - 1]) &&
        (is_compact_activity(entries[index]) || std::holds_alternative<acp::ThoughtGroup>(entries[index - 1]))) {
      invalidate_compact_activity(index - 1);
    } else if (!added && is_compact_activity(entries[index])) {
      if (!output_chunk || (!detail_overrides_.empty() && details_expanded(compact_activity_start(index)))) {
        invalidate_compact_activity(index);
      }
      return;
    }
  }
  if (added) {
    if (user_message) preview_prompt_ = index;
    if (detail_level_ != TranscriptDetailLevel::Compact) {
      if (const auto* tool = std::get_if<ToolCall>(&entries[index])) {
        if (const auto counterpart = command_counterpart(tool->source)) {
          if (const auto paired = content_.tool_index({*counterpart, tool->tool_call_id})) invalidate(*paired);
        }
      }
    }
    return;
  }
  if (append && *append == std::get<Message>(entries[index]).text.size()) return;
  if (append && pending_append_ == index) return;
  if (append && replies_.contains(index)) {
    if (pending_append_ && *pending_append_ < index) {
      invalidate(index);
      return;
    }
    invalidate(index + 1);
    pending_append_ = index;
    return;
  }
  invalidate(index);
}

void Transcript::set_detail_level(TranscriptDetailLevel level) {
  if (level != detail_level_ || !detail_overrides_.empty() || compact_thought_expanded_) {
    restore_viewport_ = !following();
    invalidate(0);
    compact_headings_.clear();
    compact_thought_heading_.reset();
    visible_details_.clear();
  }
  detail_level_ = level;
  detail_overrides_.clear();
  compact_thought_expanded_ = false;
  leave_details();
  scroll_anchor_.reset();
}

bool Transcript::details_expanded(std::size_t entry) const {
  if (compact_thought_heading_ == entry) return compact_thought_expanded_;
  if (const auto* interaction = std::get_if<acp::InteractionEntry>(&content_.entries()[entry]);
      interaction && !interaction->response)
    return detail_overrides_.contains(entry);
  return (detail_level_ == TranscriptDetailLevel::Expanded) != detail_overrides_.contains(entry);
}

const std::vector<std::size_t>& Transcript::detail_headings() const {
  return detail_level_ == TranscriptDetailLevel::Compact ? compact_headings_ : content_.detail_entries();
}

bool Transcript::toggle_details(std::size_t entry) {
  const bool compact = detail_level_ == TranscriptDetailLevel::Compact;
  if (compact_thought_heading_ == entry) {
    if (entry + 1 != content_.entries().size()) return false;
    compact_thought_expanded_ = !compact_thought_expanded_;
  } else if (detail_overrides_.erase(entry) == 0) {
    detail_overrides_.insert(entry);
  }
  const auto heading = std::ranges::find(visible_details_, entry, &DetailsHeading::entry);
  scroll_anchor_ = heading != visible_details_.end() ? *heading : DetailsHeading{entry, height_ - 1, 0};
  invalidate(compact ? compact_activity_start(entry) : entry);
  return true;
}

bool Transcript::update_layout(int width) {
  if (width != width_) {
    width_ = width;
    invalidate(0);
  }
  const auto append = std::exchange(pending_append_, std::nullopt);
  if (append) {
    const auto& message = std::get<Message>(content_.entries()[*append]);
    replies_.at(*append).append(rows_, message.text, width);
  }
  const auto& entries = content_.entries();
  const bool rows_changed = append.has_value() || entry_rows_.size() < entries.size();
  const bool compact = detail_level_ == TranscriptDetailLevel::Compact;
  compact_headings_.erase(std::ranges::lower_bound(compact_headings_, entry_rows_.size()), compact_headings_.end());
  if (compact_thought_heading_ && *compact_thought_heading_ >= entry_rows_.size()) compact_thought_heading_.reset();
  while (entry_rows_.size() < entries.size()) {
    const auto index = entry_rows_.size();
    if (compact && is_compact_activity(entries[index])) {
      render_compact_activity(index, width);
    } else {
      render_entry(index, width);
    }
  }
  if (compact && rows_changed) {
    const auto& headings = detail_headings();
    if (selected_details_ && !std::ranges::binary_search(headings, *selected_details_)) leave_details();
    if (scroll_anchor_ && !std::ranges::binary_search(headings, scroll_anchor_->entry)) scroll_anchor_.reset();
  }

  // Map the remembered entry and offset back to a row after a detail change rebuilt the rows.
  if (std::exchange(restore_viewport_, false) && viewport_entry_ < entry_rows_.size()) {
    auto index = viewport_entry_;
    if (compact && entry_rows_[index].start == entry_end(index) && is_compact_activity(entries[index])) {
      index = compact_activity_start(index);
    }
    const auto first = entry_rows_[index].start;
    const auto end = std::max(first + 1, entry_end(index));
    top_ = static_cast<int>(first + std::min(viewport_offset_, end - first - 1));
  }
  return rows_changed;
}

void Transcript::start_entry(std::size_t index, StyleRole role) {
  auto previous = index;
  if (detail_level_ == TranscriptDetailLevel::Compact) {
    const auto hidden = std::ranges::lower_bound(entry_rows_, rows_.size(), {}, &EntryRows::start);
    previous = static_cast<std::size_t>(hidden - entry_rows_.begin());
  }
  // A user message supplies the separator for the entry that follows it.
  const auto& entries = content_.entries();
  const bool separator = previous == 0 ? is_user_message(entries[index]) : !is_user_message(entries[previous - 1]);
  entry_rows_.push_back({rows_.size(), rows_.size() + separator});
  if (separator) rows_.push_back({.text = {}, .role = role});
}

std::size_t Transcript::entry_end(std::size_t index) const {
  return index + 1 < entry_rows_.size() ? entry_rows_[index + 1].start : rows_.size();
}

std::size_t Transcript::compact_activity_start(std::size_t index) const {
  const auto& entries = content_.entries();
  while (index > 0 && is_compact_activity(entries[index - 1])) --index;
  return index;
}

void Transcript::invalidate_compact_activity(std::size_t index) {
  if (index >= entry_rows_.size()) return;
  restore_viewport_ = !following();
  invalidate(compact_activity_start(index));
}

void Transcript::invalidate(std::size_t index) {
  if (pending_append_ && *pending_append_ >= index) pending_append_.reset();
  replies_.erase(replies_.lower_bound(index), replies_.end());
  if (index < entry_rows_.size()) {
    rows_.resize(entry_rows_[index].start);
    entry_rows_.resize(index);
  }
}

void Transcript::render_entry(std::size_t index, int width) {
  const auto& entry = content_.entries()[index];
  start_entry(index, is_user_message(entry) ? StyleRole::UserMessage : StyleRole::Plain);
  if (const auto* message = std::get_if<Message>(&entry)) {
    if (message->role == Message::Role::Agent) {
      replies_[index].append(rows_, message->text, width);
    } else {
      render_message(*message, width);
    }
  } else if (const auto* notice = std::get_if<acp::Notice>(&entry)) {
    const bool error = notice->severity == "error";
    const bool warning = notice->severity == "warning";
    const auto label = error ? "Error" : warning ? "Warning" : "Notice";
    const auto role = error ? StyleRole::Error : warning ? StyleRole::Warning : StyleRole::Heading;
    wrap(rows_, std::format("{} {} {}", label, glyph::DETAIL_SEPARATOR, notice->title), width, role, {}, true);
    if (notice->description) wrap(rows_, *notice->description, width);
  } else {
    render_details(index, width, details_expanded(index));
  }
}

void Transcript::render_compact_activity(std::size_t first, int width) {
  struct Summary {
    ToolOutcome outcome;
    std::string_view label;
    StyleRole role;
    std::vector<std::pair<std::string_view, std::size_t>> counts{};
  };
  std::array summaries{
      Summary{ToolOutcome::Succeeded, "Succeeded", StyleRole::ActivitySucceeded},
      Summary{ToolOutcome::Failed, "Failed", StyleRole::Error},
      Summary{ToolOutcome::Cancelled, "Cancelled", StyleRole::Secondary},
      Summary{ToolOutcome::Finished, "Finished", StyleRole::Secondary},
  };
  const auto& entries = content_.entries();
  const bool expanded = detail_overrides_.contains(first);
  auto end = first;
  bool has_summary = false;
  std::vector<std::pair<std::size_t, HeadingStatus>> active;
  for (; end < entries.size() && is_compact_activity(entries[end]); ++end) {
    const auto* tool = std::get_if<ToolCall>(&entries[end]);
    if (!tool) continue;
    auto status = tool_heading_status(*tool);
    if (status.outcome == ToolOutcome::Active) {
      if (!expanded) active.emplace_back(end, std::move(status));
    } else if (tool->source != ActivityKind::Terminal || !content_.terminal_owner(tool->tool_call_id)) {
      has_summary = true;
      const auto outcome = compact_tool_outcome(content_, end, *tool, status.outcome);
      auto& counts = std::ranges::find(summaries, outcome, &Summary::outcome)->counts;
      const auto verb = tool_verb(*tool);
      const auto count = std::ranges::find_if(counts, [verb](const auto& count) { return count.first == verb; });
      if (count != counts.end()) {
        ++count->second;
      } else {
        counts.emplace_back(verb, 1);
      }
    }
  }
  const bool has_heading = has_summary || expanded;
  if (has_heading) {
    start_entry(first);
    compact_headings_.push_back(first);
    const auto marker = std::format("{} ", expanded ? glyph::EXPANDED : glyph::COLLAPSED);
    const std::string indent(string_width(marker), ' ');
    const auto separator = std::format(" {}", glyph::ACTIVITY_SUMMARY_SEPARATOR);
    std::string_view prefix = marker;
    if (!has_summary) wrap(rows_, "Activity", width, StyleRole::Secondary, prefix);
    for (const auto& [outcome, label, role, counts] : summaries) {
      if (counts.empty()) continue;
      std::string text = std::string(label) + separator;
      for (const auto& [verb, count] : counts) {
        text += ' ';
        text += verb;
        text += '(';
        text += std::to_string(count);
        text += ')';
      }
      const auto first_row = rows_.size();
      wrap(rows_, text, width, StyleRole::Plain, prefix);
      if (first_row < rows_.size()) {
        auto& heading_row = rows_[first_row];
        const auto label_start = heading_row.copy_prefix;
        const auto label_end = std::min(label_start + label.size(), heading_row.text.size());
        if (label_end > label_start) {
          heading_row.spans.push_back({label_start, label_end - label_start, StyleRole::ActivitySummaryLabel});
        }
        const auto counts_start = label_end + separator.size() + 1;
        if (counts_start < heading_row.text.size()) {
          heading_row.spans.push_back({counts_start, heading_row.text.size() - counts_start, role});
        }
        for (auto row = first_row + 1; row < rows_.size(); ++row) rows_[row].role = role;
      }
      prefix = indent;
    }
    auto& layout = entry_rows_.back();
    layout.heading_height = static_cast<int>(rows_.size() - layout.heading);
  }
  auto running = active.begin();
  for (auto index = first; index < end; ++index) {
    const bool heading_started = has_heading && index == first;
    if (expanded) {
      if (!heading_started) entry_rows_.push_back({rows_.size(), rows_.size()});
      render_details(index, width, true, true);
    } else if (running != active.end() && running->first == index) {
      if (!heading_started) start_entry(index);
      rows_.push_back(describe_tool_heading(std::get<ToolCall>(entries[index]), glyph::ACTIVITY_HEADING,
                                            std::move(running->second), width));
      ++running;
    } else if (index + 1 == entries.size() && std::holds_alternative<acp::ThoughtGroup>(entries[index])) {
      if (!heading_started) start_entry(index);
      compact_thought_heading_ = index;
      compact_headings_.push_back(index);
      render_details(index, width, compact_thought_expanded_);
    } else if (!heading_started) {
      entry_rows_.push_back({rows_.size(), rows_.size()});
    }
  }
}

void Transcript::render_message(const Message& message, int width) {
  switch (message.role) {
    case Message::Role::User:
      wrap(rows_, message.text, width, StyleRole::UserMessage, std::format("{} ", glyph::USER_MESSAGE_MARKER));
      rows_.push_back({.text = {}, .role = StyleRole::UserMessage});
      break;
    case Message::Role::Agent:
    case Message::Role::Thought:
      std::unreachable();
    case Message::Role::System:
      wrap(rows_, message.text, width, StyleRole::Warning, std::format("{} ", glyph::SYSTEM_MESSAGE_MARKER));
      break;
  }
}

void Transcript::render_details(std::size_t index, int width, bool expanded, bool nested) {
  const auto& entry = content_.entries()[index];
  const bool compact = detail_level_ == TranscriptDetailLevel::Compact;
  const auto* interaction = std::get_if<acp::InteractionEntry>(&entry);
  const bool toggleable = !compact || interaction || compact_thought_heading_ == index;
  const auto arrow = toggleable ? (expanded ? glyph::EXPANDED : glyph::COLLAPSED) : glyph::ACTIVITY_HEADING;
  const int heading_indent = nested ? std::min(2, std::max(0, width - 4)) : 0;
  width -= heading_indent;
  const int indent = std::min(4, std::max(0, width - 4));
  const int inner_width = width - indent;
  const auto heading = rows_.size();
  if (const auto* group = std::get_if<acp::ThoughtGroup>(&entry)) {
    rows_.push_back(thought_heading(*group, arrow, width, expanded));
    if (expanded) {
      const auto bullet = std::format("{} ", glyph::THINKING_BULLET);
      const auto prefix = inner_width >= string_width(bullet) + 2 ? std::string_view(bullet) : std::string_view{};
      for (const auto& message : group->messages) {
        wrap(rows_, message.text, inner_width, StyleRole::Thinking, prefix);
      }
    }
  } else if (const auto* tool = std::get_if<ToolCall>(&entry)) {
    const auto counterpart = command_counterpart(tool->source);
    const bool paired = counterpart && content_.tool_index({*counterpart, tool->tool_call_id}).has_value();
    rows_.push_back(describe_tool_heading(*tool, arrow, tool_heading_status(*tool), width, paired));
    if (expanded) {
      describe_tool(rows_, *tool, inner_width);
      const auto body = heading + 1;
      const auto count = rows_.size() - body;
      if (count > INLINE_TOOL_LINES) {
        const auto omitted = count - INLINE_TOOL_LINES + 1;
        rows_.erase(rows_.begin() + body, rows_.begin() + body + omitted - 1);
        rows_[body] = {fit_head(std::format("{} {} earlier lines {} M-x tools", glyph::TOOL_OUTPUT_OMISSION, omitted,
                                            glyph::DETAIL_SEPARATOR),
                                inner_width),
                       StyleRole::Secondary};
      }
    }
  } else if (interaction) {
    if (compact) compact_headings_.push_back(index);
    using enum acp::InteractionId::Kind;
    const auto kind = interaction->request.id.kind;
    const auto title = kind == Permission ? "Permission request" : kind == Form ? "Elicitation" : "URL elicitation";
    const auto role = kind == Permission ? StyleRole::Permission : StyleRole::Elicitation;
    const auto outcome = interaction_outcome(*interaction);
    rows_.push_back(
        {fit_head(std::format("{} {} {} {}", arrow, title, glyph::DETAIL_SEPARATOR, outcome), width), role});
    if (expanded) {
      if (const auto* permission = std::get_if<acp::PermissionRequest>(&interaction->request.context)) {
        describe_permission(rows_, *permission, inner_width);
      } else {
        const auto& context = std::get<std::string>(interaction->request.context);
        wrap(rows_, kind == Url ? "Host  " + context : context, inner_width);
      }
      if (interaction->response) {
        if (const auto& option = interaction->response->option) {
          wrap(rows_, "Choice  " + permission_value(option->name) + " [" + permission_label(option->kind) + "]",
               inner_width);
        }
      }
      const auto* response = interaction->response ? &*interaction->response : nullptr;
      const auto& labels = interaction->request.field_labels;
      std::size_t answer = 0;
      for (std::size_t field = 0; field < labels.size(); ++field) {
        auto label = permission_label(labels[field]);
        if (response && answer < response->fields.size() && response->fields[answer].field == field) {
          const auto& value = response->fields[answer++].value;
          label += "  " + (value ? interaction_value(*value) : "[redacted]");
        }
        wrap(rows_, label, inner_width);
      }
    }
  } else {
    const auto& compaction = std::get<acp::Compaction>(entry);
    rows_.push_back(describe_section_heading(arrow, "Context compaction", compaction.status, width));
    if (expanded && compaction.summary) {
      for (const auto& block : *compaction.summary) wrap(rows_, block, inner_width);
    }
    if ((expanded || compact) && compaction.error && !compaction.error->empty()) {
      wrap(rows_, *compaction.error, inner_width, StyleRole::Error);
    }
  }
  if (expanded && rows_.size() == heading + 1) wrap(rows_, "No details reported", inner_width, StyleRole::Secondary);
  if (heading_indent > 0) {
    auto& row = rows_[heading];
    row.text.insert(0, heading_indent, ' ');
    for (auto& span : row.spans) span.offset += heading_indent;
  }
  for (auto row = heading + 1; row < rows_.size(); ++row) rows_[row].text.insert(0, indent + heading_indent, ' ');
}

}  // namespace mitten::tui
