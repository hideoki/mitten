#include "acp_v1_fixture.hpp"
#include "session_manager.hpp"

namespace mitten::test {
namespace {

using acp::ActivityId;
using acp::ActivityKind;
using acp::Message;

constexpr auto V2_INITIALIZE = R"({"protocolVersion":2,"info":{"name":"fixture","version":"2"},)"
                               R"("capabilities":{"session":{}}})";
constexpr auto V2_WITH_ROOTS = R"({"protocolVersion":2,"info":{"name":"fixture","version":"2"},)"
                               R"("capabilities":{"session":{"additionalDirectories":{}}}})";

class AcpV2 : public AcpV1 {
protected:
  explicit AcpV2(std::string resume_id = {}, SessionOptions options = {})
      : AcpV1(std::move(resume_id), std::move(options), true) {}

  void ready_v2() {
    initialize(V2_INITIALIZE);
    reply(R"({"sessionId":"session"})");
    ASSERT_EQ(client.state(), State::Ready);
  }

  void state_update(std::string_view state) {
    update(R"({"sessionUpdate":"state_update","state":")" + std::string(state) + R"("})");
  }

  void request_permission(std::string_view id, std::string_view params) {
    client.receive(R"({"jsonrpc":"2.0","method":"session/request_permission","id":)" + std::string(id) +
                   R"(,"params":)" + std::string(params) + '}');
  }

  void withdraw_request(std::string_view id) {
    client.receive(R"({"jsonrpc":"2.0","method":"$/cancel_request","params":{"requestId":)" + std::string(id) + "}}");
  }

  SessionSnapshot snapshot(bool stopped = false) const {
    return SessionSnapshot({1, 1}, 0, client, {}, false, stopped, false);
  }

  void error_reply(int code, std::string_view text, std::optional<rpc::Raw> data = {}) {
    const auto request = rpc::parse(sent.back());
    ASSERT_TRUE(request && request->id);
    error_reply_to(*request->id, {code, std::string(text), std::move(data)});
  }

  void error_reply_to(const rpc::Id& id, rpc::Error error) {
    const auto response = glz::write_json(rpc::ErrorResponse{.id = id, .error = std::move(error)});
    ASSERT_TRUE(response);
    client.receive(*response);
  }
};

TEST_F(AcpV2, TimesForegroundWorkAcrossFollowUpAcknowledgements) {
  ready_v2();
  state_update("running");
  EXPECT_FALSE(snapshot().turn_timing());
  state_update("idle");
  ASSERT_TRUE(client.submit("First prompt"));
  ASSERT_TRUE(snapshot().turn_timing());
  const auto start = snapshot().turn_timing()->started_at;
  reply(R"({"messageId":"first"})");
  EXPECT_FALSE(snapshot().turn_timing()->finished_at);
  state_update("running");
  ASSERT_TRUE(client.submit("Follow-up"));
  EXPECT_EQ(snapshot().turn_timing()->started_at, start);
  state_update("requires_action");
  reply(R"({"messageId":"second"})");
  EXPECT_FALSE(snapshot().turn_timing()->finished_at);
  state_update("idle");
  const auto finished = snapshot().turn_timing()->finished_at;
  ASSERT_TRUE(finished);
  EXPECT_GE(*finished, start);

  ASSERT_TRUE(client.submit("Rejected"));
  EXPECT_GE(snapshot().turn_timing()->started_at, *finished);
  error_reply(-32603, "Prompt failed");
  EXPECT_TRUE(snapshot().turn_timing()->finished_at);
}

TEST_F(AcpV2, PublishesInterleavedMessageEventsAndSettlesTurn) {
  ready_v2();
  ASSERT_TRUE(client.submit("Input"));
  const auto prompt = rpc::parse(sent.back());
  ASSERT_TRUE(prompt && prompt->id);
  state_update("running");
  update(R"({"sessionUpdate":"agent_message_chunk","messageId":"a","content":{"type":"text","text":"First "}})");
  update(R"({"sessionUpdate":"user_message","messageId":"user","content":[{"type":"text","text":"Input"}]})");
  update(R"({"sessionUpdate":"agent_message_chunk","messageId":"a","content":{"type":"text","text":"reply"}})");
  reply_to(*prompt->id, R"({"messageId":"user"})");
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_EQ(client.completed_turns(), 0);
  // The idle foreground state, not the prompt acknowledgement, completes the turn. The background notice counts it.
  state_update("idle");
  EXPECT_EQ(client.completed_turns(), 1);

  acp::TranscriptContent transcript;
  drain_transcript_events(transcript);
  const auto& entries = transcript.entries();
  ASSERT_EQ(entries.size(), 2);
  EXPECT_EQ(std::get<Message>(entries[0]).text, "First reply");
  EXPECT_EQ(std::get<Message>(entries[1]).text, "Input");
  EXPECT_EQ(client.permission(), nullptr);
  EXPECT_EQ(client.form(), nullptr);
  EXPECT_EQ(client.status(), "Ready");
}

TEST_F(AcpV2, NegotiatesWithV2FieldsAndAppliesBufferedUpdatesForTheNewSession) {
  initialize(V2_INITIALIZE, true);
  ASSERT_EQ(sent.size(), 2);
  const auto initialize_request = rpc::parse(sent.front());
  ASSERT_TRUE(initialize_request);
  EXPECT_EQ(initialize_request->method, "initialize");
  EXPECT_NE(initialize_request->params.str.find(R"("protocolVersion":2)"), std::string::npos);
  EXPECT_NE(initialize_request->params.str.find(R"("info":{)"), std::string::npos);
  EXPECT_NE(initialize_request->params.str.find(R"("capabilities":{"elicitation":{"form":{},"url":{}}})"),
            std::string::npos);
  const auto new_session = rpc::parse(sent.back());
  ASSERT_TRUE(new_session);
  EXPECT_EQ(new_session->method, "session/new");
  EXPECT_EQ(new_session->params.str, R"({"cwd":"/workspace"})");

  update(R"({"sessionUpdate":"state_update","state":"idle"})", "other");
  state_update("running");
  reply(R"({"sessionId":"session"})");
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_EQ(client.protocol_version(), 2);
  EXPECT_EQ(client.agent(), "fixture");
  EXPECT_FALSE(client.can_authenticate());
}

TEST_F(AcpV2, StartsFullV1InitializationOnlyAfterTheConnectionIsReplaced) {
  initialize(R"({"protocolVersion":1,"agentInfo":{"name":"legacy","version":"1"}})", true);
  ASSERT_TRUE(client.needs_v1_fallback());
  EXPECT_EQ(sent.size(), 1);
  client.receive(R"({"jsonrpc":"2.0","id":"old","method":"example"})");
  EXPECT_EQ(sent.size(), 1);

  client.start_v1_fallback();
  ASSERT_EQ(sent.size(), 2);
  EXPECT_FALSE(client.needs_v1_fallback());
  EXPECT_EQ(client.protocol_version(), 1);
  EXPECT_NE(sent.back().find(R"("protocolVersion":1)"), std::string::npos);
  EXPECT_NE(sent.back().find(R"("clientCapabilities":{)"), std::string::npos);
  EXPECT_NE(sent.back().find(R"("auth":{"terminal":true})"), std::string::npos);
  reply(R"({"protocolVersion":1})");
  EXPECT_EQ(client.state(), State::CreatingSession);
  EXPECT_NE(sent.back().find(R"("method":"session/new")"), std::string::npos);
}

TEST_F(AcpV2, SendsRootsOnlyWhenTheSelectedVersionNegotiatesSupport) {
  client.configure_workspace_roots({"/shared", "/different root"});
  initialize(V2_WITH_ROOTS);
  const auto create = rpc::parse(sent.back());
  ASSERT_TRUE(create);
  EXPECT_EQ(create->method, "session/new");
  EXPECT_EQ(create->params.str, R"({"cwd":"/workspace","additionalDirectories":["/shared","/different root"]})");
  reply(R"({"sessionId":"session"})");
  EXPECT_EQ(snapshot().additional_directories(), (std::vector<std::string>{"/shared", "/different root"}));
}

TEST_F(AcpV2, ReportsUnsupportedRootsBeforeCreatingASession) {
  client.configure_workspace_roots({"/shared"});
  initialize(V2_INITIALIZE);
  EXPECT_EQ(sent.size(), 1);
  EXPECT_EQ(client.state(), State::Failed);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_TRUE(std::get<Message>(events.front()).text.contains("session.additionalDirectories"));
}

TEST_F(AcpV2, SendsAppendModeOnNewAndResumeWhenSystemPromptsAreAdvertised) {
  client.configure_system_prompt({}, FilledPromptSnippet{{"Use {{_agent_name}}.", {"review", {}}}, {}});
  initialize(R"({"protocolVersion":2,"info":{"name":"fixture","version":"2"},)"
             R"("capabilities":{"session":{"systemPrompt":{"mode":{"override":{}}}}}})");
  const std::string prompt = R"("systemPrompt":{"mode":"append","content":[{"type":"text","text":"Use fixture."}]})";
  const auto create = rpc::parse(sent.back());
  ASSERT_TRUE(create);
  EXPECT_EQ(create->method, "session/new");
  EXPECT_EQ(create->params.str, R"({"cwd":"/workspace",)" + prompt + "}");
  reply(R"({"sessionId":"session"})");

  const acp::SessionInfo saved{"session", "/workspace", {}, {}};
  client.prepare_reopen(connection, saved, {}, {}, true);
  client.begin_open(saved);
  const auto resume = rpc::parse(sent.back());
  ASSERT_TRUE(resume);
  EXPECT_EQ(resume->method, "session/resume");
  EXPECT_EQ(resume->params.str,
            R"({"sessionId":"session","cwd":"/workspace","replayFrom":{"type":"start"},)" + prompt + "}");
}

TEST_F(AcpV2, ReportsAnExplicitSystemPromptWithoutCapabilityBeforeOpening) {
  client.configure_system_prompt({}, FilledPromptSnippet{{"Review carefully.", {"review", {}}}, {}});
  initialize(V2_INITIALIZE);
  EXPECT_EQ(sent.size(), 1);
  EXPECT_EQ(client.state(), State::Failed);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_TRUE(std::get<Message>(events.front()).text.contains("session.systemPrompt"));
}

TEST_F(AcpV2, ExplicitOmissionAllowsReopenWithoutSystemPromptSupport) {
  const acp::SessionInfo saved{"old", "/old", {}, {}};
  const AgentCommand command{.argv = {}, .env = {}, .session = {.mcp_servers = {}, .system_prompt = "Default"}};
  client.prepare_reopen(connection, saved, command, OmitSystemPrompt{});
  initialize(V2_INITIALIZE);
  const auto resume = rpc::parse(sent.back());
  ASSERT_TRUE(resume);
  EXPECT_EQ(resume->method, "session/resume");
  EXPECT_EQ(resume->params.str, R"({"sessionId":"old","cwd":"/old","replayFrom":{"type":"start"}})");
}

TEST_F(AcpV2, RetainsExplicitWorkspaceRootsWhenFallingBackToV1) {
  client.configure_workspace_roots({"/shared"});
  initialize(R"({"protocolVersion":1})");
  ASSERT_TRUE(client.needs_v1_fallback());
  client.start_v1_fallback();
  reply(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"additionalDirectories":{}}}})");
  const auto create = rpc::parse(sent.back());
  ASSERT_TRUE(create);
  EXPECT_EQ(create->method, "session/new");
  EXPECT_EQ(create->params.str, R"({"cwd":"/workspace","mcpServers":[],"additionalDirectories":["/shared"]})");
}

