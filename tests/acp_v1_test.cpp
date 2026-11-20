#include "acp_v1.hpp"

#include <gtest/gtest.h>

namespace mitten {
namespace {

using acp_v1::Client;
using acp_v1::Message;
using acp_v1::ToolCall;
using State = Client::State;

TEST(JsonRpc, ParsesStringAndNumericIdsAndNullResults) {
  auto request = rpc::parse(R"({"jsonrpc":"2.0","id":"opaque","method":"a","params":{"extra":1}})");
  ASSERT_TRUE(request.has_value());
  ASSERT_TRUE(request->id.has_value());
  EXPECT_EQ(*request->id, rpc::Id{std::string("opaque")});
  EXPECT_EQ(request->params.str, R"({"extra":1})");

  auto response = rpc::parse(R"({"jsonrpc":"2.0","id":12,"result":null})");
  ASSERT_TRUE(response.has_value()) << response.error();
  ASSERT_TRUE(response->id.has_value());
  EXPECT_EQ(*response->id, rpc::Id{12});
  EXPECT_EQ(response->result.str, "null");
}

TEST(JsonRpc, RejectsMalformedMessagesAndConflictingResults) {
  EXPECT_FALSE(rpc::parse(R"({"jsonrpc":"1.0","method":"a"})"));
  EXPECT_FALSE(rpc::parse(R"({"jsonrpc":"2.0","id":1,"error":{"code":-1,"message":"failed"},"result":{}})"));
  EXPECT_FALSE(rpc::parse(R"({"jsonrpc":"2.0","id":1,"method":"a","result":{}})"));
  EXPECT_FALSE(rpc::parse(R"({"jsonrpc":"2.0","result":{}})"));
  EXPECT_FALSE(rpc::parse(R"({"jsonrpc":"2.0","id":1,"result":})"));
  EXPECT_FALSE(rpc::parse(R"({"jsonrpc":"2.0","method":"a"} false)"));
}

class AcpV1 : public testing::Test {
protected:
  explicit AcpV1(std::string resume_id = {}, std::vector<McpServer> mcp_servers = {})
      : client(
            "/workspace",
            [this](std::string message) {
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
    auto response = glz::write_json(rpc::Response<rpc::Raw>{.id = *request->id, .result = rpc::Raw{result}});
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
  Client client;
};

class AcpV1Resume : public AcpV1 {
protected:
  AcpV1Resume() : AcpV1("session") {}

  void begin_loading() {
    initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true}})");
    ASSERT_EQ(client.state(), State::LoadingSession);
  }
};

class AcpV1Mcp : public AcpV1 {
protected:
  AcpV1Mcp()
      : AcpV1({}, {McpServer{"local", "stdio", "/usr/bin/example", {"--stdio"}, {{"FLAG", "one"}}, {}, {}},
                   McpServer{"remote", "http", {}, {}, {}, "https://example.test/mcp", {{"X-Test", "two"}}}}) {}
};

TEST_F(AcpV1, AdvertisesSupportedCapabilitiesAndAppliesEarlyCommands) {
  initialize();
  ASSERT_EQ(sent.size(), 2);
  EXPECT_NE(sent[0].find(R"("protocolVersion":1)"), std::string::npos);
  EXPECT_NE(
      sent[0].find(
          R"("clientCapabilities":{"session":{"configOptions":{"boolean":{}},"notices":{},"compaction":{}},"elicitation":{"form":{}}})"),
      std::string::npos);
  EXPECT_NE(sent[0].find(R"("name":"mitten")"), std::string::npos);
  EXPECT_NE(sent[1].find(R"("cwd":"/workspace")"), std::string::npos);
  EXPECT_NE(sent[1].find(R"("mcpServers":[])"), std::string::npos);

  update(
      R"({"sessionUpdate":"available_commands_update","availableCommands":[{"name":"ask","description":"Ask","input":{"hint":"question"}}]})");
  update(R"({"sessionUpdate":"available_commands_update","availableCommands":[]})", "unrelated");
  reply(R"({"sessionId":"session","futureField":true})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.agent(), "fixture");
  ASSERT_EQ(client.commands().size(), 1);
  EXPECT_EQ(client.commands()[0].name, "ask");
  ASSERT_TRUE(client.commands()[0].input.has_value());
  EXPECT_EQ(client.commands()[0].input->hint, "question");
}

TEST_F(AcpV1, RefusesUnnegotiatedProtocolVersion) {
  initialize(R"({"protocolVersion":2})");
  EXPECT_EQ(sent.size(), 1);
  EXPECT_EQ(client.state(), State::Failed);
}

TEST_F(AcpV1, AppliesAllUpdatesBeforeSessionCreationIsConfirmed) {
  initialize();
  for (int i = 0; i < 150; ++i) {
    update(R"({"sessionUpdate":"usage_update","used":)" + std::to_string(i) + R"(,"size":200})");
  }
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.context_usage());
  EXPECT_EQ(client.context_usage()->used, 149);
}

TEST_F(AcpV1, RetainsTheActiveSessionWhenReplayExceedsTheBufferLimit) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true}})");
  reply(R"({"sessionId":"session"})");
  const acp_v1::SessionInfo target{"past", "/previous", {}, {}};
  ASSERT_TRUE(client.load_session(target));
  for (int i = 0; i <= 65536; ++i) {
    update(R"({"sessionUpdate":"usage_update","used":1,"size":20})", "past");
  }
  reply("{}");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "session");
  EXPECT_FALSE(client.context_usage());
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_TRUE(std::get<Message>(events.front()).text.contains("buffer limit"));
  ASSERT_TRUE(client.load_session(target));
  reply("{}");
  EXPECT_EQ(client.session_id(), "past");
}

