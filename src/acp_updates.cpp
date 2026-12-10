#include <algorithm>
#include <cmath>
#include <expected>
#include <utility>
#include <variant>

#include "acp_session.hpp"
#include "acp_wire.hpp"

namespace mitten::acp::wire::v1 {

struct ContentUpdate {
  Content content;
  std::optional<std::string> message_id;
};

struct CommandsUpdate {
  std::vector<Command> available_commands;
};

struct PlanItems {
  std::optional<std::vector<rpc::Raw>> entries;
};

}  // namespace mitten::acp::wire::v1

namespace mitten::acp::wire {

struct UpdateKind {
  std::string session_update;
};

struct SessionInfoUpdate {
  rpc::Raw title;
  rpc::Raw updated_at;
};

struct CompactionUpdate {
  std::string compaction_id;
  std::string status;
  rpc::Raw summary;
  rpc::Raw error;
};

struct CompactionSummaryChunk {
  std::string compaction_id;
  Content content;
};

struct PlanContent {
  std::string plan_id;
  std::string type;
  std::optional<std::vector<rpc::Raw>> entries;
  std::optional<std::string> content;
  std::optional<std::string> path;
};

struct PlanUpdate {
  rpc::Raw plan;
};

struct PlanRemoved {
  std::string plan_id;
};

struct UsageUpdate {
  std::optional<std::uint64_t> used;
  std::optional<std::uint64_t> size;
  rpc::Raw cost;
};

struct V2UsageUpdate {
  rpc::Raw used;
  rpc::Raw size;
  rpc::Raw cost;
};

struct UsageCost {
  std::optional<double> amount;
  std::string currency;
};

}  // namespace mitten::acp::wire

template <>
struct glz::meta<mitten::acp::wire::UpdateKind> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v1::ContentUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::SessionInfoUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::CompactionUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::CompactionSummaryChunk> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v1::CommandsUpdate> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::PlanContent> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::PlanRemoved> : glz::camel_case {};