TEST_F(AcpV2, StopsOnUnsupportedVersionError) {
  client.start();
  error_reply(-32022, "Unsupported protocol version", rpc::Raw{R"({"requested":2,"supported":[3]})"});
  EXPECT_FALSE(client.needs_v1_fallback());
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_EQ(sent.size(), 1);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_EQ(std::get<Message>(events.front()).text, "Agent error -32022: Unsupported protocol version");
}

TEST_F(AcpV2, RejectsAnInitializeResponseWithoutImplementationInfo) {
  initialize(R"({"protocolVersion":2,"capabilities":{"session":{}}})");
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_EQ(sent.size(), 1);
}

TEST_F(AcpV2, RequiresTheSessionCapability) {
  initialize(R"({"protocolVersion":2,"info":{"name":"fixture","version":"2"},"capabilities":{"session":null}})");
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_EQ(sent.size(), 1);
}

TEST_F(AcpV2, AppliesToolPatchesAndStreamsStructuredContentWhileIdle) {
  ready_v2();
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"edit","title":"Edit files",)"
         R"("status":"in_progress","rawInput":{"file":"old"},"content":[{"type":"content",)"
         R"("content":{"type":"text","text":"checking"}}]})");
  update(R"({"sessionUpdate":"tool_call_content_chunk","toolCallId":"edit","content":{"type":"diff",)"
         R"("changes":[{"operation":"move","oldPath":"/old","path":"/new"},)"
         R"({"operation":"delete","path":"/image","fileType":"binary"}],)"
         R"("patch":{"format":"git_patch","text":"rename from /old\nrename to /new"}}})");
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"edit","title":42,)"
         R"("status":"completed","rawInput":null,"rawOutput":"done"})");
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"edit","content":null})");

  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 4);
  ASSERT_TRUE(std::holds_alternative<acp::ToolContentChunk>(events[1]))
      << (std::holds_alternative<Message>(events[1]) ? std::get<Message>(events[1]).text : "Unexpected event");
  const auto& chunk = std::get<acp::ToolContentChunk>(events[1]);
  EXPECT_EQ(chunk.tool_call_id, "edit");
  ASSERT_TRUE(chunk.content.changes);
  ASSERT_EQ(chunk.content.changes->size(), 2);
  EXPECT_EQ(chunk.content.changes->front().old_path, "/old");
  EXPECT_EQ(chunk.content.changes->back().file_type, "binary");
  ASSERT_TRUE(chunk.content.patch);
  EXPECT_EQ(chunk.content.patch->format, "git_patch");
  const auto& tool = std::get<acp::ToolCall>(events[2]);
  EXPECT_EQ(tool.title, "Edit files");
  EXPECT_EQ(tool.status, "completed");
  EXPECT_FALSE(tool.raw_input);
  ASSERT_TRUE(tool.raw_output);
  EXPECT_EQ(tool.raw_output->str, R"("done")");
  ASSERT_TRUE(tool.content);
  EXPECT_EQ(tool.content->size(), 2);
  EXPECT_FALSE(std::get<acp::ToolCall>(events[3]).content);
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV2, AppliesPermissionToolContextAndSendsOnlyExplicitChoices) {
  ready_v2();
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"t","title":"Read notes",)"
         R"("rawInput":{"path":"notes.txt"},"status":"pending","locations":[{"path":"/workspace/notes.txt"}]})");
  const auto sent_before = sent.size();
  request_permission("42", R"({"sessionId":"session","title":"Read this file?","description":"Review the path.",)"
                           R"("subject":{"type":"tool_call","toolCall":{"toolCallId":"t","status":"in_progress",)"
                           R"("locations":null,"name":"read_file","rawOutput":false,)"
                           R"("content":[{"type":"content","content":{"type":"text","text":"checking"}},)"
                           R"({"type":"_fixture","payload":123}],)"
                           R"("_meta":{"fixture":true},"futureField":[1]},"_meta":null},)"
                           R"("options":[{"optionId":"yes","name":"Allow once","kind":"allow_once"}]})");
  ASSERT_TRUE(client.permission() && client.permission()->tool());
  const auto& question = *client.permission();
  EXPECT_EQ(question.title, "Read this file?");
  EXPECT_EQ(question.description, "Review the path.");
  EXPECT_EQ(question.tool()->title, "Read notes");
  EXPECT_EQ(question.tool()->status, "in_progress");
  EXPECT_FALSE(question.tool()->locations);
  ASSERT_TRUE(question.tool()->raw_input);
  EXPECT_EQ(question.tool()->raw_input->str, R"({"path":"notes.txt"})");
  ASSERT_TRUE(question.tool()->raw_output);
  EXPECT_EQ(question.tool()->raw_output->str, "false");
  ASSERT_TRUE(question.tool()->content && question.tool()->content->size() == 2);
  EXPECT_EQ(question.tool()->content->back().type, "_fixture");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_TRUE(client.has_pending_work());
  EXPECT_FALSE(client.choose_permission(1));
  EXPECT_EQ(sent.size(), sent_before);
  ASSERT_TRUE(client.choose_permission(0));
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":42,"result":{"outcome":{"outcome":"selected","optionId":"yes"}}})");
  EXPECT_FALSE(client.permission());
  EXPECT_FALSE(client.has_pending_work());
}

TEST_F(AcpV2, RejectsMalformedPermissionToolPatchesWithoutChangingCachedContext) {
  ready_v2();
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"t","title":"Cached title","status":"pending",)"
         R"("locations":[{"path":"/workspace/notes.txt","line":1}]})");
  client.take_events();
  constexpr auto prefix = R"({"sessionId":"session","title":"Approve?","subject":{"type":"tool_call",)"
                          R"("toolCall":{"toolCallId":"t")";
  constexpr auto suffix = R"(}},"options":[{"optionId":"yes","name":"Allow","kind":"allow_once"}]})";
  constexpr std::string_view malformed[] = {
      R"("title":42)",
      R"("kind":[])",
      R"("status":true)",
      R"("locations":{})",
      R"("locations":[{"line":1}])",
      R"("locations":[{"path":"/notes.txt","line":0}])",
      R"("content":true)",
      R"("content":[{}])",
      R"("content":[{"type":"content"}])",
      R"("content":[{"type":"content","content":{"type":"text"}}])",
      R"("content":[{"type":"diff","changes":[{"path":"/b","operation":"move"}]}])",
      R"("content":[{"type":"diff","changes":[{"path":"/b","operation":"modify"}],"patch":{"format":"git_patch"}}])",
      R"("capabilities":false)",
      R"("capabilities":{"cancel":[]})",
      R"("name":1)",
      R"("_meta":[])",
  };
  for (const auto field : malformed) {
    SCOPED_TRACE(field);
    const auto sent_before = sent.size();
    request_permission("42",
                       std::string(prefix) + R"(,"rawOutput":{"replacement":true},)" + std::string(field) + suffix);
    ASSERT_EQ(sent.size(), sent_before + 1);
    const auto response = rpc::parse(sent.back());
    ASSERT_TRUE(response && response->error);
    EXPECT_EQ(response->id, rpc::Id{42});
    EXPECT_EQ(response->error->code, -32602);
    EXPECT_FALSE(client.permission());
    EXPECT_TRUE(client.inbound_requests().empty());
    EXPECT_FALSE(client.choose_permission(0));
    EXPECT_TRUE(client.take_events().empty());
  }

  request_permission("43", std::string(prefix) + suffix);
  ASSERT_TRUE(client.permission() && client.permission()->tool());
  const auto& tool = *client.permission()->tool();
  EXPECT_EQ(tool.title, "Cached title");
  EXPECT_EQ(tool.status, "pending");
  ASSERT_TRUE(tool.locations && tool.locations->size() == 1);
  EXPECT_EQ(tool.locations->front().path, "/workspace/notes.txt");
  EXPECT_FALSE(tool.raw_output);
}

TEST_F(AcpV2, RejectsAnOfferedCommandAndDismissesARequestWithoutRejectOptions) {
  ready_v2();
  request_permission(R"("command")", R"({"sessionId":"session","title":"Run the command?","description":null,)"
                                    R"("subject":{"type":"command","command":"printf fixture","cwd":"/workspace",)"
                                    R"("toolCallId":null,"terminalId":"terminal"},)"
                                    R"("options":[{"optionId":"deny","name":"Decline","kind":"reject_always"}]})");
  ASSERT_TRUE(client.permission());
  const auto* command = std::get_if<acp::PermissionCommand>(&client.permission()->subject);
  ASSERT_TRUE(command);
  EXPECT_EQ(command->command, "printf fixture");
  EXPECT_EQ(command->cwd, "/workspace");
  EXPECT_FALSE(command->tool_call_id);
  EXPECT_EQ(command->terminal_id, "terminal");
  EXPECT_FALSE(client.permission()->description);
  ASSERT_TRUE(client.choose_permission(0));
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":"command","result":{"outcome":{"outcome":"selected","optionId":"deny"}}})");
  request_permission("43", R"({"sessionId":"session","title":"Try another operation?","subject":null,)"
                           R"("options":[{"optionId":"yes","name":"Approve","kind":"_custom"}]})");
  ASSERT_TRUE(client.permission());
  EXPECT_EQ(client.permission()->options.front().kind, "_custom");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(client.permission()->subject));
  ASSERT_TRUE(client.choose_permission(std::nullopt));
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":43,"result":{"outcome":{"outcome":"cancelled"}}})");
}

TEST_F(AcpV2, CancelsOnlyTheWithdrawnInteractionAndIgnoresRepeatedNotifications) {
  ready_v2();
  state_update("requires_action");
  constexpr auto params = R"({"sessionId":"session","title":"Operation",)"
                          R"("options":[{"optionId":"allow","name":"Allow","kind":"allow_once"}]})";
  request_permission("1", params);
  request_permission("2", params);
  request_permission("3", params);
  client.receive(R"({"jsonrpc":"2.0","id":"form","method":"elicitation/create","params":{)"
                 R"("sessionId":"session","mode":"form","message":"A separate question",)"
                 R"("requestedSchema":{"type":"object"}}})");
  const auto foreground = client.permission_sequence();
  ASSERT_TRUE(foreground && client.form());
  const auto sent_before = sent.size();
  client.cancel();
  EXPECT_EQ(sent.size(), sent_before + 1);
  EXPECT_EQ(rpc::parse(sent.back())->method, "session/cancel");
  EXPECT_EQ(client.permission_sequence(), foreground);
  withdraw_request("2");
  EXPECT_EQ(client.permission_sequence(), foreground);
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":2,"result":{"outcome":{"outcome":"cancelled"}}})");
  const auto answered = sent.size();
  withdraw_request("2");
  withdraw_request("99");
  EXPECT_EQ(sent.size(), answered);
  withdraw_request("1");
  EXPECT_NE(client.permission_sequence(), foreground);
  state_update("idle");
  EXPECT_TRUE(client.form());
  ASSERT_TRUE(client.permission());
  ASSERT_TRUE(client.choose_permission(0));
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":3,"result":{"outcome":{"outcome":"selected","optionId":"allow"}}})");
  EXPECT_FALSE(client.permission());
}