TEST_F(AcpV1Mcp, PassesConfiguredServersToNewAndLoadedSessions) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true,"mcpCapabilities":{"http":true}}})");
  ASSERT_EQ(client.state(), State::CreatingSession);
  const auto request = rpc::parse(sent.back());
  ASSERT_TRUE(request);
  const std::string servers =
      R"([{"name":"local","command":"/usr/bin/example","args":["--stdio"],"env":[{"name":"FLAG","value":"one"}]},)"
      R"({"name":"remote","type":"http","url":"https://example.test/mcp","headers":[{"name":"X-Test","value":"two"}]}])";
  EXPECT_EQ(request->params.str, R"({"cwd":"/workspace","mcpServers":)" + servers + "}");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.load_session({"past", "/old", {}, {}}));
  const auto resumed = rpc::parse(sent.back());
  ASSERT_TRUE(resumed);
  EXPECT_EQ(resumed->params.str, R"({"sessionId":"past","cwd":"/old","mcpServers":)" + servers + "}");
}

TEST_F(AcpV1Mcp, RejectsRemoteTransportWithoutAnAgentCapability) {
  initialize();
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_EQ(sent.size(), 1);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_NE(std::get<Message>(events[0]).text.find("http transport"), std::string::npos);
}

TEST_F(AcpV1, ListsSessionsWithScopeAndOpaqueCursor) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true,"sessionCapabilities":{"list":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.list_sessions(false));
  ASSERT_EQ(client.state(), State::ListingSessions);
  EXPECT_EQ(rpc::parse(sent.back())->params.str, R"({"cwd":"/workspace"})");
  reply(
      R"({"sessions":[{"sessionId":"past","cwd":"/workspace","title":"Past","updatedAt":"2026-11-19T03:00:00Z"}],"nextCursor":"opaque"})");
  const auto page = client.take_session_page();
  ASSERT_TRUE(page);
  ASSERT_EQ(page->sessions.size(), 1);
  EXPECT_EQ(page->sessions[0].title, "Past");
  EXPECT_EQ(page->sessions[0].updated_at, "2026-11-19T03:00:00Z");
  ASSERT_TRUE(client.list_sessions(true, page->next_cursor));
  EXPECT_EQ(rpc::parse(sent.back())->params.str, R"({"cursor":"opaque"})");
  reply(R"({"sessions":[]})");
  EXPECT_FALSE(client.take_session_page()->next_cursor);
}

TEST_F(AcpV1, PresentsAndChangesAgentSuppliedConfigOptions) {
  initialize();
  reply(R"({"sessionId":"session","configOptions":[
    {"id":"model","name":"Model","type":"select","currentValue":"fast","options":[
      {"group":"recommended","name":"Recommended","options":[{"value":"fast","name":"Fast"},{"value":"deep","name":"Deep"}]}]},
    {"id":"verbose","name":"Verbose","type":"boolean","currentValue":false},
    {"id":"future","name":"Future","type":"future","currentValue":{"some":1}}
  ]})");
  ASSERT_EQ(client.config_options().size(), 2);
  EXPECT_EQ(client.config_options()[0].choices[1].name, "Recommended / Deep");
  EXPECT_FALSE(client.set_config("model", std::string("unknown")));
  ASSERT_TRUE(client.set_config("model", std::string("deep")));
  const auto set_model = rpc::parse(sent.back());
  ASSERT_TRUE(set_model) << sent.back();
  EXPECT_EQ(set_model->params.str, R"({"sessionId":"session","configId":"model","value":"deep"})");
  reply(R"({"configOptions":[{"id":"verbose","name":"Verbose","type":"boolean","currentValue":false}]})");
  ASSERT_EQ(client.config_options().size(), 1);
  EXPECT_EQ(client.config_options()[0].id, "verbose");
  ASSERT_TRUE(client.set_config("verbose", true));
  const auto set_boolean = rpc::parse(sent.back());
  ASSERT_TRUE(set_boolean) << sent.back();
  EXPECT_EQ(set_boolean->params.str, R"({"sessionId":"session","configId":"verbose","value":true,"type":"boolean"})");
  reply(R"({"configOptions":[{"id":"verbose","name":"Verbose","type":"boolean","currentValue":true}]})");
  ASSERT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.config_options()[0].current, acp_v1::ConfigValue{true});
  update(R"({"sessionUpdate":"config_option_update","configOptions":[]})");
  EXPECT_TRUE(client.config_options().empty());
}

TEST_F(AcpV1, ReplacesPlanAndKeepsValidContextUsageForTheActiveSession) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true}})");
  reply(R"({"sessionId":"session"})");
  EXPECT_FALSE(client.context_usage());
  update(
      R"({"sessionUpdate":"plan","entries":[{"content":"First","status":"pending"},{"content":"Second","status":"pending"}]})");
  ASSERT_EQ(client.plan().size(), 2);
  update(R"({"sessionUpdate":"plan","entries":[{"content":"Second","status":"in_progress"}]})");
  ASSERT_EQ(client.plan().size(), 1);
  EXPECT_EQ(client.plan()[0].status, "in_progress");

  update(R"({"sessionUpdate":"usage_update","used":50,"size":200})");
  update(R"({"sessionUpdate":"usage_update","used":80,"size":100})", "other");
  update(R"({"sessionUpdate":"usage_update","used":80,"size":0})");
  ASSERT_TRUE(client.context_usage());
  EXPECT_EQ(client.context_usage()->used, 50);
  EXPECT_EQ(client.context_usage()->size, 200);

  ASSERT_TRUE(client.load_session({"other", "/workspace", {}, {}}));
  reply("{}");
  EXPECT_FALSE(client.context_usage());
  EXPECT_TRUE(client.plan().empty());
}