namespace mitten::acp {
namespace {

std::string content_text(const Content& content) {
  if (content.type == "text") return content.text.value_or("");
  return "[" + content.type + "]" + (content.uri ? " " + *content.uri : "");
}

std::optional<std::string> text_patch(const rpc::Raw& value) {
  if (value.str.empty()) return std::nullopt;
  if (value.str == "null") return std::string{};
  if (auto text = rpc::read<std::string>(value.str)) return std::move(*text);
  return std::nullopt;
}

// An omitted field keeps the value, `null` clears it, and a value replaces it.
template <class T>
using Patch = std::optional<std::optional<T>>;

// Returns an error for a malformed value so that the caller can reject the update.
std::expected<Patch<std::uint64_t>, std::monostate> count_patch(const rpc::Raw& value) {
  if (value.str.empty()) return Patch<std::uint64_t>{};
  if (value.str == "null") return Patch<std::uint64_t>{std::optional<std::uint64_t>{}};
  if (const auto count = rpc::read<std::uint64_t>(value.str)) return Patch<std::uint64_t>{*count};
  return std::unexpected(std::monostate{});
}

std::optional<SessionCost> read_cost(std::string_view json) {
  auto cost = rpc::read<wire::UsageCost>(json);
  if (!cost || !cost->amount || !std::isfinite(*cost->amount) || cost->currency.empty()) return std::nullopt;
  return SessionCost{*cost->amount, std::move(cost->currency)};
}

std::vector<PlanEntry> plan_entries(const std::vector<rpc::Raw>& items) {
  std::vector<PlanEntry> entries;
  for (const auto& item : items) {
    if (auto entry = rpc::read<PlanEntry>(item.str); entry && !entry->status.empty()) {
      entries.push_back(std::move(*entry));
    }
  }
  return entries;
}

void replace_plan(std::vector<Plan>& plans, Plan plan) {
  const auto previous = std::ranges::find(plans, plan.id, &Plan::id);
  if (previous == plans.end()) {
    plans.push_back(std::move(plan));
  } else {
    *previous = std::move(plan);
  }
}

}  // namespace

using namespace wire;

void Compaction::apply(Compaction update) {
  if (!update.status.empty()) {
    status = std::move(update.status);
    if (update.summary) summary = std::move(update.summary);
    if (update.error) error = std::move(update.error);
  } else if (update.summary) {
    if (!summary) summary.emplace();
    for (auto& block : *update.summary) summary->push_back(std::move(block));
  }
}

void Session::apply_v2_usage(std::string_view json) {
  const auto data = rpc::read<V2UsageUpdate>(json);
  if (!data) return;
  // `used` and `size` have no error default in the schema, so a malformed
  // value invalidates the whole update.
  const auto used = count_patch(data->used);
  const auto size = count_patch(data->size);
  if (!used || !size) return;

  if (*used || *size) {
    auto usage = context_usage_.value_or(ContextUsage{});
    if (*used) usage.used = **used;
    if (*size) usage.size = **size;
    if (usage.used || usage.size) {
      context_usage_ = usage;
    } else {
      context_usage_.reset();
    }
  }

  // A malformed cost falls back to the default patch, which keeps the value.
  if (data->cost.str == "null") {
    session_cost_.reset();
  } else if (!data->cost.str.empty()) {
    if (auto cost = read_cost(data->cost.str)) session_cost_ = std::move(cost);
  }
}

void Session::on_notification(std::string_view method, std::string_view params) {
  if (method == "$/cancel_request") {
    on_cancel_request(params);
    return;
  }
  if (method == "elicitation/complete") {
    on_elicitation_complete(params);
    return;
  }
  if (method != "session/update") {
    return;
  }

  auto update = rpc::read<SessionUpdate>(params);
  if (!update || update->session_id.empty() || update->update.str.empty()) {
    report("Invalid session/update notification");
    return;
  }
  if ((state_ == State::CreatingSession && update->session_id != session_id_) ||
      (state_ == State::LoadingSession && update->session_id == load_target_->session_id)) {
    early_updates_.add(std::move(*update));
  } else {
    on_session_update(*update);
  }
}

void Session::apply_update(const SessionUpdate& update) {
  if (use_v2())
    on_v2_update(update);
  else
    on_session_update(update);
}

void Session::on_session_update(const SessionUpdate& update, bool replaying) {
  if (session_id_.empty() || update.session_id != session_id_) {
    return;
  }

  const auto kind = rpc::read<UpdateKind>(update.update.str);
  if (!kind) {
    return;
  }
  if (kind->session_update == "available_commands_update") {
    if (auto data = rpc::read<v1::CommandsUpdate>(update.update.str)) {
      commands_ = std::move(data->available_commands);
    }
  } else if (kind->session_update == "config_option_update") {
    if (const auto data = rpc::read<SessionConfig>(update.update.str); data && data->config_options) {
      replace_config(*data->config_options);
    }
  } else if (kind->session_update == "plan") {
    if (auto data = rpc::read<v1::PlanItems>(update.update.str); data && data->entries) {
      if (data->entries->empty()) {
        std::erase_if(plans_, [](const Plan& plan) { return plan.id.empty(); });
      } else {
        replace_plan(plans_, {{}, plan_entries(*data->entries)});
      }
    }
  } else if (kind->session_update == "plan_update") {
    const auto data = rpc::read<PlanUpdate>(update.update.str);
    if (!data || data->plan.str.empty()) return;
    auto plan = rpc::read<PlanContent>(data->plan.str);
    if (!plan || plan->plan_id.empty()) return;
    if (plan->type == "items" && plan->entries) {
      replace_plan(plans_, {std::move(plan->plan_id), plan_entries(*plan->entries)});
    } else if (plan->type == "markdown" && plan->content) {
      replace_plan(plans_, {std::move(plan->plan_id), PlanMarkdown{std::move(*plan->content), std::move(plan->path)}});
    }
  } else if (kind->session_update == "plan_removed") {
    if (const auto data = rpc::read<PlanRemoved>(update.update.str); data && !data->plan_id.empty()) {
      std::erase_if(plans_, [&](const Plan& plan) { return plan.id == data->plan_id; });
    }
  } else if (kind->session_update == "usage_update") {
    if (use_v2()) {
      apply_v2_usage(update.update.str);
      return;
    }
    const auto data = rpc::read<UsageUpdate>(update.update.str);
    if (!data || !data->used || !data->size) return;
    if (*data->size > 0) {
      context_usage_ = ContextUsage{*data->used, *data->size};
    }
    if (!data->cost.str.empty() && data->cost.str != "null") {
      if (auto cost = read_cost(data->cost.str)) session_cost_ = std::move(cost);
    }
  } else if (kind->session_update == "session_info_update") {
    if (const auto data = rpc::read<SessionInfoUpdate>(update.update.str)) {
      if (auto title = text_patch(data->title)) session_metadata_.title = std::move(title);
      if (auto timestamp = text_patch(data->updated_at)) session_metadata_.updated_at = std::move(timestamp);
    }
  } else if (kind->session_update == "notice") {
    if (auto notice = rpc::read<Notice>(update.update.str);
        notice && !notice->severity.empty() && !notice->title.empty()) {
      emit(std::move(*notice));
    }
  } else if (kind->session_update == "compaction_update") {
    if (auto data = rpc::read<CompactionUpdate>(update.update.str);
        data && !data->compaction_id.empty() && !data->status.empty()) {
      Compaction event{std::move(data->compaction_id), std::move(data->status), {}, text_patch(data->error)};
      if (data->summary.str == "null") {
        event.summary.emplace();
      } else if (const auto blocks = rpc::read<std::vector<rpc::Raw>>(data->summary.str)) {
        event.summary.emplace();
        for (const auto& block : *blocks) {
          if (const auto content = rpc::read<Content>(block.str); content && !content->type.empty()) {
            event.summary->push_back(content_text(*content));
          }
        }
      }
      emit(std::move(event));
    }
  } else if (kind->session_update == "compaction_summary_chunk") {
    if (auto data = rpc::read<CompactionSummaryChunk>(update.update.str);
        data && !data->compaction_id.empty() && !data->content.type.empty()) {
      emit(Compaction{std::move(data->compaction_id), {}, std::vector{content_text(data->content)}, {}});
    }
  } else if (kind->session_update == "tool_call" || kind->session_update == "tool_call_update") {
    if (const auto data = rpc::read<ToolCall>(update.update.str); data && !data->tool_call_id.empty()) {
      update_tool(*data, kind->session_update == "tool_call");
    }
  } else if (kind->session_update == "agent_message_chunk" || kind->session_update == "agent_thought_chunk" ||
             (replaying && kind->session_update == "user_message_chunk")) {
    if (auto data = rpc::read<v1::ContentUpdate>(update.update.str); data && !data->content.type.empty()) {
      auto role = Message::Role::Agent;
      if (kind->session_update == "agent_thought_chunk") {
        role = Message::Role::Thought;
      } else if (kind->session_update == "user_message_chunk") {
        role = Message::Role::User;
      }
      auto text = content_text(data->content);
      if (!text.empty()) {
        emit(Message{role, std::move(text), true, std::move(data->message_id)});
      }
    }
  }
}

void Session::update_tool(const ToolCall& update, bool initial) {
  auto [entry, inserted] = turn_tools_.try_emplace(update.tool_call_id, update);
  auto& tool = entry->second;
  if (!inserted) {
    if (update.title) tool.title = update.title;
    if (update.kind) tool.kind = update.kind;
    if (update.status) tool.status = update.status;
    if (update.locations) tool.locations = update.locations;
    if (update.content) tool.content = update.content;
    if (update.raw_input) tool.raw_input = update.raw_input;
    if (update.raw_output) tool.raw_output = update.raw_output;
  }
  if (initial && !tool.status) {
    tool.status = "pending";
  }
  emit(tool);
}

}  // namespace mitten::acp