TEST_F(AcpV2, FailsClosedForMalformedRequestsAndUnknownSubjects) {
  ready_v2();
  constexpr auto options = R"("options":[{"optionId":"yes","name":"Allow","kind":"allow_once"}])";
  constexpr std::string_view bad[] = {
      R"("sessionId":"other","title":"Wrong session")",
      R"("sessionId":"session","toolCall":{"toolCallId":"legacy"})",
      R"("sessionId":"session","title":"Invalid description","description":{})",
      R"("sessionId":"session","title":"Relative directory","subject":{"type":"command","command":"printf x","cwd":"."})",
      R"("sessionId":"session","title":"Missing tool","subject":{"type":"tool_call","toolCall":{}})",
      R"("sessionId":"session","title":"Missing subject type","subject":{})",
  };
  for (const auto fields : bad) {
    request_permission("42", "{" + std::string(fields) + ',' + options + '}');
    const auto response = rpc::parse(sent.back());
    ASSERT_TRUE(response && response->error) << fields;
    EXPECT_EQ(response->error->code, -32602);
    EXPECT_FALSE(client.permission());
  }
  request_permission("42", R"({"sessionId":"session","title":"Duplicate options","options":[)"
                           R"({"optionId":"same","name":"Allow","kind":"allow_once"},)"
                           R"({"optionId":"same","name":"Reject","kind":"reject_once"}]})");
  ASSERT_TRUE(rpc::parse(sent.back())->error);
  EXPECT_EQ(rpc::parse(sent.back())->error->code, -32602);
  EXPECT_FALSE(client.permission());

  request_permission("43", R"({"sessionId":"session","title":"Unknown subject","subject":{"type":"_other"},)" +
                               std::string(options) + '}');
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":43,"result":{"outcome":{"outcome":"cancelled"}}})");
  EXPECT_FALSE(client.permission());
}

TEST_F(AcpV2, ClearsPermissionsOnDisconnectWithoutSendingAChoice) {
  ready_v2();
  request_permission("42", R"({"sessionId":"session","title":"Approve?",)"
                           R"("options":[{"optionId":"yes","name":"Allow","kind":"allow_once"}]})");
  ASSERT_TRUE(client.permission());
  const auto sent_before = sent.size();
  EXPECT_FALSE(client.close_session());
  client.disconnected("Lost the transport");
  EXPECT_FALSE(client.permission());
  EXPECT_TRUE(client.inbound_requests().empty());
  EXPECT_FALSE(client.choose_permission(0));
  EXPECT_EQ(sent.size(), sent_before);
}

TEST_F(AcpV2, TracksBackgroundItemsAndCancelsOnlyTheSelectedActivity) {
  ready_v2();
  update(R"({"sessionUpdate":"terminal_update","terminalId":"job","command":"tests","capabilities":{"cancel":{}}})");
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"job","status":"paused","capabilities":{"cancel":{}}})");
  update(
      R"({"sessionUpdate":"subagent_update","sessionId":"child","title":"Investigate","capabilities":{"cancel":{}}})");
  update(R"({"sessionUpdate":"state_update","state":"running"})", "child");
  update(R"({"sessionUpdate":"state_update","state":"idle","background":[{"type":"terminal","terminalId":"job"},)"
         R"({"type":"tool_call","toolCallId":"job"},{"type":"subagent","sessionId":"child"},{"type":"_future"}]})");
  const ActivityId terminal{ActivityKind::Terminal, "job"};
  const ActivityId tool{ActivityKind::Tool, "job"};
  const ActivityId child{ActivityKind::Subagent, "child"};
  ASSERT_TRUE(client.background());
  EXPECT_EQ(*client.background(), (std::vector{terminal, tool, child, ActivityId{ActivityKind::Unknown, "_future"}}));
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_FALSE(client.cancel_activity({ActivityKind::Tool, "missing"}));
  const auto initial = snapshot();
  EXPECT_TRUE(initial.can_cancel_activity(terminal));
  EXPECT_TRUE(initial.can_cancel_activity(tool));
  EXPECT_TRUE(initial.can_cancel_activity(child));
  EXPECT_FALSE(snapshot(true).can_cancel_activity(terminal));

  accepting_sends = false;
  EXPECT_FALSE(client.cancel_activity(terminal));
  EXPECT_FALSE(client.cancel_activity(child));
  EXPECT_TRUE(snapshot().can_cancel_activity(terminal));
  EXPECT_TRUE(snapshot().can_cancel_activity(child));
  EXPECT_FALSE(connection.reply_failure());
  EXPECT_EQ(client.state(), State::Ready);
  client.take_events();
  accepting_sends = true;

  ASSERT_TRUE(client.cancel_activity(terminal));
  ASSERT_FALSE(client.cancel_activity(terminal));
  EXPECT_FALSE(snapshot().can_cancel_activity(terminal));
  EXPECT_TRUE(snapshot().can_cancel_activity(tool));
  auto request = rpc::parse(sent.back());
  ASSERT_TRUE(request && request->id);
  EXPECT_EQ(request->method, "terminal/cancel");
  EXPECT_EQ(request->params.str, R"({"sessionId":"session","terminalId":"job"})");
  const auto terminal_request = *request->id;
  ASSERT_TRUE(client.cancel_activity(tool));
  request = rpc::parse(sent.back());
  ASSERT_TRUE(request && request->id);
  EXPECT_EQ(request->method, "tool_call/cancel");
  EXPECT_EQ(request->params.str, R"({"sessionId":"session","toolCallId":"job"})");
  const auto tool_request = *request->id;
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"job","status":"in_progress","capabilities":{"cancel":{}}})");
  EXPECT_FALSE(snapshot().can_cancel_activity(tool));
  ASSERT_TRUE(client.cancel_activity(child));
  request = rpc::parse(sent.back());
  ASSERT_TRUE(request);
  EXPECT_FALSE(request->id);
  EXPECT_EQ(request->method, "session/cancel");
  EXPECT_EQ(request->params.str, R"({"sessionId":"child"})");
  EXPECT_TRUE(snapshot().can_cancel_activity(child));
  EXPECT_TRUE(initial.can_cancel_activity(terminal));

  ASSERT_TRUE(client.submit("continue"));
  const auto prompt = rpc::parse(sent.back());
  ASSERT_TRUE(prompt && prompt->id);
  reply_to(terminal_request, "{}");
  error_reply_to(tool_request, {-32602, "Tool has stopped"});
  EXPECT_TRUE(snapshot().can_cancel_activity(terminal));
  EXPECT_TRUE(snapshot().can_cancel_activity(tool));
  EXPECT_EQ(client.pending_prompt_count(), 1);
  state_update("running");
  EXPECT_FALSE(client.background());
  reply_to(*prompt->id, R"({"messageId":"user"})");
  update(R"({"sessionUpdate":"terminal_update","terminalId":"job","exitStatus":{"exitCode":0}})");
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"job","capabilities":null})");
  update(R"({"sessionUpdate":"state_update","state":"idle","background":[]})");
  EXPECT_FALSE(client.can_cancel_activity(terminal));
  EXPECT_FALSE(client.can_cancel_activity(tool));
  EXPECT_FALSE(snapshot().can_cancel_activity(terminal));
  EXPECT_FALSE(snapshot().can_cancel_activity(tool));
  ASSERT_TRUE(client.background());
  EXPECT_TRUE(client.background()->empty());
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV2, RebuildsCancellationCandidatesFromReplayAndLiveUpdates) {
  ready_v2();
  const ActivityId old{ActivityKind::Tool, "old"};
  const ActivityId tool{ActivityKind::Tool, "tool"};
  const ActivityId live{ActivityKind::Tool, "live"};
  const ActivityId terminal{ActivityKind::Terminal, "terminal"};
  const ActivityId child{ActivityKind::Subagent, "child"};
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"old","capabilities":{"cancel":{}}})");
  ASSERT_TRUE(snapshot().can_cancel_activity(old));
  update(R"({"sessionUpdate":"terminal_update","terminalId":"terminal","capabilities":{"cancel":{}}})");
  ASSERT_TRUE(client.cancel_activity(terminal));
  EXPECT_TRUE(client.has_pending_work());
  ASSERT_TRUE(client.load_session({"past", "/old", {}, {}}));
  EXPECT_FALSE(snapshot().can_cancel_activity(old));
  error_reply(-32002, "Missing session");
  EXPECT_TRUE(snapshot().can_cancel_activity(old));
  EXPECT_FALSE(snapshot().can_cancel_activity(terminal));
  EXPECT_TRUE(client.has_pending_work());

  ASSERT_TRUE(client.load_session({"past", "/old", {}, {}}));
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"tool","status":"completed","capabilities":{"cancel":{}}})",
         "past");
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"live","status":"in_progress","capabilities":{"cancel":{}}})",
         "past");
  update(R"({"sessionUpdate":"terminal_update","terminalId":"terminal","exitStatus":{"exitCode":0},
             "capabilities":{"cancel":{}}})", "past");
  update(R"({"sessionUpdate":"subagent_update","sessionId":"child","capabilities":{"cancel":{}}})", "past");
  update(R"({"sessionUpdate":"replay_complete"})", "past");
  update(R"({"sessionUpdate":"state_update","state":"idle"})", "past");
  reply("{}");
  EXPECT_FALSE(client.has_pending_work());
  EXPECT_FALSE(snapshot().can_cancel_activity(old));
  EXPECT_FALSE(snapshot().can_cancel_activity(tool));
  EXPECT_TRUE(snapshot().can_cancel_activity(live));
  EXPECT_FALSE(snapshot().can_cancel_activity(terminal));
  EXPECT_FALSE(snapshot().can_cancel_activity(child));

  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"tool","status":null})", "past");
  update(R"({"sessionUpdate":"terminal_update","terminalId":"terminal","exitStatus":null})", "past");
  update(R"({"sessionUpdate":"subagent_update","sessionId":"child","capabilities":{"cancel":{}}})", "past");
  EXPECT_TRUE(snapshot().can_cancel_activity(tool));
  EXPECT_TRUE(snapshot().can_cancel_activity(terminal));
  EXPECT_TRUE(snapshot().can_cancel_activity(child));
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"tool","status":"failed"})", "past");
  update(R"({"sessionUpdate":"subagent_update","sessionId":"child","capabilities":null})", "past");
  EXPECT_FALSE(snapshot().can_cancel_activity(tool));
  EXPECT_TRUE(snapshot().can_cancel_activity(terminal));
  EXPECT_FALSE(snapshot().can_cancel_activity(child));

  client.disconnected("Agent exited");
  EXPECT_FALSE(snapshot().can_cancel_activity(terminal));
}