TEST_F(AcpV1, PreservesTheCurrentSessionUntilASwitchSucceeds) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true}})");
  reply(R"({"sessionId":"session"})");
  EXPECT_FALSE(client.list_sessions(false));
  const acp_v1::SessionInfo previous{"past", "/previous", {}, {}};
  ASSERT_TRUE(client.load_session(previous));
  EXPECT_EQ(rpc::parse(sent.back())->params.str, R"({"sessionId":"past","cwd":"/previous","mcpServers":[]})");
  EXPECT_EQ(client.session_id(), "session");
  client.receive(R"({"jsonrpc":"2.0","id":3,"error":{"code":-32002,"message":"Unknown session"}})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.cwd(), "/workspace");
  ASSERT_TRUE(client.load_session(previous));
  update(R"({"sessionUpdate":"user_message_chunk","content":{"type":"text","text":"Previous prompt"}})", "past");
  reply("{}");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "past");
  EXPECT_EQ(client.cwd(), "/previous");
  const auto events = client.take_events();
  EXPECT_EQ(std::get<Message>(events.back()).text, "Previous prompt");
}

TEST_F(AcpV1, KeepsLiveUpdatesOnFailedLoadAndPublishesOnlyTheNewHistoryOnSuccess) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true}})");
  reply(R"({"sessionId":"session"})");
  const acp_v1::SessionInfo target{"past", "/previous", {}, {}};
  ASSERT_TRUE(client.load_session(target));
  update(R"({"sessionUpdate":"usage_update","used":1,"size":20})");
  update(R"({"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Discarded"}})", "past");
  client.receive(R"({"jsonrpc":"2.0","id":3,"error":{"code":-32002,"message":"Unknown session"}})");
  ASSERT_TRUE(client.context_usage());
  EXPECT_EQ(client.context_usage()->used, 1);

  ASSERT_TRUE(client.load_session(target));
  update(R"({"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Old session"}})");
  update(R"({"sessionUpdate":"user_message_chunk","content":{"type":"text","text":"New history"}})", "past");
  reply("{}");
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_EQ(std::get<Message>(events.front()).text, "New history");
}

TEST_F(AcpV1, ClosesSessionQuestionsOnlyAfterCommittingASwitch) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true}})");
  reply(R"({"sessionId":"session"})");
  const acp_v1::SessionInfo target{"past", "/previous", {}, {}};
  ASSERT_TRUE(client.load_session(target));
  client.receive(R"({"jsonrpc":"2.0","id":9,"method":"elicitation/create","params":{
    "mode":"form","sessionId":"session","message":"Continue?","requestedSchema":{"type":"object","properties":{}}}})");
  ASSERT_TRUE(client.form());
  reply("[]");
  EXPECT_EQ(client.session_id(), "session");
  EXPECT_TRUE(client.form());
  ASSERT_TRUE(client.load_session(target));
  reply("{}");
  EXPECT_FALSE(client.form());
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":9,"result":{"action":"cancel"}})");
}

TEST_F(AcpV1, AuthenticatesOnlyAdvertisedAgentMethods) {
  initialize(
      R"({"protocolVersion":1,"authMethods":[{"id":"shell","name":"Terminal","type":"terminal"},{"id":"agent","name":"Agent"}]})");
  client.receive(R"({"jsonrpc":"2.0","id":2,"error":{"code":-32000,"message":"Sign in"}})");
  ASSERT_EQ(client.state(), State::AuthenticationRequired);
  const auto events = client.take_events();
  ASSERT_FALSE(events.empty());
  const auto* guidance = std::get_if<Message>(&events.back());
  ASSERT_NE(guidance, nullptr);
  EXPECT_TRUE(guidance->text.contains("M-x auth"));
  client.authenticate("shell");
  EXPECT_EQ(sent.size(), 2);
  client.authenticate("agent");
  ASSERT_EQ(sent.size(), 3);
  EXPECT_NE(sent.back().find(R"("method":"authenticate")"), std::string::npos);
  EXPECT_NE(sent.back().find(R"("methodId":"agent")"), std::string::npos);
  reply("{}");
  EXPECT_EQ(client.state(), State::CreatingSession);
  reply(R"({"sessionId":"session"})");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV1Resume, LoadsHistoryBeforeAcceptingPromptsForTheSameSession) {
  begin_loading();
  ASSERT_EQ(sent.size(), 2);
  EXPECT_EQ(
      sent.back(),
      R"({"jsonrpc":"2.0","id":2,"method":"session/load","params":{"sessionId":"session","cwd":"/workspace","mcpServers":[]}})");
  EXPECT_FALSE(client.submit("Too early"));
  EXPECT_EQ(sent.size(), 2);
  client.take_events();

  update(
      R"({"sessionUpdate":"user_message_chunk","messageId":"user-1","content":{"type":"text","text":"Old prompt"}})");
  update(R"({"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Unrelated"}})", "other");
  for (int i = 0; i < 130; ++i) {
    update(R"({"sessionUpdate":"agent_message_chunk","messageId":"agent-1","content":{"type":"text","text":"chunk"}})");
  }
  update(R"({"sessionUpdate":"tool_call","toolCallId":"old-tool","status":"completed"})");
  EXPECT_TRUE(client.session_id().empty());
  EXPECT_TRUE(client.take_events().empty());

  reply(R"({"configOptions":[]})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "session");
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 132);
  const auto& user = std::get<Message>(events.front());
  EXPECT_EQ(user.role, Message::Role::User);
  EXPECT_EQ(user.text, "Old prompt");
  EXPECT_EQ(user.id, "user-1");
  const auto& last_chunk = std::get<Message>(events[130]);
  EXPECT_EQ(last_chunk.role, Message::Role::Agent);
  EXPECT_EQ(last_chunk.id, "agent-1");
  EXPECT_EQ(std::get<ToolCall>(events.back()).tool_call_id, "old-tool");

  ASSERT_TRUE(client.submit("Continue"));
  EXPECT_EQ(
      sent.back(),
      R"({"jsonrpc":"2.0","id":3,"method":"session/prompt","params":{"sessionId":"session","prompt":[{"type":"text","text":"Continue"}]}})");
  update(R"({"sessionUpdate":"user_message_chunk","content":{"type":"text","text":"Continue"}})");
  EXPECT_EQ(client.take_events().size(), 1);
}

