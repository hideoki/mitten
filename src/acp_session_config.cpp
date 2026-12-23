#include <algorithm>
#include <utility>

#include "acp_session.hpp"
#include "acp_wire.hpp"

namespace mitten::acp::wire {

struct SelectValue {
  std::string value;
  std::string name;
  std::optional<std::string> description;
};

struct SelectEntry {
  std::string value;
  std::string name;
  std::optional<std::string> description;
  std::vector<SelectValue> options;
};

struct ConfigEntry {
  std::string id;
  rpc::Raw config_id;
  std::string name;
  std::optional<std::string> description;
  std::optional<std::string> category;
  std::string type;
  std::optional<ConfigValue> current_value;
  std::vector<SelectEntry> options;
};

struct ConfigType {
  std::string type;
};

template <class T>
struct SetConfigParams {
  std::string_view session_id;
  std::string_view config_id;
  T value;
  std::optional<std::string_view> type;
};

struct AuthenticateParams {
  std::string_view method_id;
};

}  // namespace mitten::acp::wire

template <>
struct glz::meta<mitten::acp::wire::ConfigEntry> : glz::camel_case {};
template <class T>
struct glz::meta<mitten::acp::wire::SetConfigParams<T>> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::AuthenticateParams> : glz::camel_case {};

namespace mitten::acp {

using namespace wire;

bool Session::set_config(std::string_view id, const ConfigValue& value) {
  return set_config(id, value, false);
}

bool Session::set_config(std::string_view id, const ConfigValue& value, bool initial) {
  if (!initial && !can_set_config()) {
    report(pending_config_ ? "Wait for the current settings change to finish."
                           : "Wait until the agent is ready to change settings.");
    return false;
  }
  const auto option = std::ranges::find(config_options_, id, &ConfigOption::id);
  if (option == config_options_.end() || !std::ranges::contains(option->choices, value, &ConfigChoice::value)) {
    report("The setting '" + std::string(id) + "' or its requested value is unavailable in this session.");
    return false;
  }
  if (option->current == value && !config_unconfirmed_) return true;
  auto type = use_v2() ? std::optional<std::string_view>{"id"} : std::nullopt;
  if (std::holds_alternative<bool>(value)) type = "boolean";
  std::optional<rpc::Id> request_id;
  const bool sent = std::visit(
      [&](const auto& choice) {
        return request("session/set_config_option", SetConfigParams{session_id_, id, choice, type}, request_id);
      },
      value);
  if (!sent) {
    if (initial) {
      transport_error();
    } else {
      report("Could not send the settings change to the agent.");
    }
    return false;
  }
  pending_config_ = PendingConfig{std::move(*request_id), initial};
  if (state_ == State::Ready) set_idle();
  return true;
}

bool Session::replace_config(const std::vector<rpc::Raw>& options, bool reject_malformed) {
  std::vector<ConfigOption> decoded;
  bool malformed = false;
  for (const auto& raw : options) {
    const auto type = rpc::read<ConfigType>(raw.str);
    // Skip unsupported types before decoding, because their values can have any shape.
    if (type && !type->type.empty() && type->type != "boolean" && type->type != "select") continue;
    auto entry = rpc::read<ConfigEntry>(raw.str);
    auto id = !entry     ? std::string{}
              : use_v2() ? rpc::read<std::string>(entry->config_id.str).value_or(std::string{})
                         : std::move(entry->id);
    if (id.empty() || entry->type.empty() || entry->name.empty() || !entry->current_value ||
        std::holds_alternative<bool>(*entry->current_value) != (entry->type == "boolean")) {
      malformed = true;
      continue;
    }
    std::vector<ConfigChoice> choices;
    if (entry->type == "boolean") {
      choices = {{true, "On", {}}, {false, "Off", {}}};
    } else {
      for (auto& option : entry->options) {
        if (!option.value.empty()) {
          choices.push_back({std::move(option.value), std::move(option.name), std::move(option.description)});
        }
        for (auto& value : option.options) {
          if (!value.value.empty()) {
            choices.push_back({std::move(value.value), option.name + " / " + value.name, std::move(value.description)});
          }
        }
      }
    }
    // ACP v2 also requires the current value to be one of the choices.
    if (choices.empty() ||
        (use_v2() && !std::ranges::contains(choices, *entry->current_value, &ConfigChoice::value))) {
      malformed = true;
    }
    if (!choices.empty()) {
      decoded.push_back({std::move(id), std::move(entry->name), std::move(entry->description),
                         std::move(entry->category), std::move(*entry->current_value), std::move(choices)});
    }
  }
  if (malformed && reject_malformed) return false;
  config_options_ = std::move(decoded);
  config_unconfirmed_ = false;
  return true;
}

void Session::start_initial_settings() {
  if (initial_config_) {
    for (const auto& entry : *initial_config_) {
      const auto actual = std::ranges::find(config_options_, entry.config_id, &ConfigOption::id);
      if (actual == config_options_.end()) {
        report("The setting '" + entry.config_id + "' was not reported by the new session.");
      } else if (actual->current != entry.value) {
        report("The new session did not apply the requested value for '" + entry.config_id + "'.");
      }
    }
    initial_config_.reset();
    return;
  }
  initial_settings_ = options_.agent_settings;
  apply_initial_settings();
}

void Session::apply_initial_settings() {
  while (state_ == State::Ready && !initial_settings_.empty() && !connection_->reply_failure()) {
    const auto requested = [this](const ConfigOption& option) { return initial_settings_.contains(option.id); };
    auto option = std::ranges::find_if(config_options_, [&](const ConfigOption& candidate) {
      return (candidate.id == "model" || candidate.category == "model") && requested(candidate);
    });
    if (option == config_options_.end()) option = std::ranges::find_if(config_options_, requested);
    if (option == config_options_.end()) {
      for (const auto& [id, value] : initial_settings_) {
        report("The setting '" + id + "' is unavailable in this session.");
      }
      initial_settings_.clear();
      return;
    }
    const auto setting = initial_settings_.extract(option->id);
    set_config(setting.key(), setting.mapped(), true);
  }
}
bool Session::can_authenticate() const {
  return !use_v2() && (state_ == State::AuthenticationRequired || state_ == State::Ready || state_ == State::Closed);
}

void Session::authenticate(std::string_view method) {
  if (!can_authenticate()) {
    report("Wait until the agent is idle to sign in.");
    return;
  }
  const auto found = std::ranges::find(connection_->auth_methods(), method, &AuthMethod::id);
  if (found == connection_->auth_methods().end() || (found->type && *found->type != "agent")) {
    report("Select a listed agent authentication method, or sign in outside mitten and start it again");
    return;
  }

  authentication_was_required_ = state_ == State::AuthenticationRequired;
  state_ = State::Authenticating;
  status_ = "Authenticating";
  if (!request("authenticate", AuthenticateParams{method})) {
    transport_error();
  }
}

void Session::logout() {
  if (!connection_->capabilities().logout) {
    report("This agent does not support signing out through ACP.");
    return;
  }
  if (state_ != State::Ready && state_ != State::Closed) {
    report("Wait until the agent is idle to sign out.");
    return;
  }
  state_ = State::LoggingOut;
  status_ = "Signing out";
  if (!request("logout", EmptySessionResult{})) transport_error();
}

void Session::report_authentication_required(std::string reason) {
  state_ = State::AuthenticationRequired;
  status_ = "Authentication required";
  report(std::move(reason) + "\nUse M-x auth to list available sign-in methods.");
}

void Session::authentication_failed(std::string reason) {
  if (authentication_was_required_) {
    report_authentication_required(std::move(reason));
  } else {
    restore_idle_state();
    report(std::move(reason));
  }
}

bool Session::on_config_response(const rpc::Incoming& message) {
  if (!pending_config_ || message.id != pending_config_->id) return false;
  auto idle_status = std::move(std::exchange(pending_config_, {})->idle_status);
  if (!cancel_elicitations(message.id, false)) return true;
  if (state_ == State::SettingConfig) set_idle(std::move(idle_status));
  if (!use_v2() && state_ == State::Ready && message.error && message.error->code == AUTH_REQUIRED) {
    config_unconfirmed_ = true;
    report_authentication_required("Agent: " + message.error->message);
    return true;
  }
  if (message.error) {
    config_unconfirmed_ = true;
    if (state_ == State::Ready) status_ = "Ready · setting failed";
    report("Agent error " + std::to_string(message.error->code) + ": " + message.error->message);
  } else if (const auto result = rpc::read<SessionConfig>(message.result.str);
             !result || !result->config_options || !replace_config(*result->config_options, true)) {
    config_unconfirmed_ = true;
    report("Invalid session/set_config_option response");
  }
  apply_initial_settings();
  return true;
}

void Session::on_logout_response(const rpc::Incoming& message) {
  restore_idle_state();
  if (message.error) {
    report("Sign-out failed: " + message.error->message);
  } else if (!rpc::read<EmptySessionResult>(message.result.str)) {
    report("Invalid logout response");
  } else {
    report("Signed out. Use M-x auth to sign in again.");
  }
}

}  // namespace mitten::acp