TEST_F(AcpV2, DecodesTerminalSnapshotsAndFiltersEscapeSequencesAcrossChunks) {
  ready_v2();
  update(R"({"sessionUpdate":"terminal_update","terminalId":"term","output":{"data":"aW5pdBtdNTI7Yzs="}})");
  update(
      R"({"sessionUpdate":"terminal_output_chunk","terminalId":"term","data":"UFJJVkFURQcbWzMxbeaXpeacrBtbMG0NCg=="})");
  update(R"({"sessionUpdate":"terminal_output_chunk","terminalId":"term","data":"@@@@"})");
  update(R"({"sessionUpdate":"terminal_update","terminalId":"term","output":{"data":"cmVwbGFjZW1lbnQK"}})");
  update(R"({"sessionUpdate":"terminal_update","terminalId":"term","exitStatus":{"signal":"SIGTERM"}})");
  update(R"({"sessionUpdate":"terminal_output_chunk","terminalId":"term","data":"YWZ0ZXIK"})");
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 5);
  EXPECT_EQ(std::get<acp::ToolCall>(events[0]).terminal_output, "init");
  EXPECT_EQ(std::get<acp::TerminalOutputChunk>(events[1]).text, "日本\n");
  EXPECT_EQ(std::get<acp::ToolCall>(events[2]).terminal_output, "replacement\n");
  const auto& exit = std::get<acp::ToolCall>(events[3]);
  EXPECT_EQ(exit.status, "exited SIGTERM");
  EXPECT_FALSE(exit.terminal_output);
  EXPECT_EQ(std::get<acp::TerminalOutputChunk>(events[4]).text, "after\n");
}

TEST_F(AcpV2, ResetsTerminalEscapeStateForOutputClearsButNotMissingOrInvalidSnapshots) {
  ready_v2();
  update(R"({"sessionUpdate":"terminal_update","terminalId":"term","output":{"data":"aW5pdBtdNTI7Yzs="}})");
  update(R"({"sessionUpdate":"terminal_update","terminalId":"term","command":"updated"})");
  update(R"({"sessionUpdate":"terminal_update","terminalId":"term","output":{"data":"@@@@"}})");
  update(R"({"sessionUpdate":"terminal_output_chunk","terminalId":"term","data":"UFJJVkFURQ=="})");
  update(R"({"sessionUpdate":"terminal_update","terminalId":"term","output":{"data":""}})");
  update(R"({"sessionUpdate":"terminal_output_chunk","terminalId":"term","data":"aW5pdBtdNTI7Yzs="})");
  update(R"({"sessionUpdate":"terminal_update","terminalId":"term","output":null})");
  update(R"({"sessionUpdate":"terminal_output_chunk","terminalId":"term","data":"YWZ0ZXIK"})");

  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 8);
  EXPECT_FALSE(std::get<acp::ToolCall>(events[1]).terminal_output);
  EXPECT_FALSE(std::get<acp::ToolCall>(events[2]).terminal_output);
  EXPECT_TRUE(std::get<acp::TerminalOutputChunk>(events[3]).text.empty());
  EXPECT_EQ(std::get<acp::ToolCall>(events[4]).terminal_output, "");
  EXPECT_EQ(std::get<acp::TerminalOutputChunk>(events[5]).text, "init");
  EXPECT_EQ(std::get<acp::ToolCall>(events[6]).terminal_output, "");
  EXPECT_EQ(std::get<acp::TerminalOutputChunk>(events[7]).text, "after\n");
}

TEST_F(AcpV2, PreservesTerminalReferencesAcrossToolCompletionAndContentUpdates) {
  ready_v2();
  update(R"({"sessionUpdate":"terminal_update","terminalId":"display","command":"printf hello"})");
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"command","kind":"execute","status":"in_progress",
             "content":[{"type":"terminal","terminalId":"display"}]})");
  update(R"({"sessionUpdate":"terminal_output_chunk","terminalId":"display","data":"aGVsbG8="})");
  update(R"({"sessionUpdate":"terminal_update","terminalId":"display","exitStatus":{"exitCode":2}})");
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"command","status":"failed"})");

  acp::TranscriptContent transcript;
  drain_transcript_events(transcript);
  const auto* terminal = transcript.tool({ActivityKind::Terminal, "display"});
  const auto* call = transcript.tool({ActivityKind::Tool, "command"});
  ASSERT_TRUE(terminal && call && call->content);
  ASSERT_EQ(call->content->size(), 1);
  EXPECT_EQ(call->content->front().terminal_id, "display");
  EXPECT_EQ(terminal->status, "exited (2)");
  EXPECT_EQ(terminal->terminal_output, "hello");
  EXPECT_EQ(call->status, "failed");
  EXPECT_EQ(transcript.terminal_owner("display"), transcript.tool_index({ActivityKind::Tool, "command"}));

  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"command","content":null})");
  drain_transcript_events(transcript);
  EXPECT_FALSE(transcript.terminal_owner("display"));
  update(R"({"sessionUpdate":"tool_call_content_chunk","toolCallId":"command",
             "content":{"type":"terminal","terminalId":"display"}})");
  drain_transcript_events(transcript);
  EXPECT_EQ(transcript.terminal_owner("display"), transcript.tool_index({ActivityKind::Tool, "command"}));
}

class AcpV2SessionOptions : public AcpV2 {
protected:
  AcpV2SessionOptions() : AcpV2({}, {.agent_settings = {{"model", std::string("deep")}}}) {}

  std::string options_params(std::string_view session_capabilities) {
    initialize(R"({"protocolVersion":2,"info":{"name":"fixture","version":"2"},"capabilities":{"session":)" +
               std::string(session_capabilities) + "}}");
    EXPECT_EQ(client.state(), State::LoadingOptions);
    const auto request = rpc::parse(sent.back());
    if (!request || request->method != "session/options") return {};
    return request->params.str;
  }
};

// Optional arrays are omitted or sent as arrays, never as null.
TEST_F(AcpV2SessionOptions, OmitsWorkspaceRootsWithoutTheCapability) {
  EXPECT_EQ(options_params(R"({"options":{}})"), R"({"cwd":"/workspace"})");
}

TEST_F(AcpV2SessionOptions, SendsWorkspaceRootsAsAnArray) {
  EXPECT_EQ(options_params(R"({"options":{},"additionalDirectories":{}})"),
            R"({"cwd":"/workspace","additionalDirectories":[]})");
}

TEST_F(AcpV2, ListsSessionsAndPassesOpaqueCursors) {
  ready_v2();
  ASSERT_TRUE(client.list_sessions(false));
  auto request = rpc::parse(sent.back());
  ASSERT_TRUE(request);
  EXPECT_EQ(request->method, "session/list");
  EXPECT_EQ(request->params.str, R"({"cwd":"/workspace"})");
  reply(R"({"sessions":[{"sessionId":"past","cwd":"/workspace","title":"Past"},false,
                       {"sessionId":"bad","cwd":"relative"}],"nextCursor":""})");
  const auto page = take_session_page();
  ASSERT_TRUE(page);
  ASSERT_EQ(page->sessions.size(), 1);
  EXPECT_EQ(page->sessions.front().title, "Past");
  ASSERT_EQ(page->next_cursor, "");
  EXPECT_EQ(client.state(), State::Ready);

  ASSERT_TRUE(client.list_sessions(true, page->next_cursor));
  request = rpc::parse(sent.back());
  ASSERT_TRUE(request);
  EXPECT_EQ(request->params.str, R"({"cursor":""})");
  state_update("running");
  EXPECT_EQ(client.state(), State::Running);
  reply(R"({"sessions":[],"nextCursor":null})");
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_FALSE(take_session_page()->next_cursor);
  state_update("idle");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV2, AdoptsReplayedHistoryAndPostReplayForegroundStateTogether) {
  ready_v2();
  ASSERT_TRUE(client.load_session({"past", "/old", "Earlier", {}}));
  ASSERT_EQ(client.state(), State::LoadingSession);
  update(R"({"sessionUpdate":"state_update","state":"unknown"})", "past");
  update(R"({"sessionUpdate":"user_message","messageId":"user","content":[{"type":"text","text":"Archived prompt"}]})",
         "past");
  update(
      R"({"sessionUpdate":"agent_message_chunk","messageId":"agent","content":{"type":"text","text":"Archived reply"}})",
      "past");
  update(R"({"sessionUpdate":"replay_complete"})", "past");
  update(R"({"sessionUpdate":"state_update","state":"running"})", "past");
  EXPECT_EQ(client.session_id(), "session");
  EXPECT_TRUE(client.take_events().empty());
  EXPECT_FALSE(client.can_submit());
  reply("{}");

  EXPECT_EQ(client.session_id(), "past");
  EXPECT_EQ(client.cwd(), "/old");
  EXPECT_EQ(client.session_metadata().title, "Earlier");
  EXPECT_EQ(client.state(), State::Running);
  ASSERT_TRUE(client.submit("Follow up on reopened work"));
  const auto prompt = rpc::parse(sent.back());
  ASSERT_TRUE(prompt);
  EXPECT_EQ(prompt->method, "session/prompt");
  EXPECT_TRUE(prompt->params.str.contains(R"("sessionId":"past")"));
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 2);
  EXPECT_EQ(std::get<Message>(events[0]).text, "Archived prompt");
  EXPECT_EQ(std::get<Message>(events[1]).text, "Archived reply");
}

TEST_F(AcpV2, KeepsTheCurrentSessionWhenResumeFailsOrIsIncomplete) {
  ready_v2();
  for (const bool fail : {true, false}) {
    ASSERT_TRUE(client.load_session({"past", "/old", {}, {}}));
    update(
        R"({"sessionUpdate":"agent_message_chunk","messageId":"agent","content":{"type":"text","text":"Partial reply"}})",
        "past");
    update(
        R"({"sessionUpdate":"agent_message_chunk","messageId":"live","content":{"type":"text","text":"Current reply"}})");
    if (fail) {
      error_reply(-32002, "Missing session");
    } else {
      update(R"({"sessionUpdate":"replay_complete"})", "past");
      update(R"({"sessionUpdate":"state_update","state":"idle"})", "unrelated");
      reply("{}");
    }
    EXPECT_EQ(client.session_id(), "session");
    EXPECT_EQ(client.cwd(), "/workspace");
    EXPECT_EQ(client.state(), State::Ready);
    const auto events = client.take_events();
    ASSERT_EQ(events.size(), 2);
    EXPECT_EQ(std::get<Message>(events[0]).text, "Current reply");
    EXPECT_EQ(std::get<Message>(events[1]).role, Message::Role::System);
  }
}

