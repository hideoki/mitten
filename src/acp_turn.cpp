#include <algorithm>
#include <utility>

#include "acp_session.hpp"
#include "acp_wire.hpp"
#include "http_url.hpp"
#include "prompt_attachment.hpp"

namespace mitten::acp::wire::v1 {

struct PromptParams {
  std::string_view session_id;
  std::vector<Content> prompt;
};

struct PromptResult {
  std::string stop_reason;
};

struct PermissionParams {
  std::string session_id;
  rpc::Raw tool_call;
  std::vector<PermissionOption> options;
};

}  // namespace mitten::acp::wire::v1

namespace mitten::acp::wire {

struct PermissionOutcome {
  std::string_view outcome;
  std::optional<std::string> option_id;
};

struct PermissionResult {
  PermissionOutcome outcome;
};

struct ElicitationRequest {
  std::string mode;
  std::string message;
  std::optional<std::string> session_id;
  std::optional<rpc::Id> request_id;
  std::optional<rpc::Raw> requested_schema;
  std::optional<std::string> elicitation_id;
  std::optional<std::string> url;
};

struct FormAnswer {
  std::string_view action;
  std::optional<FormValues> content;
};

}  // namespace mitten::acp::wire

template <>
struct glz::meta<mitten::acp::wire::v1::PromptParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v1::PromptResult> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::v1::PermissionParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::PermissionOutcome> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::ElicitationRequest> : glz::camel_case {};

