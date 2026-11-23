#pragma once

#include <optional>
#include <string>
#include <vector>

#include "json_rpc.hpp"

namespace mitten::acp_v1::wire {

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

}  // namespace mitten::acp_v1::wire

template <>
struct glz::meta<mitten::acp_v1::wire::SessionConfig> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::SessionId> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::RequestAddress> : glz::camel_case {};
template <>
struct glz::meta<mitten::acp_v1::wire::ElicitationComplete> : glz::camel_case {};