TEST_F(AcpV2, ClosesStartsAndDeletesSessionsWithNegotiatedCapabilities) {
  initialize(
      R"({"protocolVersion":2,"info":{"name":"fixture","version":"2"},"capabilities":{"session":{"delete":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.can_delete_sessions());
  ASSERT_TRUE(client.close_session());
  EXPECT_EQ(rpc::parse(sent.back())->method, "session/close");
  reply("{}");
  EXPECT_EQ(client.state(), State::Closed);
  EXPECT_TRUE(client.session_id().empty());
  ASSERT_TRUE(client.list_sessions(false));
  error_reply(-32603, "List failed");
  EXPECT_EQ(client.state(), State::Closed);

  ASSERT_TRUE(client.new_session());
  EXPECT_EQ(rpc::parse(sent.back())->method, "session/new");
  reply(R"({"sessionId":"next"})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "next");
  ASSERT_TRUE(client.delete_session("past"));
  EXPECT_EQ(rpc::parse(sent.back())->method, "session/delete");
  reply("{}");
  EXPECT_EQ(client.take_deleted_session(), "past");
  EXPECT_EQ(client.session_id(), "next");
}

TEST_F(AcpV2, SetsTitlesWithTheSessionCapabilityWhilePromptsRun) {
  initialize(
      R"({"protocolVersion":2,"info":{"name":"fixture","version":"2"},"capabilities":{"session":{"title":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.can_set_title());
  EXPECT_TRUE(snapshot().can_set_title());
  EXPECT_FALSE(snapshot(true).can_set_title());
  ASSERT_TRUE(client.submit("Input"));
  const auto prompt = rpc::parse(sent.back());
  ASSERT_TRUE(prompt && prompt->id);
  state_update("running");
  ASSERT_EQ(client.state(), State::Running);

  ASSERT_TRUE(client.set_title({"session", "/workspace"}, "Requested"));
  const auto request = rpc::parse(sent.back());
  ASSERT_TRUE(request && request->id);
  EXPECT_EQ(request->method, "session/set_title");
  EXPECT_EQ(request->params.str, R"({"sessionId":"session","title":"Requested"})");
  ASSERT_TRUE(client.set_title({"session", "/workspace"}, "Second"));
  error_reply(-32603, "Storage failed");
  reply_to(*request->id, R"({"title":"Normalized"})");
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_EQ(client.session_metadata().title, "Normalized");
  const auto changes = client.take_title_changes();
  ASSERT_EQ(changes.size(), 2u);
  EXPECT_EQ(changes[0].title.error(), "Agent error -32603: Storage failed");
  EXPECT_EQ(changes[1].title.value(), "Normalized");

  update(R"({"sessionUpdate":"session_info_update","title":"From agent"})");
  EXPECT_EQ(client.session_metadata().title, "From agent");
}

TEST_F(AcpV2, IgnoresTheV1TitleCapabilityLocation) {
  initialize(R"({"protocolVersion":2,"info":{"name":"fixture","version":"2"},)"
             R"("capabilities":{"session":{"title":null},"sessionCapabilities":{"title":{}}}})");
  reply(R"({"sessionId":"session"})");
  EXPECT_FALSE(client.can_set_title());
  EXPECT_FALSE(client.set_title({"session", "/workspace"}, "Title"));
}

TEST_F(AcpV2, ReadsTheQuotaCapabilityBesideTheSessionCapability) {
  initialize(R"({"protocolVersion":2,"info":{"name":"fixture","version":"2"},)"
             R"("capabilities":{"session":{},"quota":{}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.quota());
  EXPECT_EQ(connection.request_quota(), true);
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":3,"method":"quota/status","params":{}})");
}

TEST_F(AcpV2, ReadsInitialSettingsAndSendsTypedConfigValues) {
  initialize(V2_INITIALIZE);
  reply(R"({"sessionId":"session","configOptions":[
    {"type":"select","configId":"reasoning_effort","name":"Effort","category":"thought_level","currentValue":"low",
     "options":[{"value":"low","name":"Low"},{"value":"high","name":"High"}]},
    {"type":"boolean","configId":"verbose","name":"Verbose","currentValue":true}
  ],"availableCommands":[
    {"type":"command","name":"compact","description":"Compact the history"},
    {"type":"future","name":"ignored","description":"Unknown command variant"}
  ]})");
  ASSERT_EQ(client.config_options().size(), 2);
  EXPECT_EQ(client.config_options()[0].category, "thought_level");
  ASSERT_EQ(client.commands().size(), 1);
  EXPECT_EQ(client.commands()[0].name, "compact");
  ASSERT_TRUE(client.set_config("reasoning_effort", std::string("high")));
  auto request = rpc::parse(sent.back());
  ASSERT_TRUE(request);
  EXPECT_EQ(request->method, "session/set_config_option");
  EXPECT_EQ(request->params.str, R"({"sessionId":"session","configId":"reasoning_effort","value":"high","type":"id"})");
  reply(R"({"configOptions":[{"type":"boolean","configId":"verbose","name":"Verbose","currentValue":true}]})");
  ASSERT_EQ(client.config_options().size(), 1);
  ASSERT_TRUE(client.set_config("verbose", false));
  request = rpc::parse(sent.back());
  ASSERT_TRUE(request);
  EXPECT_EQ(request->params.str, R"({"sessionId":"session","configId":"verbose","value":false,"type":"boolean"})");
  EXPECT_EQ(client.state(), State::SettingConfig);
  state_update("running");
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_FALSE(client.can_set_config());
  reply(R"({"configOptions":[{"type":"boolean","configId":"verbose","name":"Verbose","currentValue":false}]})");
  EXPECT_EQ(client.state(), State::Running);
  ASSERT_EQ(client.config_options().size(), 1);
  EXPECT_EQ(client.config_options()[0].current, acp::ConfigValue{false});
}

TEST_F(AcpV2, ChangesSettingsDuringATurnWithoutBlockingFollowUps) {
  initialize(V2_INITIALIZE);
  reply(R"({"sessionId":"session","configOptions":[
    {"type":"boolean","configId":"verbose","name":"Verbose","currentValue":false}]})");
  ASSERT_TRUE(client.submit("First"));
  reply(R"({"messageId":"first"})");
  state_update("running");

  ASSERT_TRUE(client.set_config("verbose", true));
  auto change = rpc::parse(sent.back());
  ASSERT_TRUE(change && change->id);
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_EQ(client.config_options()[0].current, acp::ConfigValue{false});
  // The current value must be one of the choices in v2.
  reply(R"({"configOptions":[{"type":"select","configId":"mode","name":"Mode","currentValue":"ask",
    "options":[{"value":"auto","name":"Auto"}]}]})");
  EXPECT_EQ(client.state(), State::Running);
  ASSERT_EQ(client.config_options().size(), 1u);
  EXPECT_EQ(client.config_options()[0].id, "verbose");

  ASSERT_TRUE(client.set_config("verbose", true));
  change = rpc::parse(sent.back());
  ASSERT_TRUE(change && change->id);
  ASSERT_TRUE(client.submit("Follow-up"));
  reply(R"({"messageId":"second"})");

  // The turn ends first. The outstanding change then holds the idle state.
  state_update("idle");
  EXPECT_EQ(client.completed_turns(), 1);
  EXPECT_EQ(client.state(), State::SettingConfig);
  EXPECT_FALSE(client.can_submit());
  error_reply_to(*change->id, {-32602, "Rejected"});
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.completed_turns(), 1);
  EXPECT_EQ(client.config_options()[0].current, acp::ConfigValue{false});
  EXPECT_TRUE(client.can_submit());
}

TEST_F(AcpV2, SendsASpeedCategoryToggleAsABooleanSetting) {
  initialize(V2_INITIALIZE);
  reply(R"({"sessionId":"session","configOptions":[
    {"type":"boolean","configId":"fast_mode","name":"Fast mode","category":"speed","currentValue":false}
  ]})");
  ASSERT_EQ(client.config_options().size(), 1);
  EXPECT_EQ(client.config_options()[0].category, "speed");
  EXPECT_EQ(client.config_options()[0].choices.size(), 2);
  ASSERT_TRUE(client.set_config("fast_mode", true));
  const auto request = rpc::parse(sent.back());
  ASSERT_TRUE(request);
  EXPECT_EQ(request->params.str, R"({"sessionId":"session","configId":"fast_mode","value":true,"type":"boolean"})");
}

// Schema beta.5 adds these agent capabilities, notifications, and error code. Mitten implements none of them.
TEST_F(AcpV2, LeavesConnectionStatusNotificationsToTheManagerAndReportsQuotaErrorsAsAgentErrors) {
  initialize(R"({"protocolVersion":2,"info":{"name":"fixture","version":"2"},)"
             R"("capabilities":{"session":{},"auth":{"status":{}},"quota":{}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_EQ(client.state(), State::Ready);
  const auto sent_before = sent.size();
  client.receive(R"({"jsonrpc":"2.0","method":"auth/status_update","params":{"state":"authenticated"}})");
  client.receive(R"({"jsonrpc":"2.0","method":"quota/status_update","params":{"pools":[]}})");
  EXPECT_EQ(sent.size(), sent_before);
  EXPECT_TRUE(client.take_events().empty());
  EXPECT_EQ(client.state(), State::Ready);

  EXPECT_TRUE(client.submit("Over quota"));
  error_reply(-32003, "Quota exceeded", rpc::Raw{R"({"resetsAt":"2026-12-09T00:00:00Z"})"});
  EXPECT_EQ(client.state(), State::Ready);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_EQ(std::get<Message>(events.front()).text, "Agent error -32003: Quota exceeded\nRejected prompt:\nOver quota");
}

class AcpV2PresetSettings : public AcpV2 {
protected:
  AcpV2PresetSettings()
      : AcpV2({}, {.mcp_servers = {},
                   .agent_settings = {
                       {"model", std::string("deep")}, {"effort", std::string("high")}, {"fast-mode", true}}}) {}
};

TEST_F(AcpV2PresetSettings, WaitsForIdleAndContinuesAfterAnAgentRejectsASetting) {
  initialize(V2_INITIALIZE);
  update(R"({"sessionUpdate":"config_option_update","configOptions":[
    {"type":"select","configId":"model","name":"Model","currentValue":"fast",
     "options":[{"value":"fast","name":"Fast"},{"value":"deep","name":"Deep"}]}
  ]})");
  reply(R"({"sessionId":"session"})");
  ASSERT_EQ(client.state(), State::SettingConfig);
  EXPECT_TRUE(sent.back().contains(R"("configId":"model","value":"deep","type":"id")"));
  state_update("running");
  const auto requests = sent.size();
  reply(R"({"configOptions":[
    {"type":"select","configId":"effort","name":"Effort","currentValue":"low",
     "options":[{"value":"low","name":"Low"},{"value":"high","name":"High"}]},
    {"type":"boolean","configId":"fast-mode","name":"Fast mode","currentValue":false}
  ]})");
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_EQ(sent.size(), requests);
  EXPECT_FALSE(client.can_submit());
  state_update("idle");
  ASSERT_EQ(client.state(), State::SettingConfig);
  EXPECT_TRUE(sent.back().contains(R"("configId":"effort","value":"high","type":"id")"));
  error_reply(-32602, "Effort rejected");
  ASSERT_EQ(client.state(), State::SettingConfig);
  EXPECT_TRUE(sent.back().contains(R"("configId":"fast-mode","value":true,"type":"boolean")"));
  reply(R"({"configOptions":[{"type":"boolean","configId":"fast-mode","name":"Fast mode","currentValue":true}]})");
  EXPECT_TRUE(client.can_submit());
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_TRUE(std::get<Message>(events.front()).text.contains("Effort rejected"));
}

