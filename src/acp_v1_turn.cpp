#include <algorithm>
#include <utility>

#include "acp_v1.hpp"
#include "acp_v1_wire.hpp"

namespace mitten::acp_v1::wire {

struct PromptParams {
  std::string_view session_id;
  std::vector<Content> prompt;
};

struct PromptResult {
  std::string stop_reason;
};

struct CancelRequest {
  std::optional<rpc::Id> request_id;
};

struct PermissionOutcome {
  std::string_view outcome;
  std::optional<std::string> option_id;
};

struct PermissionResult {
  PermissionOutcome outcome;
};

struct FormRequest {
  std::string mode;
  std::string message;
  std::optional<std::string> session_id;
  std::optional<rpc::Id> request_id;
  std::optional<rpc::Raw> requested_schema;
};

struct FormAnswer {
  std::string_view action;
  std::optional<FormValues> content;
};

}  // namespace mitten::acp_v1::wire

template <>
struct glz::meta<mitten::acp_v1::wire::PromptParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::PromptResult> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::CancelRequest> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::PermissionOutcome> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::FormRequest> : glz::camel_case {};

namespace mitten::acp_v1 {
namespace {

bool is_active(const ToolCall& tool) {
  return !tool.status || *tool.status == "pending" || *tool.status == "in_progress";
}

}  // namespace

using namespace wire;

bool Client::submit(std::string prompt, std::span<const Content> attachments) {
  if (state_ != State::Ready) {
    report("Agent is not ready for a prompt");
    return false;
  }
  if (!supports_images_ && std::ranges::contains(attachments, "image", &Content::type)) {
    report("The agent does not accept image prompts.");
    return false;
  }
  PromptParams params{session_id_, {}};
  if (!prompt.empty() || attachments.empty()) {
    params.prompt.push_back(Content{"text", prompt, {}});
  }
  for (const auto& attachment : attachments) params.prompt.push_back(attachment);
  if (!request("session/prompt", params)) {
    report("Could not send prompt. Agent connection is closed or the message exceeds the transport limit.");
    return false;
  }
  turn_tools_.clear();
  state_ = State::Running;
  status_ = "Running";
  for (const auto& attachment : attachments) {
    if (!prompt.empty()) prompt += '\n';
    prompt += "[Attached: " + attachment.name.value_or(attachment.mime_type.value_or(attachment.type)) + "]";
  }
  events_.emplace_back(Message{Message::Role::User, std::move(prompt)});
  return true;
}

void Client::cancel() {
  if (state_ != State::Running) {
    return;
  }
  if (!send(rpc::Request<SessionId>{.id = {}, .method = "session/cancel", .params = {session_id_}})) {
    transport_error();
    return;
  }

  state_ = State::Cancelling;
  status_ = "Cancelling";
  for (auto& [id, tool] : turn_tools_) {
    if (is_active(tool)) {
      tool.status = "cancelled";
      events_.emplace_back(tool);
    }
  }
  cancel_permissions();
  cancel_forms(pending_, true);
}

void Client::on_prompt_response(std::string_view payload) {
  cancel_permissions();
  if (state_ == State::Failed) {
    return;
  }
  const auto result = rpc::read<PromptResult>(payload);
  state_ = State::Ready;
  if (!result || result->stop_reason.empty()) {
    status_ = "Ready · invalid prompt response";
    report("Invalid session/prompt response");
  } else if (result->stop_reason == "end_turn") {
    status_ = "Ready";
  } else {
    status_ = "Ready · " + result->stop_reason;
  }
}

const PermissionRequest* Client::permission() const {
  return permissions_.empty() ? nullptr : &permissions_.front().request;
}

const ElicitationForm* Client::form() const { return forms_.empty() ? nullptr : &forms_.front().form; }

std::optional<std::uint64_t> Client::form_sequence() const {
  return forms_.empty() ? std::nullopt : std::optional{forms_.front().sequence};
}

std::expected<void, std::string> Client::answer_form(FormAction action, FormValues values) {
  if (forms_.empty()) {
    return std::unexpected("The question has closed.");
  }
  std::optional<FormValues> content;
  if (action == FormAction::Accept) {
    if (auto valid = validate_form(forms_.front().form, values); !valid) {
      return valid;
    }
    content = std::move(values);
  }
  if (!send_form_answer(forms_.front().id, action, std::move(content))) {
    return std::unexpected("Could not send the answer to the agent.");
  }
  forms_.pop_front();
  return {};
}

std::optional<std::uint64_t> Client::permission_sequence() const {
  if (permissions_.empty()) {
    return {};
  }
  return permissions_.front().sequence;
}

void Client::choose_permission(std::size_t index) {
  if (permissions_.empty() || index >= permissions_.front().request.options.size()) {
    return;
  }
  const auto& pending = permissions_.front();
  if (answer_permission(pending.id, pending.request.options[index].option_id)) {
    permissions_.pop_front();
  } else {
    transport_error();
  }
}

void Client::on_request(const rpc::Id& id, std::string_view method, std::string_view params) {
  if (method == "elicitation/create") {
    on_form_request(id, params);
    return;
  }
  if (method != "session/request_permission") {
    respond_error(id, -32601, "Method not supported");
    return;
  }

  auto permission = rpc::read<PermissionRequest>(params);
  if (!permission || permission->session_id != session_id_ || session_id_.empty() ||
      permission->tool_call.tool_call_id.empty() || permission->options.empty() ||
      std::ranges::any_of(permission->options, [](const PermissionOption& option) {
        return option.option_id.empty() || option.name.empty() || option.kind.empty();
      })) {
    respond_error(id, -32602, "Invalid permission request");
    return;
  }
  if (state_ != State::Running) {
    if (!answer_permission(id, {})) {
      transport_error();
    }
    return;
  }
  if (std::ranges::any_of(permissions_, [&](const PendingPermission& entry) { return entry.id == id; })) {
    return;
  }
  update_tool(permission->tool_call);
  permission->tool_call = turn_tools_.at(permission->tool_call.tool_call_id);
  permissions_.push_back({id, ++permission_sequence_, std::move(*permission)});
}

void Client::on_form_request(const rpc::Id& id, std::string_view params) {
  auto request = rpc::read<FormRequest>(params);
  if (!request || request->mode != "form" || !request->requested_schema || request->message.empty()) {
    respond_error(id, -32602, "Expected a form elicitation request");
    return;
  }
  const bool session = request->session_id && !session_id_.empty() && *request->session_id == session_id_;
  const bool pending = request->request_id && request->request_id == pending_;
  if (state_ == State::Failed || request->session_id.has_value() == request->request_id.has_value() ||
      (!session && !pending)) {
    respond_error(id, -32602, "Invalid elicitation scope");
    return;
  }
  if (std::ranges::contains(forms_, id, &PendingForm::id)) {
    return;
  }
  if (state_ == State::Cancelling) {
    send_form_answer(id, FormAction::Cancel);
    return;
  }
  auto fields = read_form_schema(request->requested_schema->str);
  if (!fields) {
    respond_error(id, -32602, fields.error());
    return;
  }
  forms_.push_back(
      {id, ++next_form_sequence_, std::move(request->request_id), {std::move(request->message), std::move(*fields)}});
}

void Client::on_cancel_request(std::string_view params) {
  const auto cancel = rpc::read<CancelRequest>(params);
  if (!cancel || !cancel->request_id) {
    return;
  }
  const auto found = std::ranges::find(permissions_, *cancel->request_id, &PendingPermission::id);
  if (found != permissions_.end()) {
    if (answer_permission(found->id, {})) {
      permissions_.erase(found);
    } else {
      transport_error();
    }
    return;
  }
  const auto form = std::ranges::find(forms_, *cancel->request_id, &PendingForm::id);
  if (form != forms_.end() && send_form_answer(form->id, FormAction::Cancel)) {
    forms_.erase(form);
  }
}

void Client::cancel_permissions() {
  while (!permissions_.empty()) {
    if (!answer_permission(permissions_.front().id, {})) {
      transport_error();
      return;
    }
    permissions_.pop_front();
  }
}

bool Client::cancel_forms(const std::optional<rpc::Id>& request_id, bool include_session) {
  for (auto form = forms_.begin(); form != forms_.end();) {
    const bool matches = form->request_scope ? form->request_scope == request_id : include_session;
    if (!matches) {
      ++form;
    } else if (send_form_answer(form->id, FormAction::Cancel)) {
      form = forms_.erase(form);
    } else {
      return false;
    }
  }
  return true;
}

bool Client::send_form_answer(const rpc::Id& id, FormAction action, std::optional<FormValues> values) {
  const auto name = action == FormAction::Accept ? "accept" : action == FormAction::Decline ? "decline" : "cancel";
  if (send(rpc::Response<FormAnswer>{.id = id, .result = {name, std::move(values)}})) {
    return true;
  }
  transport_error();
  return false;
}

bool Client::answer_permission(const rpc::Id& id, std::optional<std::string> option) {
  const auto outcome = option ? "selected" : "cancelled";
  return send(rpc::Response<PermissionResult>{.id = id, .result = {{outcome, std::move(option)}}});
}

void Client::respond_error(const rpc::Id& id, int code, std::string message) {
  if (!send(rpc::ErrorResponse{.id = id, .error = {code, std::move(message)}})) {
    transport_error();
  }
}

}  // namespace mitten::acp_v1