TEST_F(AcpV1Resume, RequiresAnAdvertisedLoadSessionCapability) {
  initialize();
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_EQ(sent.size(), 1);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_NE(std::get<Message>(events.front()).text.find("loadSession"), std::string::npos);
}

TEST_F(AcpV1Resume, RejectsAnExplicitlyDisabledLoadSessionCapability) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":false,"sessionCapabilities":{"resume":null}}})");
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_EQ(sent.size(), 1);
}

TEST_F(AcpV1Resume, ResumesWithTheAdvertisedCapabilityAndKeepsTheSessionId) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"resume":{}}}})");
  ASSERT_EQ(client.state(), State::LoadingSession);
  EXPECT_TRUE(client.can_reopen_sessions());
  EXPECT_FALSE(client.replays_session_history());
  EXPECT_EQ(
      sent.back(),
      R"({"jsonrpc":"2.0","id":2,"method":"session/resume","params":{"sessionId":"session","cwd":"/workspace","mcpServers":[]}})");
  update(
      R"({"sessionUpdate":"available_commands_update","availableCommands":[{"name":"ask","description":"Ask"}]})");
  EXPECT_TRUE(client.commands().empty());
  reply(R"({"configOptions":[]})");
  ASSERT_EQ(client.state(), State::Ready);
  ASSERT_EQ(client.commands().size(), 1);
  EXPECT_EQ(client.commands().front().name, "ask");
  ASSERT_TRUE(client.submit("Continue"));
  EXPECT_EQ(
      sent.back(),
      R"({"jsonrpc":"2.0","id":3,"method":"session/prompt","params":{"sessionId":"session","prompt":[{"type":"text","text":"Continue"}]}})");
}

TEST_F(AcpV1Resume, PrefersHistoryReplayWhenBothCapabilitiesAreAdvertised) {
  initialize(
      R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true,"sessionCapabilities":{"resume":{}}}})");
  ASSERT_EQ(client.state(), State::LoadingSession);
  EXPECT_TRUE(client.replays_session_history());
  EXPECT_TRUE(sent.back().contains(R"("method":"session/load")"));
}

TEST_F(AcpV1Resume, AppliesSessionMetadataDuringReplayAndHonorsPartialUpdates) {
  begin_loading();
  update(R"({"sessionUpdate":"session_info_update","title":"Original","updatedAt":"2026-11-20T04:00:00Z"})");
  EXPECT_FALSE(client.session_metadata().title);
  reply("{}");
  EXPECT_EQ(client.session_metadata().title, "Original");
  EXPECT_EQ(client.session_metadata().updated_at, "2026-11-20T04:00:00Z");
  update(R"({"sessionUpdate":"session_info_update","title":"Unrelated"})", "other");
  update(R"({"sessionUpdate":"session_info_update","updatedAt":null,"title":42})");
  EXPECT_EQ(client.session_metadata().title, "Original");
  ASSERT_TRUE(client.session_metadata().updated_at);
  EXPECT_TRUE(client.session_metadata().updated_at->empty());
  update(R"({"sessionUpdate":"session_info_update","title":null})");
  ASSERT_TRUE(client.session_metadata().title);
  EXPECT_TRUE(client.session_metadata().title->empty());
}

TEST_F(AcpV1, ReceivesNoticesForTheActiveSessionWithoutChangingReadiness) {
  ready();
  update(R"({"sessionUpdate":"notice","severity":"warning","title":"Service delayed","description":"Try again soon"})");
  update(R"({"sessionUpdate":"notice","severity":"error","title":"Another session"})", "other");
  update(R"({"sessionUpdate":"notice","severity":"info","title":""})");
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  const auto& notice = std::get<acp_v1::Notice>(events.front());
  EXPECT_EQ(notice.severity, "warning");
  EXPECT_EQ(notice.title, "Service delayed");
  EXPECT_EQ(notice.description, "Try again soon");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV1Resume, AppliesCompactionChunksAndPatchesToTheSameEntity) {
  begin_loading();
  update(R"({"sessionUpdate":"compaction_summary_chunk","compactionId":"first","content":{"type":"text","text":"one"}})");
  update(R"({"sessionUpdate":"compaction_update","compactionId":"second","status":"completed"})");
  update(R"({"sessionUpdate":"compaction_summary_chunk","compactionId":"first","content":{"type":"text","text":"two"}})");
  update(R"({"sessionUpdate":"compaction_update","compactionId":"first","status":"failed","error":"failure"})");
  EXPECT_TRUE(client.take_events().empty());
  reply("{}");
  auto events = client.take_events();
  ASSERT_EQ(events.size(), 4);
  acp_v1::Compaction first{"first", "in_progress", {}, {}};
  for (auto& event : events) {
    auto& patch = std::get<acp_v1::Compaction>(event);
    if (patch.compaction_id == first.compaction_id) first.apply(std::move(patch));
  }
  EXPECT_EQ(first.status, "failed");
  EXPECT_EQ(first.summary, (std::vector<std::string>{"one", "two"}));
  EXPECT_EQ(first.error, "failure");

  update(R"({"sessionUpdate":"compaction_update","compactionId":"first","status":"completed","summary":[false,{"type":"text","text":"replacement"}],"error":null})");
  events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  first.apply(std::get<acp_v1::Compaction>(std::move(events.front())));
  EXPECT_EQ(first.status, "completed");
  EXPECT_EQ(first.summary, (std::vector<std::string>{"replacement"}));
  ASSERT_TRUE(first.error);
  EXPECT_TRUE(first.error->empty());

  update(R"({"sessionUpdate":"compaction_update","compactionId":"first","status":"completed","summary":null})");
  events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  first.apply(std::get<acp_v1::Compaction>(std::move(events.front())));
  ASSERT_TRUE(first.summary);
  EXPECT_TRUE(first.summary->empty());
}