namespace mitten::acp {
namespace {

using InteractionOutcome = InteractionResolved::Outcome;

bool is_active(const ToolCall& tool) {
  return !tool.status || *tool.status == "pending" || *tool.status == "in_progress";
}

}  // namespace

using namespace wire;

bool Session::can_submit() const {
  return initial_settings_.empty() && !(pending_config_ && pending_config_->initial) &&
         (state_ == State::Ready || (use_v2() && (state_ == State::Running || state_ == State::Cancelling)));
}

bool Session::submit(std::string prompt, std::span<const Content> attachments) {
  if (!can_submit()) {
    report("Agent is not ready for a prompt");
    return false;
  }
  if (use_v2() && prompt.empty() && attachments.empty()) return false;
  if (!connection_->capabilities().images && std::ranges::contains(attachments, "image", &Content::type)) {
    report("The agent does not accept image prompts.");
    return false;
  }
  std::vector<Content> content;
  if (!prompt.empty() || attachments.empty()) {
    content = prompt_with_file_mentions(cwd_, prompt);
  }
  for (const auto& attachment : attachments) content.push_back(attachment);
  for (const auto& attachment : attachments) {
    if (!prompt.empty()) prompt += '\n';
    prompt += attachment.type == "resource_link" ? "[Linked: " : "[Attached: ";
    prompt += attachment.name.value_or(attachment.mime_type.value_or(attachment.type)) + "]";
  }
  if (use_v2()) {
    return submit_v2(std::move(content), std::move(prompt));
  }
  return start_v1_prompt({next_prompt_number(),
                          session_id_,
                          cwd_,
                          connection_->agent_name(),
                          {},
                          std::move(prompt),
                          std::move(content),
                          1});
}

bool Session::start_v1_prompt(UnansweredPrompt prompt) {
  pending_ = request_prompt(v1::PromptParams{session_id_, prompt.content});
  if (!pending_) return false;
  turn_tools_.clear();
  state_ = State::Running;
  status_ = "Running";
  emit(Message{Message::Role::User, prompt.text});
  v1_prompt_ = std::move(prompt);
  return true;
}

bool Session::can_cancel() const {
  if (state_ == State::Running) return true;
  return use_v2() && state_ == State::Cancelling &&
         (v2_waiting_for_work_ ||
          std::ranges::any_of(v2_prompts_, [](const auto& entry) { return !entry.second.cancel_requested; }));
}

std::expected<void, std::string_view> Session::send_cancel(const std::string& session_id) {
  return connection_->send(rpc::Request<SessionId>{.id = {}, .method = "session/cancel", .params = {session_id}});
}

std::expected<void, std::string> Session::cancel() {
  if (!can_cancel()) return {};
  if (const auto sent = send_cancel(session_id_); !sent) {
    return std::unexpected("Could not send the turn cancellation. " + std::string(sent.error()));
  }
  if (use_v2()) {
    cancel_v2();
    return {};
  }

  state_ = State::Cancelling;
  status_ = "Cancelling";
  for (auto& [id, tool] : turn_tools_) {
    if (is_active(tool)) {
      tool.status = "cancelled";
      emit(tool);
    }
  }
  if (!cancel_permissions() || !cancel_elicitations(pending_, true)) {
    return std::unexpected("Could not send an interaction cancellation. " + std::string(*connection_->reply_failure()));
  }
  return {};
}

void Session::on_prompt_response(std::string_view payload) {
  if (!cancel_permissions()) return;
  const auto result = rpc::read<v1::PromptResult>(payload);
  if (!result || result->stop_reason.empty()) {
    set_turn_ready("Ready · invalid prompt response");
    report("Invalid session/prompt response");
  } else if (result->stop_reason == "end_turn") {
    set_turn_ready();
  } else {
    set_turn_ready("Ready · " + result->stop_reason);
  }
}

void Session::set_turn_ready(std::string status) {
  finish_turn_timing();
  if (state_ == State::Running || state_ == State::Cancelling) ++completed_turns_;
  set_idle(std::move(status));
}

void Session::set_idle(std::string status) {
  if (pending_config_) {
    pending_config_->idle_status = std::move(status);
    state_ = State::SettingConfig;
    status_ = "Updating settings";
  } else {
    state_ = State::Ready;
    status_ = std::move(status);
  }
}

void Session::finish_turn_timing() {
  if (turn_timing_ && !turn_timing_->finished_at) {
    turn_timing_->finished_at = std::chrono::steady_clock::now();
  }
}

const PermissionRequest* Session::permission() const {
  if (permissions_.empty() || (use_v2() && opening())) return nullptr;
  return &permissions_.front().request;
}

const Elicitation* Session::next_elicitation(bool catalog) const {
  if (catalog && !pending_catalog_) return nullptr;
  const auto found = std::ranges::find_if(elicitations_, [&](const PendingElicitation& pending) {
    return (pending_catalog_ && pending.request_scope == pending_catalog_) == catalog;
  });
  return found == elicitations_.end() ? nullptr : &found->question;
}

const ElicitationForm* Session::form() const {
  const auto* question = elicitation();
  return question ? question->form() : nullptr;
}

const UrlElicitation* Session::url_elicitation() const {
  const auto* question = elicitation();
  return question ? question->url() : nullptr;
}

std::optional<std::uint64_t> Session::elicitation_sequence() const {
  const auto* question = elicitation();
  return question ? std::optional{question->sequence} : std::nullopt;
}

std::expected<void, std::string> Session::answer_form(FormAction action, FormValues values) {
  const auto* question = elicitation();
  if (!question || !question->form()) return std::unexpected("The question has closed.");
  return answer_elicitation(question->sequence, action, std::move(values));
}

std::expected<void, std::string> Session::answer_url(FormAction action) {
  const auto* question = elicitation();
  if (!question || !question->url()) return std::unexpected("The browser request has closed.");
  return answer_elicitation(question->sequence, action, std::nullopt);
}

std::expected<void, std::string> Session::answer_elicitation(std::uint64_t sequence, FormAction action,
                                                             std::optional<FormValues> values) {
  const auto pending = std::ranges::find_if(
      elicitations_, [sequence](const PendingElicitation& entry) { return entry.question.sequence == sequence; });
  if (pending == elicitations_.end()) return std::unexpected("This question is no longer pending.");
  const auto* form = pending->question.form();
  if ((form != nullptr) != values.has_value()) return std::unexpected("The answer does not match the question.");
  if (action == FormAction::Accept && form) {
    if (auto valid = validate_form(*form, *values); !valid) return valid;
  }
  if (action != FormAction::Accept) values.reset();
  const auto outcome = action == FormAction::Cancel    ? InteractionOutcome::Cancelled
                       : action == FormAction::Decline ? InteractionOutcome::Declined
                       : form                          ? InteractionOutcome::Answered
                                                       : InteractionOutcome::OpenApproved;
  InteractionResolved history{pending->history_id(), outcome};
  if (pending->recorded && values && form) {
    for (std::size_t index = 0; index < form->fields.size(); ++index) {
      const auto& field = form->fields[index];
      if (const auto value = values->find(field.name); value != values->end()) {
        history.fields.push_back({index, sensitive_form_field(field) ? std::nullopt : std::optional{value->second}});
      }
    }
  }
  if (!send_elicitation_answer(pending->id, action, std::move(values))) {
    return std::unexpected("Could not send the answer to the agent. " + std::string(*connection_->reply_failure()));
  }
  if (pending->recorded) emit(std::move(history));
  if (const auto* url = pending->question.url(); url && action == FormAction::Accept) accepted_urls_.insert(url->id);
  elicitations_.erase(pending);
  return {};
}

void Session::on_elicitation_complete(std::string_view params) {
  if (const auto data = rpc::read<ElicitationComplete>(params); data && accepted_urls_.erase(data->elicitation_id)) {
    report("The agent reported that the browser interaction completed.");
  }
}

std::optional<std::uint64_t> Session::permission_sequence() const {
  if (!permission()) return {};
  return permissions_.front().sequence;
}

std::expected<void, std::string> Session::choose_permission(std::optional<std::size_t> index) {
  const auto* request = permission();
  if (!request) return std::unexpected("This permission request is no longer pending.");
  if (index && *index >= request->options.size()) return std::unexpected("Invalid permission choice.");
  const auto& pending = permissions_.front();
  const auto option = index ? std::optional{request->options[*index].option_id} : std::nullopt;
  if (!answer_permission(pending.id, option)) {
    return std::unexpected("Could not send the permission answer to the agent. " +
                           std::string(*connection_->reply_failure()));
  }
  if (pending.recorded) {
    InteractionResolved history{{InteractionId::Kind::Permission, pending.sequence},
                                index ? InteractionOutcome::Selected : InteractionOutcome::Cancelled};
    if (index) history.option = request->options[*index];
    emit(std::move(history));
  }
  permissions_.pop_front();
  return {};
}

void Session::record_permission(PendingPermission& pending) {
  if (pending.recorded || opening() || session_id_.empty()) return;
  PermissionRequest context{pending.request.title,       pending.request.description, pending.request.subject, {},
                            pending.request.raw_subject, pending.request.raw_tool};
  if (auto* tool = std::get_if<ToolCall>(&context.subject)) {
    tool->raw_output.reset();
    tool->terminal_output.reset();
  }
  emit(InteractionStarted{{InteractionId::Kind::Permission, pending.sequence}, std::move(context)});
  pending.recorded = true;
}

void Session::record_elicitation(PendingElicitation& pending) {
  if (pending.request_scope || opening() || session_id_.empty()) return;
  const auto* form = pending.question.form();
  InteractionStarted history{pending.history_id(), form ? form->message : pending.question.url()->host};
  if (form) {
    history.field_labels.reserve(form->fields.size());
    for (const auto& field : form->fields) history.field_labels.push_back(field.title);
  }
  emit(std::move(history));
  pending.recorded = true;
}

void Session::on_request(const rpc::Id& id, std::string_view method, std::string_view params) {
  if (method == "elicitation/create") {
    on_elicitation_request(id, params);
    return;
  }
  if (method != "session/request_permission") {
    respond_error(id, -32601, use_v2() ? "Method not available in the ACP v2 preview" : "Method not supported");
    return;
  }
  if (use_v2()) {
    on_v2_permission_request(id, params);
    return;
  }

  auto permission = rpc::read<v1::PermissionParams>(params);
  const auto subject = permission.and_then(
      [](const v1::PermissionParams& request) { return rpc::read<ToolCall>(request.tool_call.str); });
  if (!permission || permission->session_id.empty() ||
      (permission->session_id != session_id_ && permission->session_id != opening_id()) || !subject ||
      subject->tool_call_id.empty() || permission->options.empty() ||
      std::ranges::any_of(permission->options, [](const PermissionOption& option) {
        return option.option_id.empty() || option.name.empty() || option.kind.empty();
      })) {
    respond_error(id, -32602, "Invalid permission request");
    return;
  }
  if (state_ != State::Running && permission->session_id != opening_id()) {
    answer_permission(id, {});
    return;
  }
  if (std::ranges::any_of(permissions_, [&](const PendingPermission& entry) { return entry.id == id; })) {
    return;
  }
  update_tool(*subject);
  const auto& tool = turn_tools_.at(subject->tool_call_id);
  permissions_.push_back({id,
                          ++permission_sequence_,
                          {tool.title.value_or(tool.tool_call_id),
                           {},
                           tool,
                           std::move(permission->options),
                           {},
                           std::move(permission->tool_call)}});
  record_permission(permissions_.back());
}

void Session::on_elicitation_request(const rpc::Id& id, std::string_view params) {
  auto request = rpc::read<ElicitationRequest>(params);
  if (!request || (request->mode != "form" && request->mode != "url") || request->message.empty()) {
    respond_error(id, -32602, "Expected a form or URL elicitation request");
    return;
  }
  const bool session = request->session_id && !request->session_id->empty() &&
                       (*request->session_id == session_id_ || *request->session_id == opening_id());
  const auto* parent = request->request_id ? connection_->pending(*request->request_id) : nullptr;
  const bool pending = parent && parent->owner == handle_;
  if (state_ == State::Failed || request->session_id.has_value() == request->request_id.has_value() ||
      (!session && !pending)) {
    respond_error(id, -32602, "Invalid elicitation scope");
    return;
  }
  if (std::ranges::contains(elicitations_, id, &PendingElicitation::id)) {
    return;
  }
  const bool for_config = pending_config_ && request->request_id == pending_config_->id;
  if (!use_v2() && state_ == State::Cancelling && !for_config) {
    send_elicitation_answer(id, FormAction::Cancel);
    return;
  }
  if (request->mode == "url") {
    const auto host = request->url ? http_url_host(*request->url) : std::nullopt;
    if (!request->elicitation_id || request->elicitation_id->empty() || !host) {
      respond_error(id, -32602, "Expected an elicitation ID and an HTTP or HTTPS URL with an unambiguous host");
      return;
    }
    if (accepted_urls_.contains(*request->elicitation_id) ||
        std::ranges::any_of(elicitations_, [&](const PendingElicitation& pending) {
          const auto* question = pending.question.url();
          return question && question->id == *request->elicitation_id;
        })) {
      respond_error(id, -32602, "Duplicate URL elicitation ID");
      return;
    }
    UrlElicitation question{std::move(*request->elicitation_id), std::move(request->message), std::move(*request->url),
                           *host};
    elicitations_.push_back({id, std::move(request->request_id), {++next_elicitation_sequence_, std::move(question)}});
    record_elicitation(elicitations_.back());
    return;
  }
  if (!request->requested_schema) {
    respond_error(id, -32602, "Form elicitation requires a schema");
    return;
  }
  auto fields = read_form_schema(request->requested_schema->str);
  if (!fields) {
    respond_error(id, -32602, fields.error());
    return;
  }
  ElicitationForm question{std::move(request->message), std::move(*fields)};
  elicitations_.push_back({id, std::move(request->request_id), {++next_elicitation_sequence_, std::move(question)}});
  record_elicitation(elicitations_.back());
}

std::vector<rpc::Id> Session::inbound_requests() const {
  std::vector<rpc::Id> requests;
  requests.reserve(permissions_.size() + elicitations_.size());
  for (const auto& question : permissions_) requests.push_back(question.id);
  for (const auto& question : elicitations_) requests.push_back(question.id);
  return requests;
}

bool Session::has_url_elicitation(std::string_view id) const { return accepted_urls_.contains(id); }

void Session::on_cancel_request(std::string_view params) {
  const auto cancel = rpc::read<RequestAddress>(params);
  if (!cancel || !cancel->request_id) {
    return;
  }
  const auto found = std::ranges::find(permissions_, *cancel->request_id, &PendingPermission::id);
  if (found != permissions_.end()) {
    if (answer_permission(found->id, {})) {
      if (found->recorded)
        emit(InteractionResolved{{InteractionId::Kind::Permission, found->sequence}, InteractionOutcome::Withdrawn});
      permissions_.erase(found);
    }
    return;
  }
  const auto question = std::ranges::find(elicitations_, *cancel->request_id, &PendingElicitation::id);
  if (question != elicitations_.end() && send_elicitation_answer(question->id, FormAction::Cancel)) {
    if (question->recorded) emit(InteractionResolved{question->history_id(), InteractionOutcome::Withdrawn});
    elicitations_.erase(question);
  }
}

bool Session::cancel_permissions() {
  while (!permissions_.empty()) {
    const auto& pending = permissions_.front();
    if (!answer_permission(pending.id, {})) return false;
    if (pending.recorded)
      emit(InteractionResolved{{InteractionId::Kind::Permission, pending.sequence}, InteractionOutcome::Cancelled});
    permissions_.pop_front();
  }
  return true;
}

bool Session::cancel_elicitations(const std::optional<rpc::Id>& request_id, bool include_session) {
  for (auto question = elicitations_.begin(); question != elicitations_.end();) {
    const bool matches = question->request_scope ? question->request_scope == request_id : include_session;
    if (!matches) {
      ++question;
    } else if (send_elicitation_answer(question->id, FormAction::Cancel)) {
      if (question->recorded) emit(InteractionResolved{question->history_id(), InteractionOutcome::Cancelled});
      question = elicitations_.erase(question);
    } else {
      return false;
    }
  }
  return true;
}

bool Session::send_elicitation_answer(const rpc::Id& id, FormAction action, std::optional<FormValues> values) {
  const auto name = action == FormAction::Accept ? "accept" : action == FormAction::Decline ? "decline" : "cancel";
  return connection_->send_reply(rpc::Response<FormAnswer>{.id = id, .result = {name, std::move(values)}});
}

bool Session::answer_permission(const rpc::Id& id, std::optional<std::string> option) {
  const auto outcome = option ? "selected" : "cancelled";
  return connection_->send_reply(rpc::Response<PermissionResult>{.id = id, .result = {{outcome, std::move(option)}}});
}

void Session::respond_error(const rpc::Id& id, int code, std::string message) {
  connection_->send_reply(rpc::ErrorResponse{.id = id, .error = {code, std::move(message)}});
}

}  // namespace mitten::acp
