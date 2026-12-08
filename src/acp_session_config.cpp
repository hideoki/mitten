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
  if (state_ != State::Ready && state_ != State::ReviewingOptions) {
    report("Wait until the agent is ready to change settings.");
    return false;
  }
  const auto option = std::ranges::find(config_options_, id, &ConfigOption::id);
  if (option == config_options_.end() || !std::ranges::contains(option->choices, value, &ConfigChoice::value)) {
    report("The setting '" + std::string(id) + "' or its requested value is unavailable in this session.");
    return false;
  }
  if (option->current == value && state_ != State::ReviewingOptions) {
    return true;
  }
  auto type = use_v2() ? std::optional<std::string_view>{"id"} : std::nullopt;
  if (std::holds_alternative<bool>(value)) type = "boolean";
  if (state_ == State::ReviewingOptions) {
    auto& entries = *initial_config_;
    std::erase_if(entries, [&](const auto& entry) { return entry.config_id == id; });
    entries.push_back({std::string(id), type ? std::optional<std::string>(*type) : std::nullopt, value});
    option->current = value;
    return true;
  }
  const bool sent = std::visit(
      [&](const auto& choice) {
        return request("session/set_config_option", SetConfigParams{session_id_, id, choice, type});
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
  state_ = State::SettingConfig;
  status_ = "Updating settings";
  return true;
}

void Session::replace_config(const std::vector<rpc::Raw>& options) {
  config_options_.clear();
  for (const auto& raw : options) {
    auto entry = rpc::read<ConfigEntry>(raw.str);
    if (!entry || entry->name.empty() || !entry->current_value) continue;
    auto id = use_v2() ? rpc::read<std::string>(entry->config_id.str).value_or(std::string{}) : std::move(entry->id);
    if (id.empty()) continue;
    std::vector<ConfigChoice> choices;
    if (entry->type == "boolean" && std::holds_alternative<bool>(*entry->current_value)) {
      choices = {{true, "On", {}}, {false, "Off", {}}};
    } else if (entry->type == "select" && std::holds_alternative<std::string>(*entry->current_value)) {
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
    if (!choices.empty()) {
      config_options_.push_back({std::move(id), std::move(entry->name), std::move(entry->description),
                                 std::move(entry->category), std::move(*entry->current_value), std::move(choices)});
    }
  }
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

void Session::on_config_response(const rpc::Incoming& message) {
  restore_idle_state();
  if (message.error) {
    if (state_ == State::Ready) status_ = "Ready · setting failed";
    report("Agent error " + std::to_string(message.error->code) + ": " + message.error->message);
  } else if (const auto result = rpc::read<SessionConfig>(message.result.str); result && result->config_options) {
    replace_config(*result->config_options);
  } else {
    report("Invalid session/set_config_option response");
  }
  apply_initial_settings();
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