TEST_F(AcpV1, ReopensAListedSessionThroughResumeAndKeepsTheCurrentSessionOnFailure) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"list":{},"resume":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.list_sessions(true));
  reply(R"({"sessions":[{"sessionId":"past","cwd":"/previous","title":"Past session"}]})");
  const auto page = client.take_session_page();
  ASSERT_TRUE(page);
  ASSERT_EQ(page->sessions.size(), 1);
  ASSERT_TRUE(client.load_session(page->sessions.front()));
  EXPECT_TRUE(sent.back().contains(R"("method":"session/resume")"));
  EXPECT_TRUE(sent.back().contains(R"("cwd":"/previous")"));
  update(R"({"sessionUpdate":"usage_update","used":45,"size":100})", "past");
  client.receive(R"({"jsonrpc":"2.0","id":4,"error":{"code":-32002,"message":"Unknown session"}})");
  ASSERT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "session");
  EXPECT_EQ(client.cwd(), "/workspace");
  EXPECT_FALSE(client.context_usage());

  ASSERT_TRUE(client.load_session(page->sessions.front()));
  reply("{}");
  ASSERT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "past");
  EXPECT_EQ(client.cwd(), "/previous");
  EXPECT_FALSE(client.context_usage());
}

TEST_F(AcpV1Resume, RetriesTheSameLoadAfterAuthentication) {
  initialize(
      R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true},"authMethods":[{"id":"agent","name":"Agent"}]})");
  ASSERT_EQ(client.state(), State::LoadingSession);
  update(R"({"sessionUpdate":"user_message_chunk","content":{"type":"text","text":"Incomplete history"}})");
  client.receive(R"({"jsonrpc":"2.0","id":2,"error":{"code":-32000,"message":"Sign in"}})");
  ASSERT_EQ(client.state(), State::AuthenticationRequired);
  client.take_events();
  client.authenticate("agent");
  ASSERT_EQ(client.state(), State::Authenticating);
  reply("{}");
  ASSERT_EQ(client.state(), State::LoadingSession);
  EXPECT_EQ(
      sent.back(),
      R"({"jsonrpc":"2.0","id":4,"method":"session/load","params":{"sessionId":"session","cwd":"/workspace","mcpServers":[]}})");

  update(R"({"sessionUpdate":"user_message_chunk","content":{"type":"text","text":"Replayed history"}})");
  reply("{}");
  ASSERT_EQ(client.state(), State::Ready);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_EQ(std::get<Message>(events.front()).text, "Replayed history");
}

TEST_F(AcpV1Resume, DiscardsHistoryAndFailsWhenTheAgentRejectsTheLoad) {
  begin_loading();
  update(R"({"sessionUpdate":"user_message_chunk","content":{"type":"text","text":"Incomplete history"}})");
  client.receive(R"({"jsonrpc":"2.0","id":2,"error":{"code":-32002,"message":"Unknown session"}})");
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_TRUE(client.session_id().empty());
  EXPECT_EQ(sent.size(), 2);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_EQ(std::get<Message>(events.front()).text, "Agent error -32002: Unknown session");
}

TEST_F(AcpV1Resume, RejectsAnInvalidLoadResult) {
  begin_loading();
  reply("null");
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_TRUE(client.session_id().empty());
}

TEST_F(AcpV1, CreatesAnotherSessionAndSwitchesOnlyAfterSuccess) {
  ready();
  update(R"({"sessionUpdate":"session_info_update","title":"Old session"})");
  ASSERT_TRUE(client.new_session());
  EXPECT_EQ(sent.back(),
            R"({"jsonrpc":"2.0","id":3,"method":"session/new","params":{"cwd":"/workspace","mcpServers":[]}})");
  EXPECT_EQ(client.session_id(), "session");
  EXPECT_FALSE(client.submit("Wait until it opens"));
  update(R"({"sessionUpdate":"session_info_update","title":"Old session updated"})");
  update(R"({"sessionUpdate":"session_info_update","title":"Unconfirmed"})", "other");
  client.receive(R"({"jsonrpc":"2.0","id":3,"error":{"code":-32603,"message":"Creation failed"}})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "session");
  EXPECT_EQ(client.session_metadata().title, "Old session updated");

  ASSERT_TRUE(client.new_session());
  update(R"({"sessionUpdate":"available_commands_update","availableCommands":[{"name":"ask","description":"Ask"}]})",
         "other");
  reply(R"({"sessionId":"other"})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "other");
  EXPECT_FALSE(client.session_metadata().title);
  ASSERT_EQ(client.commands().size(), 1);
  EXPECT_EQ(client.commands().front().name, "ask");
  ASSERT_TRUE(client.submit("First prompt"));
  EXPECT_TRUE(sent.back().contains(R"("sessionId":"other")"));
  EXPECT_FALSE(client.new_session());
}

TEST_F(AcpV1, CanCreateASessionAfterClosingThePreviousOne) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"close":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.close_session());
  reply("{}");
  ASSERT_EQ(client.state(), State::Closed);
  ASSERT_TRUE(client.new_session());
  reply("null");
  EXPECT_EQ(client.state(), State::Closed);
  ASSERT_TRUE(client.new_session());
  reply(R"({"sessionId":"fresh"})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "fresh");
}

TEST_F(AcpV1, ClosesAnIdleSessionAndCanReopenItFromTheList) {
  initialize(
      R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true,"sessionCapabilities":{"list":{},"close":{}}}})");
  reply(R"({"sessionId":"session"})");
  EXPECT_TRUE(client.can_reopen_sessions());
  ASSERT_TRUE(client.close_session());
  EXPECT_EQ(sent.back(),
            R"({"jsonrpc":"2.0","id":3,"method":"session/close","params":{"sessionId":"session"}})");
  EXPECT_FALSE(client.submit("Too early"));
  EXPECT_EQ(client.session_id(), "session");
  client.receive(R"({"jsonrpc":"2.0","id":3,"error":{"code":-32603,"message":"Close failed"}})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "session");

  ASSERT_TRUE(client.close_session());
  reply("{}");
  EXPECT_EQ(client.state(), State::Closed);
  EXPECT_TRUE(client.session_id().empty());
  EXPECT_FALSE(client.submit("No open session"));
  ASSERT_TRUE(client.list_sessions(false));
  reply(R"({"sessions":[{"sessionId":"session","cwd":"/workspace"}]})");
  EXPECT_EQ(client.state(), State::Closed);
  const auto page = client.take_session_page();
  ASSERT_TRUE(page);
  ASSERT_EQ(page->sessions.size(), 1);
  ASSERT_TRUE(client.load_session(page->sessions.front()));
  client.receive(R"({"jsonrpc":"2.0","id":6,"error":{"code":-32002,"message":"Unknown session"}})");
  EXPECT_EQ(client.state(), State::Closed);
  ASSERT_TRUE(client.load_session(page->sessions.front()));
  reply("{}");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "session");
}

