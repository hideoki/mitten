#include "json_rpc.hpp"

namespace mitten::rpc {

std::expected<Incoming, std::string> parse(std::string_view line) {
  auto message = read<Incoming>(line);
  if (!message) {
    return message;
  }
  if (message->jsonrpc != "2.0") {
    return std::unexpected("Invalid JSON-RPC version");
  }
  const bool has_result = !message->result.str.empty();
  if (message->method) {
    if (message->method->empty() || has_result || message->error) {
      return std::unexpected("Invalid JSON-RPC request or notification");
    }
  } else if (!message->id || has_result == message->error.has_value()) {
    return std::unexpected("Invalid JSON-RPC response");
  }
  return message;
}

}  // namespace mitten::rpc
