#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "acp_types.hpp"
#include "json_rpc.hpp"

namespace mitten::acp {

struct SessionUpdate {
  std::string session_id;
  rpc::Raw update;
};

}  // namespace mitten::acp

namespace mitten::acp::wire {

struct SystemPrompt {
  std::string_view mode = "append";
  std::vector<Content> content;
};

inline std::optional<SystemPrompt> system_prompt(const std::string& text) {
  if (text.empty()) return {};
  return SystemPrompt{.content = {Content{"text", text, {}}}};
}

struct OptionsRequest {
  std::string_view cwd;
  std::optional<std::vector<std::string>> additional_directories;
};

struct InitialConfig {
  std::string config_id;
  std::optional<std::string> type;
  ConfigValue value;
};

struct SessionConfig {
  std::optional<std::vector<rpc::Raw>> config_options;
};

struct SessionId {
  std::string session_id;
};

struct RequestAddress {
  std::optional<std::string> session_id;
  std::optional<rpc::Id> request_id;
};

struct ElicitationComplete {
  std::string elicitation_id;
};

}  // namespace mitten::acp::wire

template <>
struct glz::meta<mitten::acp::Content> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::FileChange> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::ToolContent> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::ToolCall> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::PermissionOption> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::SessionUpdate> : glz::camel_case {};

template <>
struct glz::meta<mitten::acp::wire::InitialConfig> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::OptionsRequest> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::SessionConfig> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::SessionId> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::RequestAddress> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::ElicitationComplete> : glz::camel_case {};
