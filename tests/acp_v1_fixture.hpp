#pragma once

#include <gtest/gtest.h>

#include "acp_v1.hpp"
#include "agent_connection.hpp"
#include "json_rpc.hpp"
#include "transcript_content.hpp"

namespace mitten::test {

using acp_v1::Session;
using State = Session::State;

class AcpV1 : public testing::Test {
protected:
  explicit AcpV1(std::string resume_id = {}, SessionOptions options = {}, bool prefer_v2 = false)
      : connection(
            [this](std::string message) {
              if (!accepting_sends) return false;
              sent.push_back(std::move(message));
              return true;
            },
            prefer_v2),
        client(connection, "/workspace", std::move(resume_id), std::move(options)) {}

  void initialize(std::string_view result = R"({"protocolVersion":1,"agentInfo":{"name":"fixture","version":"2"}})",
                  bool terminal_auth = false) {
    client.start(terminal_auth);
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

  std::optional<acp_v1::SessionPage> take_session_page() {
    auto reply = client.take_catalog_reply();
    if (!reply || !reply->result) return {};
    return std::move(*reply->result);
  }

  void drain_transcript_events(acp_v1::TranscriptContent& transcript) {
    for (auto& event : client.take_events()) transcript.add(std::move(event));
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
  acp_v1::AgentConnection connection;
  Session client;
};

}  // namespace mitten::test
