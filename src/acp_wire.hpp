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

// DTOs whose wire shape is identical in ACP v1 and v2. Shapes specific to one version live in wire::v1 or wire::v2
// beside the translation unit that encodes or decodes them.
namespace mitten::acp::wire {

inline constexpr int AUTH_REQUIRED = -32000;
inline constexpr int SESSION_NOT_FOUND = -32002;
inline constexpr int REQUEST_CANCELLED = -32800;

struct EmptySessionResult {};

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

struct SetTitleParams {
  std::string session_id;
  std::string title;
};

struct SetTitleResult {
  std::optional<std::string> title;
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
struct glz::meta<mitten::acp::wire::SetTitleParams> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::RequestAddress> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp::wire::ElicitationComplete> : glz::camel_case {};