TEST_F(AcpV1, TreatsAnUnknownSessionAsAlreadyClosed) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"close":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.close_session());
  client.receive(R"({"jsonrpc":"2.0","id":3,"error":{"code":-32002,"message":"Unknown session"}})");
  EXPECT_EQ(client.state(), State::Closed);
  EXPECT_TRUE(client.session_id().empty());
  EXPECT_FALSE(client.submit("No open session"));
}

TEST_F(AcpV1, DeletesOnlyTheRequestedSessionAndWaitsForAcknowledgment) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"delete":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.can_delete_sessions());
  ASSERT_TRUE(client.delete_session("past"));
  EXPECT_EQ(sent.back(),
            R"({"jsonrpc":"2.0","id":3,"method":"session/delete","params":{"sessionId":"past"}})");
  EXPECT_FALSE(client.take_deleted_session());
  EXPECT_FALSE(client.delete_session("another"));
  reply("{}");
  EXPECT_EQ(client.take_deleted_session(), "past");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "session");

  ASSERT_TRUE(client.delete_session("session"));
  reply("null");
  EXPECT_FALSE(client.take_deleted_session());
  EXPECT_EQ(client.session_id(), "session");
  ASSERT_TRUE(client.delete_session("session"));
  reply("{}");
  EXPECT_EQ(client.take_deleted_session(), "session");
  EXPECT_EQ(client.state(), State::Closed);
  EXPECT_TRUE(client.session_id().empty());
}

TEST_F(AcpV1, TreatsAnUnknownSessionAsAlreadyDeleted) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"delete":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.delete_session("past"));
  client.receive(R"({"jsonrpc":"2.0","id":3,"error":{"code":-32002,"message":"Unknown session"}})");
  EXPECT_EQ(client.take_deleted_session(), "past");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "session");

  ASSERT_TRUE(client.delete_session("session"));
  client.receive(R"({"jsonrpc":"2.0","id":4,"error":{"code":-32002,"message":"Unknown session"}})");
  EXPECT_EQ(client.take_deleted_session(), "session");
  EXPECT_EQ(client.state(), State::Closed);
  EXPECT_TRUE(client.session_id().empty());
}

TEST_F(AcpV1, SkipsUnsupportedSessionMutations) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"close":null,"delete":null}}})");
  reply(R"({"sessionId":"session"})");
  EXPECT_FALSE(client.can_reopen_sessions());
  EXPECT_FALSE(client.can_delete_sessions());
  EXPECT_FALSE(client.delete_session("past"));
  EXPECT_FALSE(client.close_session());
  EXPECT_EQ(sent.size(), 2);
}

TEST_F(AcpV1, StreamsTextAndMergesToolUpdates) {
  ready();
  ASSERT_TRUE(client.submit("Line 1\n日本語"));
  EXPECT_EQ(sent.back().find('\n'), std::string::npos);
  EXPECT_NE(sent.back().find(R"(Line 1\n日本語)"), std::string::npos);
  EXPECT_FALSE(client.submit("Overlapping prompt"));
  client.take_events();

  update(R"({"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Other"}})", "other");
  update(R"({"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Hello "}})");
  update(R"({"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"world"}})");
  update(R"({"sessionUpdate":"tool_call","toolCallId":"tool","title":"Read a file","kind":"read"})");
  update(
      R"({"sessionUpdate":"tool_call_update","toolCallId":"tool","status":"completed","title":null,"rawOutput":"done",
    "content":[{"type":"diff","path":"/workspace/file","oldText":"old","newText":"new"}]})");
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 4);
  EXPECT_EQ(std::get<Message>(events[0]).text, "Hello ");
  EXPECT_EQ(std::get<Message>(events[1]).text, "world");
  EXPECT_EQ(std::get<ToolCall>(events[2]).status, "pending");
  EXPECT_EQ(std::get<ToolCall>(events[3]).status, "completed");
  EXPECT_EQ(std::get<ToolCall>(events[3]).title, "Read a file");
  const auto& completed = std::get<ToolCall>(events[3]);
  ASSERT_TRUE(completed.raw_output);
  EXPECT_EQ(completed.raw_output->str, R"("done")");
  ASSERT_TRUE(completed.content);
  ASSERT_EQ(completed.content->size(), 1);
  EXPECT_EQ(completed.content->front().old_text, "old");
  EXPECT_EQ(completed.content->front().new_text, "new");

  reply(R"({"stopReason":"end_turn"})");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV1, SendsAttachmentsAsPromptContentBlocks) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"promptCapabilities":{"image":true}}})");
  reply(R"({"sessionId":"session"})");
  const std::array attachments{
      acp_v1::Content{.type = "resource_link", .text = {}, .uri = "file:///workspace/a", .name = "a"},
      acp_v1::Content{.type = "image", .text = {}, .uri = {}, .mime_type = "image/png", .data = "YQ=="},
  };
  ASSERT_TRUE(client.submit("Compare", attachments));
  const auto request = rpc::parse(sent.back());
  ASSERT_TRUE(request) << sent.back();
  EXPECT_EQ(request->params.str, R"({"sessionId":"session","prompt":[{"type":"text","text":"Compare"},)"
                                 R"({"type":"resource_link","uri":"file:///workspace/a","name":"a"},)"
                                 R"({"type":"image","mimeType":"image/png","data":"YQ=="}]})");
}

