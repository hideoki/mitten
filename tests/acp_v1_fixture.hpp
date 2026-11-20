#pragma once

#include <gtest/gtest.h>

#include "acp_v1.hpp"

namespace mitten::test {

using acp_v1::Client;
using State = Client::State;

class AcpV1 : public testing::Test {
protected:
  explicit AcpV1(std::string resume_id = {}, std::vector<McpServer> mcp_servers = {})
      : client(
            "/workspace",
            [this](std::string message) {
              if (!accepting_sends) return false;
              sent.push_back(std::move(message));
              return true;
            },
            std::move(resume_id), std::move(mcp_servers)) {}

  void initialize(std::string_view result = R"({"protocolVersion":1,"agentInfo":{"name":"fixture","version":"2"}})") {
    client.start();
    reply(result);
  }

  void ready() {
    initialize();
    reply(R"({"sessionId":"session"})");
    ASSERT_EQ(client.state(), State::Ready);
  }

  void reply(std::string_view result) {
    ASSERT_FALSE(sent.empty());
    const auto request = rpc::parse(sent.back());
    ASSERT_TRUE(request.has_value());
    ASSERT_TRUE(request->id.has_value());
    reply_to(*request->id, result);
  }

  void reply_to(const rpc::Id& id, std::string_view result) {
    auto response = glz::write_json(rpc::Response<rpc::Raw>{.id = id, .result = rpc::Raw{result}});
    ASSERT_TRUE(response.has_value());
    client.receive(*response);
  }

  void update(std::string_view data, std::string_view session = "session") {
    client.receive(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":")" + std::string(session) +
                   R"(","update":)" + std::string(data) + "}}");
  }

  void permission(std::string_view id) {
    client.receive(R"({"jsonrpc":"2.0","method":"session/request_permission","id":)" + std::string(id) +
                   R"(,"params":{"sessionId":"session","toolCall":{"toolCallId":"tool"},"options":[)" +
                   R"({"optionId":"allow","name":"Allow once","kind":"allow_once"},)" +
                   R"({"optionId":"deny","name":"Reject once","kind":"reject_once"}]}})");
  }

  std::vector<std::string> sent;
  bool accepting_sends = true;
  Client client;
};

}  // namespace mitten::test