TEST_F(AcpV2PresetSettings, PreservesPermissionUntilFailedInitialSettingsCanBeCleanedUp) {
  initialize(V2_INITIALIZE);
  reply(R"({"sessionId":"session","configOptions":[
    {"type":"select","configId":"model","name":"Model","currentValue":"fast",
     "options":[{"value":"fast","name":"Fast"},{"value":"deep","name":"Deep"}]}
  ]})");
  ASSERT_EQ(client.state(), State::SettingConfig);
  request_permission(R"("permission")", R"({"sessionId":"session","title":"Review",
    "options":[{"optionId":"allow","name":"Allow","kind":"allow_once"}]})");
  ASSERT_TRUE(client.permission());

  accepting_sends = false;
  reply(R"({"configOptions":[{"type":"boolean","configId":"fast-mode","name":"Fast mode","currentValue":false}]})");

  EXPECT_TRUE(client.permission());
  ASSERT_TRUE(connection.reply_failure());
  client.disconnected(std::string(*connection.reply_failure()));
  EXPECT_FALSE(client.permission());
  EXPECT_FALSE(client.can_submit());
}

TEST_F(AcpV2, TracksSharedSessionUpdatesAndResumedSettings) {
  ready_v2();
  update(R"({"sessionUpdate":"session_info_update","title":"Current title","updatedAt":"2026-11-22T00:00:00Z"})");
  update(R"({"sessionUpdate":"usage_update","used":55,"size":200,"cost":{"amount":1.25,"currency":"USD"}})");
  update(R"({"sessionUpdate":"available_commands_update","availableCommands":[
    {"type":"command","name":"review","description":"Review","input":{"hint":"Path"}}
  ]})");
  update(R"({"sessionUpdate":"config_option_update","configOptions":[
    {"type":"boolean","configId":"verbose","name":"Verbose","currentValue":true}
  ]})");
  EXPECT_EQ(client.session_metadata().title, "Current title");
  ASSERT_TRUE(client.context_usage());
  EXPECT_EQ(client.context_usage()->used, 55u);
  ASSERT_TRUE(client.session_cost());
  EXPECT_EQ(client.session_cost()->amount, 1.25);
  ASSERT_EQ(client.commands().size(), 1);
  ASSERT_TRUE(client.commands()[0].input);
  EXPECT_EQ(client.commands()[0].input->hint, "Path");
  ASSERT_EQ(client.config_options().size(), 1);

  ASSERT_TRUE(client.load_session({"past", "/old", {}, {}}));
  update(R"({"sessionUpdate":"replay_complete"})", "past");
  update(R"({"sessionUpdate":"state_update","state":"idle"})", "past");
  update(R"({"sessionUpdate":"usage_update","used":10,"size":300})", "past");
  reply(R"({"configOptions":[{"type":"boolean","configId":"verbose","name":"Verbose","currentValue":false}]})");
  EXPECT_TRUE(client.commands().empty());
  EXPECT_FALSE(client.session_metadata().title);
  EXPECT_FALSE(client.session_cost());
  ASSERT_TRUE(client.context_usage());
  EXPECT_EQ(client.context_usage()->size, 300u);
  ASSERT_EQ(client.config_options().size(), 1);
  EXPECT_EQ(client.config_options()[0].current, acp::ConfigValue{false});
}

TEST_F(AcpV2, AppliesUsageUpdatesAsIndependentPatches) {
  ready_v2();
  const auto usage = [&] { return client.context_usage(); };

  update(R"({"sessionUpdate":"usage_update","cost":{"amount":0.5,"currency":"USD"}})");
  EXPECT_FALSE(usage());
  ASSERT_TRUE(client.session_cost());
  EXPECT_EQ(client.session_cost()->amount, 0.5);

  update(R"({"sessionUpdate":"usage_update","used":40})");
  ASSERT_TRUE(usage());
  EXPECT_EQ(usage()->used, 40u);
  EXPECT_FALSE(usage()->size);
  EXPECT_FALSE(usage()->percent());
  ASSERT_TRUE(client.session_cost());

  update(R"({"sessionUpdate":"usage_update","size":0})");
  EXPECT_EQ(usage()->size, 0u);
  EXPECT_FALSE(usage()->percent());
  update(R"({"sessionUpdate":"usage_update","size":200})");
  EXPECT_EQ(usage()->used, 40u);
  ASSERT_TRUE(usage()->percent());
  EXPECT_DOUBLE_EQ(*usage()->percent(), 20.0);

  // A malformed count rejects the whole update, including a valid cost.
  update(R"({"sessionUpdate":"usage_update","used":-1,"size":100,"cost":{"amount":2,"currency":"USD"}})");
  update(R"({"sessionUpdate":"usage_update","used":"50","size":100})");
  update(R"({"sessionUpdate":"usage_update","used":1.5})");
  update(R"({"sessionUpdate":"usage_update","used":10,"size":-5,"cost":{"amount":3,"currency":"USD"}})");
  EXPECT_EQ(usage()->used, 40u);
  EXPECT_EQ(usage()->size, 200u);
  EXPECT_EQ(client.session_cost()->amount, 0.5);

  // A malformed cost keeps the stored cost and does not block the counts.
  update(R"({"sessionUpdate":"usage_update","used":60,"cost":{"amount":"invalid","currency":"USD"}})");
  update(R"({"sessionUpdate":"usage_update","cost":{"currency":"USD"}})");
  EXPECT_EQ(usage()->used, 60u);
  ASSERT_TRUE(client.session_cost());
  EXPECT_EQ(client.session_cost()->amount, 0.5);

  update(R"({"sessionUpdate":"usage_update","cost":{"amount":0.75,"currency":"EUR"}})");
  ASSERT_TRUE(client.session_cost());
  EXPECT_EQ(client.session_cost()->amount, 0.75);
  EXPECT_EQ(client.session_cost()->currency, "EUR");
  update(R"({"sessionUpdate":"usage_update","cost":null})");
  EXPECT_FALSE(client.session_cost());
  EXPECT_EQ(usage()->used, 60u);
  EXPECT_EQ(usage()->size, 200u);

  update(R"({"sessionUpdate":"usage_update","size":null})");
  ASSERT_TRUE(usage());
  EXPECT_EQ(usage()->used, 60u);
  EXPECT_FALSE(usage()->size);
  EXPECT_FALSE(usage()->percent());
  update(R"({"sessionUpdate":"usage_update","size":200,"cost":{"amount":1,"currency":"USD"}})");
  EXPECT_DOUBLE_EQ(*usage()->percent(), 30.0);

  update(R"({"sessionUpdate":"usage_update","used":null})");
  ASSERT_TRUE(usage());
  EXPECT_FALSE(usage()->used);
  EXPECT_EQ(usage()->size, 200u);
  EXPECT_FALSE(usage()->percent());
  update(R"({"sessionUpdate":"usage_update","used":70})");
  ASSERT_TRUE(usage()->percent());
  EXPECT_DOUBLE_EQ(*usage()->percent(), 35.0);

  update(R"({"sessionUpdate":"usage_update","used":null,"size":null,"cost":null})");
  EXPECT_FALSE(usage());
  EXPECT_FALSE(client.session_cost());

  update(R"({"sessionUpdate":"usage_update","size":500})");
  update(R"({"sessionUpdate":"usage_update","used":1,"size":2,"cost":{"amount":9,"currency":"USD"}})", "other");
  ASSERT_TRUE(usage());
  EXPECT_FALSE(usage()->used);
  EXPECT_EQ(usage()->size, 500u);
  EXPECT_FALSE(client.session_cost());

  update(R"({"sessionUpdate":"usage_update","cost":{"amount":2,"currency":"USD"}})");
  ASSERT_TRUE(client.session_cost());
  ASSERT_TRUE(client.load_session({"past", "/old", {}, {}}));
  update(R"({"sessionUpdate":"usage_update","used":30})", "past");
  update(R"({"sessionUpdate":"replay_complete"})", "past");
  update(R"({"sessionUpdate":"state_update","state":"idle"})", "past");
  reply("{}");
  ASSERT_TRUE(usage());
  EXPECT_EQ(usage()->used, 30u);
  EXPECT_FALSE(usage()->size);
  EXPECT_FALSE(client.session_cost());
}

class AcpV2Resume : public AcpV2 {
protected:
  AcpV2Resume() : AcpV2("existing") {}
};

TEST_F(AcpV2Resume, ReestablishesPermissionsAfterReplayWithTheToolContextAtRequestTime) {
  initialize(V2_INITIALIZE);
  const auto resume = rpc::parse(sent.back());
  ASSERT_TRUE(resume && resume->id);
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"t","title":"Replayed title","kind":"read"})",
         "existing");
  update(R"({"sessionUpdate":"replay_complete"})", "existing");
  request_permission(R"("reestablished")", R"({"sessionId":"existing","title":"Review resumed operation",)"
                                         R"("subject":{"type":"tool_call","toolCall":{"toolCallId":"t","title":"Live title"}},)"
                                         R"("options":[{"optionId":"yes","name":"Allow","kind":"allow_once"}]})");
  EXPECT_FALSE(client.permission());
  EXPECT_FALSE(client.permission_sequence());
  EXPECT_FALSE(client.choose_permission(0));
  EXPECT_EQ(client.inbound_requests(), (std::vector<rpc::Id>{std::string{"reestablished"}}));
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"t","title":"Later title"})", "existing");
  update(R"({"sessionUpdate":"state_update","state":"requires_action"})", "existing");
  reply_to(*resume->id, "{}");
  ASSERT_TRUE(client.permission() && client.permission()->tool());
  EXPECT_EQ(client.permission()->title, "Review resumed operation");
  EXPECT_EQ(client.permission()->tool()->title, "Live title");
  EXPECT_EQ(client.permission()->tool()->kind, "read");
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 4);
  EXPECT_EQ(std::get<acp::ToolCall>(events.back()).title, "Later title");
  const auto& history = std::get<acp::InteractionStarted>(events[2]);
  EXPECT_EQ(std::get<acp::PermissionRequest>(history.context).tool()->title, "Live title");
}

TEST_F(AcpV2Resume, RejectsMalformedPermissionToolPatchesBeforeStaging) {
  initialize(V2_INITIALIZE);
  const auto resume = rpc::parse(sent.back());
  ASSERT_TRUE(resume && resume->id);
  update(R"({"sessionUpdate":"tool_call_update","toolCallId":"t","title":"Replayed title",)"
         R"("locations":[{"path":"/workspace/replayed.txt"}]})",
         "existing");
  update(R"({"sessionUpdate":"replay_complete"})", "existing");
  const auto sent_before = sent.size();
  request_permission("42", R"({"sessionId":"existing","title":"Review operation",)"
                           R"("subject":{"type":"tool_call","toolCall":{"toolCallId":"t",)"
                           R"("title":"Wrong title","locations":{}}},)"
                           R"("options":[{"optionId":"yes","name":"Allow","kind":"allow_once"}]})");
  ASSERT_EQ(sent.size(), sent_before + 1);
  const auto response = rpc::parse(sent.back());
  ASSERT_TRUE(response && response->error);
  EXPECT_EQ(response->id, rpc::Id{42});
  EXPECT_EQ(response->error->code, -32602);
  EXPECT_TRUE(client.inbound_requests().empty());

  update(R"({"sessionUpdate":"state_update","state":"idle"})", "existing");
  reply_to(*resume->id, "{}");
  ASSERT_EQ(client.state(), State::Ready);
  EXPECT_FALSE(client.permission());
  EXPECT_FALSE(client.choose_permission(0));
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  ASSERT_TRUE(std::holds_alternative<acp::ToolCall>(events.front()));
  EXPECT_EQ(std::get<acp::ToolCall>(events.front()).title, "Replayed title");
  request_permission("43", R"({"sessionId":"existing","title":"Review operation",)"
                           R"("subject":{"type":"tool_call","toolCall":{"toolCallId":"t"}},)"
                           R"("options":[{"optionId":"yes","name":"Allow","kind":"allow_once"}]})");
  ASSERT_TRUE(client.permission() && client.permission()->tool());
  const auto& tool = *client.permission()->tool();
  EXPECT_EQ(tool.title, "Replayed title");
  ASSERT_TRUE(tool.locations && tool.locations->size() == 1);
  EXPECT_EQ(tool.locations->front().path, "/workspace/replayed.txt");
}

