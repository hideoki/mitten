#include <arpa/inet.h>

#include <algorithm>
#include <charconv>
#include <utility>

#include "acp_v1.hpp"
#include "acp_v1_wire.hpp"
#include "prompt_attachment.hpp"

namespace mitten::acp_v1::wire {

struct PromptParams {
  std::string_view session_id;
  std::vector<Content> prompt;
};

struct PromptResult {
  std::string stop_reason;
};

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

}  // namespace mitten::acp_v1::wire

template <>
struct glz::meta<mitten::acp_v1::wire::PromptParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::PromptResult> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::PermissionOutcome> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::ElicitationRequest> : glz::camel_case {};

namespace mitten::acp_v1 {
namespace {

bool is_active(const ToolCall& tool) {
  return !tool.status || *tool.status == "pending" || *tool.status == "in_progress";
}

std::optional<std::string> url_host(std::string_view url) {
  if ((!url.starts_with("https://") && !url.starts_with("http://")) ||
      std::ranges::any_of(url, [](unsigned char c) { return c <= 32 || c >= 127 || c == '\\'; })) {
    return {};
  }
  url.remove_prefix(url.find("://") + 3);
  const auto authority = url.substr(0, url.find_first_of("/?#"));
  if (authority.empty()) return {};
  auto host = authority;
  if (authority.starts_with('[')) {
    const auto end = authority.find(']');
    if (end == std::string_view::npos) return {};
    host = authority.substr(0, end + 1);
    in6_addr address{};
    const std::string literal(authority.substr(1, end - 1));
    if (inet_pton(AF_INET6, literal.c_str(), &address) != 1) return {};
  } else {
    host = authority.substr(0, authority.find(':'));
    if (host.empty() || !std::ranges::all_of(host, [](unsigned char c) {
          return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
        })) {
      return {};
    }
  }
  const auto suffix = authority.substr(host.size());
  if (!suffix.empty()) {
    if (!suffix.starts_with(':')) return {};
    unsigned port{};
    const auto [end, error] = std::from_chars(suffix.data() + 1, suffix.data() + suffix.size(), port);
    if (error != std::errc{} || end != suffix.data() + suffix.size() || port > 65535) return {};
  }
  return std::string(host);
}

}  // namespace

using namespace wire;

bool Session::can_submit() const {
  return initial_settings_.empty() &&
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
  PromptParams params{session_id_, {}};
  if (!prompt.empty() || attachments.empty()) {
    params.prompt = prompt_with_file_mentions(cwd_, prompt);
  }
  for (const auto& attachment : attachments) params.prompt.push_back(attachment);
  for (const auto& attachment : attachments) {
    if (!prompt.empty()) prompt += '\n';
    prompt += attachment.type == "resource_link" ? "[Linked: " : "[Attached: ";
    prompt += attachment.name.value_or(attachment.mime_type.value_or(attachment.type)) + "]";
  }
  if (use_v2()) {
    return submit_v2(std::move(params.prompt), std::move(prompt));
  }
  return start_v1_prompt({next_prompt_number(),
                          session_id_,
                          cwd_,
                          connection_->agent_name(),
                          {},
                          std::move(prompt),
                          std::move(params.prompt),
                          1});
}

bool Session::start_v1_prompt(UnansweredPrompt prompt) {
  pending_ = request_prompt(PromptParams{session_id_, prompt.content});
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

void Session::cancel() {
  if (!can_cancel()) return;
  if (use_v2()) {
    cancel_v2();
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
      emit(tool);
    }
  }
  if (cancel_permissions()) cancel_elicitations(pending_, true);
}

void Session::on_prompt_response(std::string_view payload) {
  if (!cancel_permissions()) return;
  const auto result = rpc::read<PromptResult>(payload);
  set_turn_ready();
  if (!result || result->stop_reason.empty()) {
    status_ = "Ready · invalid prompt response";
    report("Invalid session/prompt response");
  } else if (result->stop_reason == "end_turn") {
    status_ = "Ready";
  } else {
    status_ = "Ready · " + result->stop_reason;
  }
}

void Session::set_turn_ready() {
  if (state_ == State::Running || state_ == State::Cancelling) ++completed_turns_;
  state_ = State::Ready;
}

const PermissionRequest* Session::permission() const {
  return permissions_.empty() ? nullptr : &permissions_.front().request;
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
  if (!send_elicitation_answer(pending->id, action, std::move(values))) {
    return std::unexpected("Could not send the answer to the agent.");
  }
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
  if (permissions_.empty()) {
    return {};
  }
  return permissions_.front().sequence;
}

void Session::choose_permission(std::size_t index) {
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

void Session::on_request(const rpc::Id& id, std::string_view method, std::string_view params) {
  if (method == "elicitation/create") {
    on_elicitation_request(id, params);
    return;
  }
  if (method != "session/request_permission") {
    respond_error(id, -32601, "Method not supported");
    return;
  }

  auto permission = rpc::read<PermissionRequest>(params);
  if (!permission || permission->session_id.empty() ||
      (permission->session_id != session_id_ && permission->session_id != opening_id()) ||
      permission->tool_call.tool_call_id.empty() || permission->options.empty() ||
      std::ranges::any_of(permission->options, [](const PermissionOption& option) {
        return option.option_id.empty() || option.name.empty() || option.kind.empty();
      })) {
    respond_error(id, -32602, "Invalid permission request");
    return;
  }
  if (state_ != State::Running && permission->session_id != opening_id()) {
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
  if (!use_v2() && state_ == State::Cancelling) {
    send_elicitation_answer(id, FormAction::Cancel);
    return;
  }
  if (request->mode == "url") {
    const auto host = request->url ? url_host(*request->url) : std::nullopt;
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
      permissions_.erase(found);
    } else {
      transport_error();
    }
    return;
  }
  const auto question = std::ranges::find(elicitations_, *cancel->request_id, &PendingElicitation::id);
  if (question != elicitations_.end() && send_elicitation_answer(question->id, FormAction::Cancel)) {
    elicitations_.erase(question);
  }
}

bool Session::cancel_permissions() {
  while (!permissions_.empty()) {
    if (!answer_permission(permissions_.front().id, {})) {
      transport_error();
      return false;
    }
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
      question = elicitations_.erase(question);
    } else {
      return false;
    }
  }
  return true;
}

bool Session::send_elicitation_answer(const rpc::Id& id, FormAction action, std::optional<FormValues> values) {
  const auto name = action == FormAction::Accept ? "accept" : action == FormAction::Decline ? "decline" : "cancel";
  if (send(rpc::Response<FormAnswer>{.id = id, .result = {name, std::move(values)}})) {
    return true;
  }
  transport_error();
  return false;
}

bool Session::answer_permission(const rpc::Id& id, std::optional<std::string> option) {
  const auto outcome = option ? "selected" : "cancelled";
  return send(rpc::Response<PermissionResult>{.id = id, .result = {{outcome, std::move(option)}}});
}

void Session::respond_error(const rpc::Id& id, int code, std::string message) {
  if (!send(rpc::ErrorResponse{.id = id, .error = {code, std::move(message)}})) {
    transport_error();
  }
}

}  // namespace mitten::acp_v1