TEST_F(AcpV1, ValidatesAndAnswersStructuredQuestions) {
  ready();
  ASSERT_TRUE(client.submit("Ask me"));
  client.receive(R"({"jsonrpc":"2.0","id":"question","method":"elicitation/create","params":{
    "mode":"form","sessionId":"session","message":"Choose a strategy","requestedSchema":{"type":"object","properties":{
      "copies":{"type":"integer","minimum":1,"maximum":3},
      "email":{"type":"string","format":"email"},
      "notify":{"type":"boolean","default":false},
      "strategy":{"type":"string","oneOf":[{"const":"safe","title":"Safe"},{"const":"fast","title":"Fast"}]},
      "tags":{"type":"array","minItems":1,"maxItems":2,"items":{"enum":["a","b","c"]}}
    },"required":["strategy","tags"]}}})");
  ASSERT_TRUE(client.form());
  ASSERT_EQ(client.form()->fields.size(), 5);
  EXPECT_EQ(client.form()->fields[2].initial, acp_v1::FormValue{false});
  const auto count = sent.size();
  EXPECT_FALSE(client.answer_form(acp_v1::FormAction::Accept));
  EXPECT_FALSE(client.answer_form(acp_v1::FormAction::Accept,
                                  {{"strategy", std::string("unknown")}, {"tags", std::vector<std::string>{"a"}}}));
  EXPECT_FALSE(client.answer_form(acp_v1::FormAction::Accept,
                                  {{"strategy", std::string("safe")}, {"tags", std::vector<std::string>{"a", "a"}}}));
  EXPECT_EQ(sent.size(), count);
  ASSERT_TRUE(client.answer_form(acp_v1::FormAction::Accept, {{"copies", std::int64_t{2}},
                                                              {"email", std::string("a@example.test")},
                                                              {"notify", true},
                                                              {"strategy", std::string("safe")},
                                                              {"tags", std::vector<std::string>{"a", "c"}}}));
  EXPECT_EQ(sent.back(),
            R"({"jsonrpc":"2.0","id":"question","result":{"action":"accept",)"
            R"("content":{"copies":2,"email":"a@example.test","notify":true,"strategy":"safe","tags":["a","c"]}}})");
  EXPECT_EQ(client.form(), nullptr);
}

TEST(Elicitation, AcceptsSchemaDefaultsAndRejectsUnknownChoiceItemTypes) {
  const auto empty = acp_v1::read_form_schema(R"({"required":null})");
  ASSERT_TRUE(empty);
  EXPECT_TRUE(empty->empty());
  EXPECT_FALSE(acp_v1::read_form_schema(R"({"required":["missing"]})"));
  EXPECT_FALSE(acp_v1::read_form_schema(R"({"properties":{"items":{"type":"array",
    "items":{"type":"_future","enum":["a"]}}}})"));
}

TEST_F(AcpV1, PreservesIntegerFormDefaultsBoundsAndAnswersExactly) {
  ready();
  client.receive(R"({"jsonrpc":"2.0","id":9,"method":"elicitation/create","params":{
    "mode":"form","sessionId":"session","message":"Choose an ID","requestedSchema":{"type":"object","properties":{
      "id":{"type":"integer","description":null,"minimum":9007199254740993,"maximum":9223372036854775807,
            "default":9007199254740993}},"required":["id"]}}})");
  ASSERT_TRUE(client.form());
  const auto& field = client.form()->fields.at(0);
  ASSERT_TRUE(field.initial);
  EXPECT_EQ(std::get<std::int64_t>(*field.initial), 9007199254740993LL);
  EXPECT_FALSE(client.answer_form(acp_v1::FormAction::Accept, {{"id", std::int64_t{9007199254740992LL}}}));
  EXPECT_FALSE(acp_v1::read_form_value(field.type, "9223372036854775808"));
  EXPECT_FALSE(acp_v1::read_form_value(field.type, "1.25"));
  const auto value = acp_v1::read_form_value(field.type, "9223372036854775807");
  ASSERT_TRUE(value);
  ASSERT_TRUE(client.answer_form(acp_v1::FormAction::Accept, {{"id", *value}}));
  EXPECT_EQ(sent.back(),
            R"({"jsonrpc":"2.0","id":9,"result":{"action":"accept","content":{"id":9223372036854775807}}})");
}

TEST_F(AcpV1, ScopesQuestionsAndClearsThemOnCancellation) {
  initialize();
  client.receive(R"({"jsonrpc":"2.0","id":42,"method":"elicitation/create","params":{
    "mode":"form","requestId":99,"message":"Invalid request","requestedSchema":{"type":"object","properties":{}}}})");
  ASSERT_TRUE(rpc::parse(sent.back())->error);
  EXPECT_EQ(rpc::parse(sent.back())->error->code, -32602);
  EXPECT_EQ(client.form(), nullptr);

  client.receive(R"({"jsonrpc":"2.0","id":43,"method":"elicitation/create","params":{
    "mode":"form","requestId":2,"message":"During setup","requestedSchema":{"type":"object","properties":{}}}})");
  ASSERT_TRUE(client.form());
  client.receive(R"({"jsonrpc":"2.0","method":"$/cancel_request","params":{"requestId":43}})");
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":43,"result":{"action":"cancel"}})");
  EXPECT_EQ(client.form(), nullptr);

  client.receive(R"({"jsonrpc":"2.0","id":44,"method":"elicitation/create","params":{
    "mode":"form","requestId":2,"message":"Try again","requestedSchema":{"type":"object","properties":{}}}})");
  ASSERT_TRUE(client.form());
  ASSERT_TRUE(client.answer_form(acp_v1::FormAction::Decline));
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":44,"result":{"action":"decline"}})");
  EXPECT_EQ(client.form(), nullptr);
  client.receive(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"session"}})");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV1, CancelsQuestionsArrivingWhileTheTurnIsCancelling) {
  ready();
  ASSERT_TRUE(client.submit("Prompt"));
  client.cancel();
  for (const auto scope : {R"("sessionId":"session")", R"("requestId":3)"}) {
    client.receive(R"({"jsonrpc":"2.0","id":9,"method":"elicitation/create","params":{)" + std::string(scope) +
                   R"(,"mode":"form","message":"Continue?","requestedSchema":{"type":"object","properties":{}}}})");
    EXPECT_FALSE(client.form());
    EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":9,"result":{"action":"cancel"}})");
  }
  client.receive(R"({"jsonrpc":"2.0","id":3,"result":{"stopReason":"cancelled"}})");
  EXPECT_TRUE(client.submit("Next prompt"));
}