TEST_F(AcpV2Resume, DiscardsDeferredPermissionsWhenResumeFails) {
  initialize(V2_INITIALIZE);
  constexpr auto params = R"({"sessionId":"existing","title":"Pending question",)"
                          R"("options":[{"optionId":"yes","name":"Allow","kind":"allow_once"}]})";
  request_permission("90", params);
  request_permission("91", params);
  EXPECT_FALSE(client.permission());
  const auto resume = rpc::parse(sent.back());
  ASSERT_TRUE(resume && resume->id);
  withdraw_request("90");
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":90,"result":{"outcome":{"outcome":"cancelled"}}})");
  error_reply_to(*resume->id, {-32002, "Missing session"});
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":91,"result":{"outcome":{"outcome":"cancelled"}}})");
  EXPECT_TRUE(client.inbound_requests().empty());
  EXPECT_FALSE(client.permission());
}

TEST_F(AcpV2Resume, RequestsFullReplayAtStartupAndAcceptsEmptyHistory) {
  initialize(V2_INITIALIZE);
  ASSERT_EQ(client.state(), State::LoadingSession);
  ASSERT_EQ(sent.size(), 2);
  const auto request = rpc::parse(sent.back());
  ASSERT_TRUE(request);
  EXPECT_EQ(request->method, "session/resume");
  EXPECT_EQ(request->params.str, R"({"sessionId":"existing","cwd":"/workspace","replayFrom":{"type":"start"}})");
  update(R"({"sessionUpdate":"replay_complete"})", "existing");
  update(R"({"sessionUpdate":"state_update","state":"idle"})", "existing");
  reply("{}");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "existing");
  EXPECT_TRUE(client.replays_session_history());
}

TEST_F(AcpV2Resume, DiscoversTheSavedWorkspaceAndSendsTheCompleteRootsWithReplay) {
  initialize(V2_WITH_ROOTS);
  auto list = rpc::parse(sent.back());
  ASSERT_TRUE(list);
  EXPECT_EQ(list->method, "session/list");
  reply(R"({"sessions":[],"nextCursor":"1"})");
  list = rpc::parse(sent.back());
  ASSERT_TRUE(list);
  EXPECT_TRUE(list->params.str.contains(R"("cursor":"1")"));
  reply(R"({"sessions":[{"sessionId":"existing","cwd":"/workspace","additionalDirectories":[)"
        R"("/shared","/shared","/workspace","/other"]}]})");
  const auto resume = rpc::parse(sent.back());
  ASSERT_TRUE(resume);
  EXPECT_EQ(resume->method, "session/resume");
  EXPECT_EQ(resume->params.str,
            R"({"sessionId":"existing","cwd":"/workspace","replayFrom":{"type":"start"},"additionalDirectories":["/shared","/other"]})");
  update(R"({"sessionUpdate":"replay_complete"})", "existing");
  update(R"({"sessionUpdate":"state_update","state":"idle"})", "existing");
  reply("{}");
  EXPECT_EQ(snapshot().additional_directories(), (std::vector<std::string>{"/shared", "/other"}));
}

TEST_F(AcpV2, KeepsWaitingWhenAcceptancePrecedesForegroundWork) {
  ready_v2();
  EXPECT_TRUE(client.submit("Hello"));
  const auto send_prompt = rpc::parse(sent.back());
  ASSERT_TRUE(send_prompt);
  EXPECT_EQ(send_prompt->method, "session/prompt");
  EXPECT_TRUE(send_prompt->params.str.starts_with(
      R"({"sessionId":"session","prompt":[{"type":"text","text":"Hello"}],"idempotencyKey":")"));
  reply(R"({"messageId":"user-1"})");
  state_update("idle");
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_TRUE(client.can_submit());
  state_update("running");
  EXPECT_EQ(client.state(), State::Running);
  state_update("idle");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV2, SupportsResourceLinksWithoutImageCapability) {
  ready_v2();
  const std::vector attachments{acp::Content{"resource_link", {}, "file:///workspace/notes.txt", "notes.txt"}};
  EXPECT_FALSE(client.supports_images());
  EXPECT_FALSE(client.submit(""));
  ASSERT_TRUE(client.submit("", attachments));
  const auto request = rpc::parse(sent.back());
  ASSERT_TRUE(request);
  EXPECT_TRUE(request->params.str.starts_with(
      R"({"sessionId":"session","prompt":[{"type":"resource_link","uri":"file:///workspace/notes.txt","name":"notes.txt"}],"idempotencyKey":")"));
  error_reply(-32602, "Resource unavailable");
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_TRUE(std::get<Message>(events[0]).text.ends_with("[Linked: notes.txt]"));
}

TEST_F(AcpV2, SendsImagesOnlyWhenAdvertised) {
  const std::vector attachments{acp::Content{"image", {}, {}, {}, "image/png", "AAAA"}};
  ready_v2();
  EXPECT_FALSE(client.submit("image", attachments));
  EXPECT_EQ(sent.size(), 2);
}

TEST_F(AcpV2, UsesV2ImageCapabilityObject) {
  initialize(R"({"protocolVersion":2,"info":{"name":"fixture","version":"2"},)"
             R"("capabilities":{"session":{"prompt":{"image":{}}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.supports_images());
  const std::vector attachments{acp::Content{"image", {}, {}, {}, "image/png", "AAAA"}};
  ASSERT_TRUE(client.submit("image", attachments));
  const auto request = rpc::parse(sent.back());
  ASSERT_TRUE(request);
  EXPECT_TRUE(request->params.str.starts_with(
      R"({"sessionId":"session","prompt":[{"type":"text","text":"image"},{"type":"image","mimeType":"image/png","data":"AAAA"}],"idempotencyKey":")"));
}

TEST_F(AcpV2, UsesAgentEchoAndKeepsAnOutstandingSubmissionAfterWorkEnds) {
  ready_v2();
  EXPECT_TRUE(client.submit("Original input"));
  EXPECT_TRUE(client.take_events().empty());
  update(R"({"sessionUpdate":"user_message","messageId":"user-1","content":[{"type":"text","text":"Echo"}]})");
  state_update("running");
  state_update("idle");
  EXPECT_EQ(client.state(), State::Running);
  reply(R"({"messageId":"user-1"})");
  EXPECT_EQ(client.state(), State::Ready);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  const auto& echo = std::get<Message>(events.front());
  EXPECT_EQ(echo.role, Message::Role::User);
  EXPECT_EQ(echo.id, "user-1");
  EXPECT_EQ(echo.text, "Echo");
  EXPECT_TRUE(echo.upsert);
}

TEST_F(AcpV2, SeparatesPromptErrorsFromForegroundCompletion) {
  ready_v2();
  EXPECT_TRUE(client.submit("Reject this"));
  error_reply(-32602, "Rejected");
  EXPECT_EQ(client.state(), State::Ready);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  const auto& rejection = std::get<Message>(events.front());
  EXPECT_EQ(rejection.role, Message::Role::System);
  EXPECT_EQ(rejection.text, "Agent error -32602: Rejected\nRejected prompt:\nReject this");
  EXPECT_TRUE(client.submit("Start a hook"));
  state_update("requires_action");
  error_reply(-32602, "Rejected after the hook");
  EXPECT_EQ(client.state(), State::Running);
  state_update("idle");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV2, TracksFollowUpResponsesByIdWhileWorkingAndWaitingForAction) {
  ready_v2();
  ASSERT_TRUE(client.submit("Start working"));
  state_update("running");
  reply(R"({"messageId":"first"})");

  ASSERT_TRUE(client.submit("Held follow-up"));
  const auto held = rpc::parse(sent.back());
  ASSERT_TRUE(held && held->id);
  state_update("requires_action");
  ASSERT_TRUE(client.submit("Inserted follow-up"));
  const auto inserted = rpc::parse(sent.back());
  ASSERT_TRUE(inserted && inserted->id);
  EXPECT_NE(held->id, inserted->id);
  EXPECT_EQ(client.pending_prompt_count(), 2u);
  EXPECT_EQ(client.status(), "Waiting for action");

  reply_to(*inserted->id, R"({"messageId":"second"})");
  update(R"({"sessionUpdate":"user_message","messageId":"second","content":[{"type":"text","text":"Agent echo"}]})");
  state_update("idle");
  EXPECT_EQ(client.pending_prompt_count(), 1u);
  EXPECT_EQ(client.state(), State::Running);
  error_reply_to(*held->id, {-32602, "Rejected follow-up"});
  EXPECT_EQ(client.pending_prompt_count(), 0u);
  EXPECT_EQ(client.state(), State::Ready);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 2);
  EXPECT_EQ(std::get<Message>(events[0]).text, "Agent echo");
  EXPECT_EQ(std::get<Message>(events[1]).text,
            "Agent error -32602: Rejected follow-up\nRejected prompt:\nHeld follow-up");
}

TEST_F(AcpV2, ARejectedFollowUpDoesNotClearAnEarlierAcceptance) {
  ready_v2();
  ASSERT_TRUE(client.submit("Start working"));
  reply(R"({"messageId":"first"})");
  ASSERT_TRUE(client.submit("Reject this"));
  error_reply(-32602, "Invalid prompt");
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_EQ(client.status(), "Waiting for agent");
  state_update("running");
  state_update("idle");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV2, ReportsPostAcceptanceErrorsOnceAndOnlyForTheActiveSession) {
  ready_v2();
  EXPECT_TRUE(client.submit("Execute"));
  reply(R"({"messageId":"user-1"})");
  state_update("running");
  constexpr auto failure = R"({"sessionUpdate":"state_update","state":"idle","stopReason":"error",)"
                           R"("error":{"code":-32603,"message":"Work failed"}})";
  update(failure, "other");
  EXPECT_EQ(client.state(), State::Running);
  update(failure);
  update(failure);
  EXPECT_EQ(client.state(), State::Ready);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_EQ(std::get<Message>(events.front()).text, "Agent error -32603: Work failed");
}

TEST_F(AcpV2, CancelsForegroundWorkAndKeepsThePromptResponseIndependent) {
  ready_v2();
  EXPECT_TRUE(client.submit("Cancel this"));
  const auto prompt = rpc::parse(sent.back());
  ASSERT_TRUE(prompt && prompt->id);
  state_update("running");
  client.cancel();
  ASSERT_EQ(client.state(), State::Cancelling);
  const auto cancel = rpc::parse(sent.back());
  ASSERT_TRUE(cancel);
  EXPECT_EQ(cancel->method, "session/cancel");
  EXPECT_FALSE(cancel->id);
  reply_to(*prompt->id, R"({"messageId":"user-1"})");
  EXPECT_EQ(client.state(), State::Cancelling);
  update(R"({"sessionUpdate":"state_update","state":"idle","stopReason":"cancelled"})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.status(), "Ready · cancelled");
}

TEST_F(AcpV2, CancelsAnUninsertedPromptWithoutAStateTransition) {
  ready_v2();
  ASSERT_TRUE(client.submit("Cancel before starting"));
  const auto prompt = rpc::parse(sent.back());
  ASSERT_TRUE(prompt && prompt->id);
  client.cancel();
  ASSERT_EQ(client.state(), State::Cancelling);
  error_reply_to(*prompt->id, {-32800, "Request cancelled"});
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.status(), "Ready · cancelled");
  EXPECT_TRUE(client.take_events().empty());
}

TEST_F(AcpV2, HandlesAnUninsertedPromptCancellationAfterForegroundWorkStops) {
  ready_v2();
  ASSERT_TRUE(client.submit("Cancel the pre-insertion hook"));
  const auto prompt = rpc::parse(sent.back());
  ASSERT_TRUE(prompt && prompt->id);
  state_update("running");
  client.cancel();
  update(R"({"sessionUpdate":"state_update","state":"idle","stopReason":"cancelled"})");
  EXPECT_EQ(client.state(), State::Running);
  error_reply_to(*prompt->id, {-32800, "Request cancelled"});
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.status(), "Ready · cancelled");
  EXPECT_TRUE(client.take_events().empty());
}

TEST_F(AcpV2, CancelsOnlyPromptsSentBeforeTheCancellationNotification) {
  ready_v2();
  state_update("running");
  ASSERT_TRUE(client.submit("First held prompt"));
  const auto first = rpc::parse(sent.back());
  ASSERT_TRUE(first && first->id);
  ASSERT_TRUE(client.submit("Second held prompt"));
  const auto second = rpc::parse(sent.back());
  ASSERT_TRUE(second && second->id);
  client.cancel();
  ASSERT_EQ(client.state(), State::Cancelling);
  ASSERT_TRUE(client.submit("Send after cancellation"));
  const auto after = rpc::parse(sent.back());
  ASSERT_TRUE(after && after->id);
  ASSERT_TRUE(client.submit("Another later prompt"));
  const auto later = rpc::parse(sent.back());
  ASSERT_TRUE(later && later->id);

  error_reply_to(*first->id, {-32800, "Request cancelled"});
  EXPECT_EQ(client.state(), State::Cancelling);
  update(R"({"sessionUpdate":"state_update","state":"idle","stopReason":"cancelled"})");
  error_reply_to(*second->id, {-32800, "Request cancelled"});
  EXPECT_EQ(client.pending_prompt_count(), 2u);
  EXPECT_TRUE(client.take_events().empty());
  error_reply_to(*later->id, {-32800, "Cancelled by the agent"});
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_TRUE(std::get<Message>(events.front()).text.ends_with("Another later prompt"));
  reply_to(*after->id, R"({"messageId":"after"})");
  state_update("running");
  state_update("idle");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.pending_prompt_count(), 0u);
}

TEST_F(AcpV2, WaitsForEachCancelledPromptWhenForegroundWorkHasNotStarted) {
  ready_v2();
  ASSERT_TRUE(client.submit("First"));
  const auto first = rpc::parse(sent.back());
  ASSERT_TRUE(first && first->id);
  ASSERT_TRUE(client.submit("Second"));
  const auto second = rpc::parse(sent.back());
  ASSERT_TRUE(second && second->id);
  client.cancel();
  error_reply_to(*second->id, {-32800, "Request cancelled"});
  EXPECT_EQ(client.state(), State::Cancelling);
  error_reply_to(*first->id, {-32800, "Request cancelled"});
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.status(), "Ready · cancelled");
  EXPECT_TRUE(client.take_events().empty());
}

TEST_F(AcpV2, TreatsAnUnrecognizedForegroundStateAsBusy) {
  ready_v2();
  state_update("_future");
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_EQ(client.status(), "Agent activity unknown");
  state_update("idle");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV2, ShowsUnansweredPromptAfterDisconnectionWithoutResending) {
  ready_v2();
  ASSERT_TRUE(client.submit("Acknowledged input"));
  reply(R"({"messageId":"first"})");
  EXPECT_TRUE(client.submit("Unanswered input"));
  EXPECT_TRUE(client.submit("Another unanswered input"));
  client.disconnected("Agent exited");
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_EQ(sent.size(), 5);
  EXPECT_EQ(client.pending_prompt_count(), 0u);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 3);
  EXPECT_NE(std::get<Message>(events.front()).text.find("Unanswered input"), std::string::npos);
  EXPECT_NE(std::get<Message>(events[1]).text.find("Another unanswered input"), std::string::npos);
}