TEST_F(AcpV1, RepliesWithExplicitSelectionAndPreservesPermissionIdType) {
  ready();
  ASSERT_TRUE(client.submit("Prompt"));
  update(
      R"({"sessionUpdate":"tool_call","toolCallId":"tool","title":"Read a file","kind":"read","rawInput":{"path":"file"}})");
  permission(R"("first")");
  permission("12");
  ASSERT_NE(client.permission(), nullptr);
  EXPECT_EQ(client.permission()->tool_call.title, "Read a file");
  ASSERT_TRUE(client.permission()->tool_call.raw_input.has_value());
  EXPECT_EQ(client.permission()->tool_call.raw_input->str, R"({"path":"file"})");
  const auto before = sent.size();
  client.choose_permission(100);
  EXPECT_EQ(sent.size(), before);
  client.choose_permission(1);
  EXPECT_EQ(sent.back(),
            R"({"jsonrpc":"2.0","id":"first","result":{"outcome":{"outcome":"selected","optionId":"deny"}}})");
  client.choose_permission(0);
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":12,"result":{"outcome":{"outcome":"selected","optionId":"allow"}}})");
  EXPECT_EQ(client.permission(), nullptr);
}

TEST_F(AcpV1, CancelsAllPendingPermissionsAndStillAcceptsToolUpdates) {
  ready();
  ASSERT_TRUE(client.submit("Prompt"));
  permission(R"("first")");
  permission("9");
  client.take_events();
  const auto before = sent.size();
  client.cancel();
  client.cancel();
  ASSERT_EQ(sent.size(), before + 3);
  EXPECT_EQ(sent[before], R"({"jsonrpc":"2.0","method":"session/cancel","params":{"sessionId":"session"}})");
  EXPECT_EQ(sent[before + 1], R"({"jsonrpc":"2.0","id":"first","result":{"outcome":{"outcome":"cancelled"}}})");
  EXPECT_EQ(sent[before + 2], R"({"jsonrpc":"2.0","id":9,"result":{"outcome":{"outcome":"cancelled"}}})");
  ASSERT_EQ(client.state(), State::Cancelling);
  ASSERT_EQ(client.permission(), nullptr);

  const auto cancelled = client.take_events();
  ASSERT_EQ(cancelled.size(), 1);
  EXPECT_EQ(std::get<ToolCall>(cancelled[0]).status, "cancelled");
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"tool","status":"failed"})");
  const auto updated = client.take_events();
  ASSERT_EQ(updated.size(), 1);
  EXPECT_EQ(std::get<ToolCall>(updated[0]).status, "failed");

  permission("10");
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":10,"result":{"outcome":{"outcome":"cancelled"}}})");
  client.receive(R"({"jsonrpc":"2.0","id":3,"result":{"stopReason":"cancelled"}})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.status(), "Ready · cancelled");
}

TEST_F(AcpV1, CancelsOnlyThePermissionNamedByAgent) {
  ready();
  ASSERT_TRUE(client.submit("Prompt"));
  permission(R"("first")");
  permission("9");
  client.receive(R"({"jsonrpc":"2.0","method":"$/cancel_request","params":{"requestId":"first"}})");
  EXPECT_EQ(client.state(), State::Running);
  ASSERT_NE(client.permission(), nullptr);
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":"first","result":{"outcome":{"outcome":"cancelled"}}})");
  client.choose_permission(1);
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":9,"result":{"outcome":{"outcome":"selected","optionId":"deny"}}})");
}

TEST_F(AcpV1, DistinguishesSuccessivePermissionsWithTheSameId) {
  ready();
  ASSERT_TRUE(client.submit("Prompt"));
  permission("9");
  const auto sequence = client.permission_sequence();
  ASSERT_TRUE(sequence.has_value());
  client.receive(R"({"jsonrpc":"2.0","method":"$/cancel_request","params":{"requestId":9}})");
  permission("9");
  ASSERT_TRUE(client.permission_sequence().has_value());
  EXPECT_NE(client.permission_sequence(), sequence);
}

TEST_F(AcpV1, RejectsUnsupportedRequestsAndIgnoresTheirNotifications) {
  ready();
  const auto before = sent.size();
  client.receive(R"({"jsonrpc":"2.0","method":"fs/read_text_file","params":{}})");
  EXPECT_EQ(sent.size(), before);
  client.receive(R"({"jsonrpc":"2.0","id":"read","method":"fs/read_text_file","params":{}})");
  ASSERT_EQ(sent.size(), before + 1);
  const auto error = rpc::parse(sent.back());
  ASSERT_TRUE(error.has_value());
  ASSERT_TRUE(error->error.has_value());
  EXPECT_EQ(error->error->code, -32601);
  client.receive(R"({"jsonrpc":"2.0","id":22,"method":"session/request_permission","params":{}})");
  EXPECT_NE(sent.back().find("-32602"), std::string::npos);
  EXPECT_EQ(client.permission(), nullptr);
}

}  // namespace
}  // namespace mitten