TEST_F(AcpV2, ResendsTheOriginalPromptAndKeyOnlyOnRequestAfterReconnecting) {
  ready_v2();
  const std::vector attachments{acp::Content{"resource_link", {}, "file:///workspace/test.txt", "test.txt"}};
  ASSERT_TRUE(client.submit("run", attachments));
  const auto original = rpc::parse(sent.back());
  ASSERT_TRUE(original && original->id);
  ASSERT_TRUE(client.submit("run", attachments));
  const auto other = rpc::parse(sent.back());
  ASSERT_TRUE(other && other->id);
  EXPECT_NE(original->params.str, other->params.str);
  reply_to(*other->id, R"({"messageId":"other"})");
  client.disconnected("Lost acknowledgement");
  ASSERT_EQ(client.unanswered_prompts().size(), 1);
  const auto number = client.unanswered_prompts().front().number;
  ASSERT_FALSE(client.retry_prompt(number));
  auto unanswered = client.take_unanswered_prompts();

  const auto before_reconnect = sent.size();
  client = Session(connection, "/workspace", "session", {}, std::move(unanswered));
  initialize(V2_INITIALIZE);
  update(R"({"sessionUpdate":"user_message","messageId":"original","content":[{"type":"text","text":"run"}]})");
  update(R"({"sessionUpdate":"replay_complete"})");
  state_update("idle");
  reply("{}");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(sent.size(), before_reconnect + 2);

  accepting_sends = false;
  EXPECT_FALSE(client.retry_prompt(number));
  ASSERT_EQ(client.unanswered_prompts().size(), 1);
  accepting_sends = true;
  ASSERT_TRUE(client.retry_prompt(number));
  const auto retry = rpc::parse(sent.back());
  ASSERT_TRUE(retry && retry->id);
  EXPECT_EQ(retry->method, "session/prompt");
  EXPECT_EQ(retry->params.str, original->params.str);
  EXPECT_EQ(client.pending_prompt_count(), 1u);
  EXPECT_TRUE(client.unanswered_prompts().empty());
  EXPECT_FALSE(client.retry_prompt(number));
  reply_to(*retry->id, R"({"messageId":"original"})");
  EXPECT_EQ(client.pending_prompt_count(), 0u);
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV2, KeepsUnansweredPromptsScopedToTheirOriginalSession) {
  ready_v2();
  ASSERT_TRUE(client.submit("original input"));
  client.disconnected("Lost acknowledgement");
  auto unanswered = client.take_unanswered_prompts();
  ASSERT_EQ(unanswered.size(), 1);
  const auto number = unanswered.front().number;
  client = Session(connection, "/workspace", "different", {}, std::move(unanswered));
  initialize(V2_INITIALIZE);
  update(R"({"sessionUpdate":"replay_complete"})", "different");
  update(R"({"sessionUpdate":"state_update","state":"idle"})", "different");
  reply("{}");
  ASSERT_EQ(client.state(), State::Ready);
  const auto sent_before_retry = sent.size();
  EXPECT_FALSE(client.retry_prompt(number));
  EXPECT_EQ(sent.size(), sent_before_retry);
  ASSERT_EQ(client.unanswered_prompts().size(), 1);
}

TEST_F(AcpV2, PreservesUncertaintyWhenThePromptResponseIsMalformed) {
  ready_v2();
  ASSERT_TRUE(client.submit("Unconfirmed input"));
  reply(R"({"messageId":null})");
  EXPECT_EQ(client.state(), State::Failed);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 2);
  EXPECT_NE(std::get<Message>(events.front()).text.find("Unconfirmed input"), std::string::npos);
}

TEST_F(AcpV2, EmitsMessageChunksAndReplacementByRoleAndId) {
  ready_v2();
  update(R"({"sessionUpdate":"agent_message_chunk","messageId":"a","content":{"type":"text","text":"first"}})");
  update(R"({"sessionUpdate":"agent_thought","messageId":"a","content":[{"type":"text","text":"thought"}]})");
  update(R"({"sessionUpdate":"agent_message","messageId":"a"})");
  update(R"({"sessionUpdate":"agent_message","messageId":"a","content":null})");
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 3);
  const auto& chunk = std::get<Message>(events[0]);
  EXPECT_TRUE(chunk.append);
  EXPECT_EQ(chunk.text, "first");
  EXPECT_EQ(std::get<Message>(events[1]).role, Message::Role::Thought);
  const auto& clear = std::get<Message>(events[2]);
  EXPECT_FALSE(clear.append);
  EXPECT_EQ(clear.id, "a");
  EXPECT_TRUE(clear.text.empty());
}

TEST_F(AcpV2, RejectsNullRequestIdsAndBatchesAndAnswersUnsupportedRequests) {
  ready_v2();
  const auto wire_count = sent.size();
  client.receive(R"({"jsonrpc":"2.0","id":null,"method":"session/update","params":{}})");
  ASSERT_EQ(sent.size(), wire_count + 1);
  EXPECT_NE(sent.back().find(R"("id":null)"), std::string::npos);
  EXPECT_NE(sent.back().find(R"("code":-32600)"), std::string::npos);
  client.receive(R"([{"jsonrpc":"2.0","id":"batch","method":"test"}])");
  ASSERT_EQ(sent.size(), wire_count + 2);
  EXPECT_NE(sent.back().find(R"("id":null)"), std::string::npos);
  EXPECT_NE(sent.back().find(R"("code":-32600)"), std::string::npos);
  client.receive(R"({"jsonrpc":"2.0","id":"unsupported","method":"example","params":{}})");
  ASSERT_EQ(sent.size(), wire_count + 3);
  const auto response = rpc::parse(sent.back());
  ASSERT_TRUE(response && response->error);
  EXPECT_EQ(response->id, rpc::Id{std::string("unsupported")});
  EXPECT_EQ(response->error->code, -32601);
  EXPECT_EQ(client.state(), State::Ready);

  accepting_sends = false;
  client.receive(R"({"jsonrpc":"2.0","id":null,"method":"test"})");
  ASSERT_TRUE(connection.reply_failure());
  accepting_sends = true;
  client.receive(R"({"jsonrpc":"2.0","id":"late","method":"test"})");
  EXPECT_EQ(sent.size(), wire_count + 3);
}

}  // namespace
}  // namespace mitten::test
