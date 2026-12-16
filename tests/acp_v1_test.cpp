#include "acp_v1_fixture.hpp"

namespace mitten {
namespace {

using acp::Message;
using acp::ToolCall;
using test::AcpV1;
using test::State;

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
      : AcpV1({}, {.mcp_servers = {
                       McpServer{"local", "stdio", "/usr/bin/example", {"--stdio"}, {{"FLAG", "one"}}, {}, {}},
                       McpServer{"remote", "http", {}, {}, {}, "https://example.test/mcp", {{"X-Test", "two"}}}}}) {}
};

class AcpV1SystemPrompt : public AcpV1 {
protected:
  AcpV1SystemPrompt() : AcpV1({}, {.mcp_servers = {}, .system_prompt = "Use short answers.\nShow examples."}) {}
};

class AcpV1AdditionalDirectories : public AcpV1 {
protected:
  AcpV1AdditionalDirectories()
      : AcpV1({}, {.mcp_servers = {}, .additional_directories = {"/shared", "/with spaces"}}) {}
};

TEST_F(AcpV1, AdvertisesSupportedCapabilitiesAndAppliesEarlyCommands) {
  initialize();
  ASSERT_EQ(sent.size(), 2);
  EXPECT_NE(sent[0].find(R"("protocolVersion":1)"), std::string::npos);
  EXPECT_NE(
      sent[0].find(
          R"("clientCapabilities":{"session":{"configOptions":{"boolean":{}},"notices":{},"compaction":{}},"plan":{},"elicitation":{"form":{},"url":{}}})"),
      std::string::npos);
  EXPECT_NE(sent[0].find(R"("name":"mitten")"), std::string::npos);
  EXPECT_NE(sent[1].find(R"("cwd":"/workspace")"), std::string::npos);
  EXPECT_NE(sent[1].find(R"("mcpServers":[])"), std::string::npos);

  update(
      R"({"sessionUpdate":"available_commands_update","availableCommands":[{"name":"ask","description":"Ask","input":{"hint":"question"},"type":{"extension":true}}]})");
  update(R"({"sessionUpdate":"available_commands_update","availableCommands":[]})", "unrelated");
  reply(R"({"sessionId":"session","futureField":true})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.agent(), "fixture");
  ASSERT_EQ(client.commands().size(), 1);
  EXPECT_EQ(client.commands()[0].name, "ask");
  ASSERT_TRUE(client.commands()[0].input.has_value());
  EXPECT_EQ(client.commands()[0].input->hint, "question");
}

TEST_F(AcpV1, KeepsPreviousCommandsWhenAnUpdateContainsAMalformedCommand) {
  ready();
  update(R"({"sessionUpdate":"available_commands_update","availableCommands":[{"name":"ask","description":"Ask"}]})");
  update(
      R"({"sessionUpdate":"available_commands_update","availableCommands":[{"name":"new","description":"New"},false]})");
  ASSERT_EQ(client.commands().size(), 1);
  EXPECT_EQ(client.commands().front().name, "ask");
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
  const acp::SessionInfo target{"past", "/previous", {}, {}};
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

TEST_F(AcpV1SystemPrompt, AppendsThePresetPromptToNewAndReopenedSessions) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"systemPrompt":{},"resume":{}}}})");
  const auto request = rpc::parse(sent.back());
  ASSERT_TRUE(request);
  ASSERT_EQ(request->method, "session/new");
  const std::string prompt =
      R"("systemPrompt":{"mode":"append","content":[{"type":"text","text":"Use short answers.\nShow examples."}]})";
  EXPECT_EQ(request->params.str, R"({"cwd":"/workspace","mcpServers":[],)" + prompt + "}");
  reply(R"({"sessionId":"session"})");

  ASSERT_TRUE(client.load_session({"past", "/old", {}, {}}));
  const auto resumed = rpc::parse(sent.back());
  ASSERT_TRUE(resumed);
  EXPECT_EQ(resumed->method, "session/resume");
  EXPECT_EQ(resumed->params.str, R"({"sessionId":"past","cwd":"/old","mcpServers":[],)" + prompt + "}");
}

TEST_F(AcpV1SystemPrompt, RefusesAConfiguredPromptWithoutAgentSupport) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"systemPrompt":null}}})");
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_EQ(sent.size(), 1);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_TRUE(std::get<Message>(events.front()).text.contains("sessionCapabilities.systemPrompt"));
}

TEST_F(AcpV1, SendsAnExplicitSystemPromptUsingTheWorkingDirectoryOfTheLoadedSession) {
  initialize(R"({"protocolVersion":1,"agentInfo":{"name":"fixture","version":"1"},"agentCapabilities":)"
             R"({"loadSession":true,"sessionCapabilities":{"systemPrompt":{}}}})");
  reply(R"({"sessionId":"session"})");
  const acp::SessionInfo saved{"old", "/old", {}, {}};
  client.prepare_reopen(connection, saved, {.argv = {"agent"}, .env = {}, .preset_name = "demo"},
                        FilledPromptSnippet{{"{{_agent_name}}/{{_preset_name}} at {{_cwd}}", {"review", {}}}, {}});
  client.begin_open(saved);
  const auto loaded = rpc::parse(sent.back());
  ASSERT_TRUE(loaded);
  EXPECT_EQ(loaded->method, "session/load");
  EXPECT_EQ(loaded->params.str,
            R"({"sessionId":"old","cwd":"/old","mcpServers":[],)"
            R"("systemPrompt":{"mode":"append","content":[{"type":"text","text":"fixture/demo at /old"}]}})");
}

TEST_F(AcpV1AdditionalDirectories, SendsAllConfiguredRootsWhenCreatingOrLoading) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true,"sessionCapabilities":)"
             R"({"additionalDirectories":{}}}})");
  const auto request = rpc::parse(sent.back());
  ASSERT_TRUE(request);
  EXPECT_EQ(request->method, "session/new");
  EXPECT_EQ(request->params.str,
            R"({"cwd":"/workspace","mcpServers":[],"additionalDirectories":["/shared","/with spaces"]})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.load_session({"past", "/old", {}, {}, std::vector<std::string>{"/shared", "/with spaces"}}));
  const auto loaded = rpc::parse(sent.back());
  ASSERT_TRUE(loaded);
  EXPECT_EQ(loaded->method, "session/load");
  EXPECT_EQ(loaded->params.str,
            R"({"sessionId":"past","cwd":"/old","mcpServers":[],"additionalDirectories":["/shared","/with spaces"]})");
}

TEST_F(AcpV1AdditionalDirectories, RequiresAgentSupportBeforeSendingRoots) {
  initialize();
  EXPECT_EQ(sent.size(), 1);
  EXPECT_EQ(client.state(), State::Failed);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_TRUE(std::get<Message>(events.front()).text.contains("sessionCapabilities.additionalDirectories"));
}

TEST_F(AcpV1AdditionalDirectories, ConfirmsUnknownRootsAndKeepsAnExplicitEmptyOverride) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true,"sessionCapabilities":)"
             R"({"additionalDirectories":{},"list":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.load_session({"past", "/old", {}, {}}));
  EXPECT_EQ(rpc::parse(sent.back())->method, "session/list");
  reply(R"({"sessions":[{"sessionId":"past","cwd":"/old"}]})");
  ASSERT_TRUE(client.needs_root_review());
  ASSERT_TRUE(client.complete_root_review(std::vector<std::string>{}));
  EXPECT_EQ(rpc::parse(sent.back())->method, "session/load");
  EXPECT_TRUE(rpc::parse(sent.back())->params.str.contains(R"("additionalDirectories":[])"));
  reply("{}");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_TRUE(client.additional_directories().empty());
}

TEST_F(AcpV1, ListsSessionsWithScopeAndOpaqueCursor) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true,"sessionCapabilities":{"list":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.list_sessions(false));
  ASSERT_EQ(client.state(), State::Ready);
  EXPECT_EQ(rpc::parse(sent.back())->params.str, R"({"cwd":"/workspace"})");
  reply(
      R"({"sessions":[{"sessionId":"past","cwd":"/workspace","title":"Past","updatedAt":"2026-11-19T03:00:00Z"}],"nextCursor":"opaque"})");
  const auto page = take_session_page();
  ASSERT_TRUE(page);
  ASSERT_EQ(page->sessions.size(), 1);
  EXPECT_EQ(page->sessions[0].title, "Past");
  EXPECT_EQ(page->sessions[0].updated_at, "2026-11-19T03:00:00Z");
  ASSERT_TRUE(client.list_sessions(true, page->next_cursor));
  EXPECT_EQ(rpc::parse(sent.back())->params.str, R"({"cursor":"opaque"})");
  reply(R"({"sessions":[]})");
  EXPECT_FALSE(take_session_page()->next_cursor);
}

TEST_F(AcpV1, RejectsASessionPageWithAMalformedEntry) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"list":{}}}})");
  reply(R"({"sessionId":"session"})");
  const auto query = client.list_sessions(false);
  ASSERT_TRUE(query);
  reply(R"({"sessions":[{"sessionId":"past","cwd":"/workspace"},false]})");
  EXPECT_EQ(client.state(), State::Ready);
  const auto result = client.take_catalog_reply();
  ASSERT_TRUE(result);
  EXPECT_EQ(result->query, *query);
  ASSERT_FALSE(result->result);
  EXPECT_EQ(result->result.error(), "Invalid session/list response");
  EXPECT_TRUE(client.take_events().empty());
}

TEST_F(AcpV1, DiscardsSupersededCatalogRepliesAndCancelsOnlyTheirQuestions) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"list":{}}}})");
  reply(R"({"sessionId":"session"})");
  const auto first = client.list_sessions(false);
  ASSERT_TRUE(first);
  EXPECT_TRUE(client.can_submit());
  client.receive(
      R"({"jsonrpc":"2.0","id":"question","method":"elicitation/create","params":{"requestId":3,"mode":"form","message":"List?","requestedSchema":{"type":"object"}}})");
  ASSERT_TRUE(client.catalog_elicitation() && client.catalog_elicitation()->form());
  EXPECT_FALSE(client.form());
  client.receive(
      R"({"jsonrpc":"2.0","id":"conversation-question","method":"elicitation/create","params":{"sessionId":"session","mode":"form","message":"Continue?","requestedSchema":{"type":"object"}}})");
  const auto sequence = client.elicitation_sequence();
  ASSERT_TRUE(sequence);
  client.cancel_catalog(*first);
  EXPECT_FALSE(client.catalog_elicitation());
  ASSERT_EQ(rpc::parse(sent.back())->id, rpc::Id("question"));
  EXPECT_EQ(rpc::parse(sent.back())->result.str, R"({"action":"cancel"})");
  EXPECT_EQ(client.elicitation_sequence(), sequence);
  ASSERT_TRUE(client.answer_form(acp::FormAction::Accept));
  EXPECT_EQ(rpc::parse(sent.back())->id, rpc::Id("conversation-question"));
  ASSERT_TRUE(client.submit("Continue working"));
  const auto second = client.list_sessions(false, "cursor");
  const auto latest = client.list_sessions(true);
  ASSERT_TRUE(second && latest);
  reply_to(*first, R"({"sessions":[{"sessionId":"first"}]})");
  reply_to(*second, R"({"sessions":[{"sessionId":"second"}]})");
  EXPECT_FALSE(client.take_catalog_reply());
  reply_to(*latest, R"({"sessions":[{"sessionId":"latest"}]})");
  const auto result = client.take_catalog_reply();
  ASSERT_TRUE(result && result->result);
  EXPECT_EQ(result->query, *latest);
  ASSERT_EQ(result->result->sessions.size(), 1u);
  EXPECT_EQ(result->result->sessions[0].session_id, "latest");
  EXPECT_EQ(client.state(), State::Running);
}

TEST_F(AcpV1, CreatesSessionsDirectlyWithoutPresetSettings) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"options":{}}}})");
  EXPECT_EQ(client.state(), State::CreatingSession);
  EXPECT_TRUE(sent.back().contains(R"("method":"session/new")"));
  EXPECT_FALSE(sent.back().contains("configOptions"));
}

class AcpV1PresetOptions : public AcpV1 {
protected:
  AcpV1PresetOptions()
      : AcpV1({}, {.agent_settings = {{"effort", std::string("high")}, {"model", std::string("deep")}}}) {}

  void begin_options() {
    initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"options":{}}}})");
    ASSERT_EQ(client.state(), State::LoadingOptions);
    EXPECT_TRUE(client.opening());
  }
};

TEST_F(AcpV1PresetOptions, SendsPresetSettingsOnCreationAndReportsIgnoredValues) {
  begin_options();
  reply(R"({"configOptions":[{"id":"model","name":"Model","type":"select","currentValue":"fast",
           "options":[{"name":"Deep","value":"deep"},{"name":"Fast","value":"fast"}]}]})");
  ASSERT_EQ(client.state(), State::CreatingSession);
  EXPECT_TRUE(sent.back().contains(R"("method":"session/new")"));
  EXPECT_LT(sent.back().find(R"("configId":"model")"), sent.back().find(R"("configId":"effort")"));
  EXPECT_TRUE(sent.back().contains(R"("configId":"effort")"));
  const auto count = sent.size();
  // The agent keeps its own value. Mitten reports the difference without retrying the preset.
  reply(R"({"sessionId":"new","configOptions":[{"id":"model","name":"Model","type":"select","currentValue":"fast",
           "options":[{"name":"Deep","value":"deep"},{"name":"Fast","value":"fast"}]}]})");
  EXPECT_EQ(sent.size(), count);
  EXPECT_EQ(client.state(), State::Ready);
  std::string diagnostics;
  for (const auto& event : client.take_events())
    if (const auto* message = std::get_if<Message>(&event)) diagnostics += message->text;
  EXPECT_TRUE(diagnostics.contains("did not apply the requested value for 'model'"));
  EXPECT_TRUE(diagnostics.contains("'effort' was not reported"));
}

TEST_F(AcpV1PresetOptions, FallsBackWhenTheAdvertisedMethodDoesNotExist) {
  begin_options();
  client.receive(R"({"jsonrpc":"2.0","id":2,"error":{"code":-32601,"message":"Method not found"}})");
  EXPECT_EQ(client.state(), State::CreatingSession);
  EXPECT_TRUE(sent.back().contains(R"("method":"session/new")"));
}

TEST_F(AcpV1PresetOptions, ReportsAnOptionsFailureWithoutCreatingASession) {
  begin_options();
  const auto count = sent.size();
  client.receive(R"({"jsonrpc":"2.0","id":2,"error":{"code":-32603,"message":"Setup failed"}})");
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_EQ(sent.size(), count);
}

TEST_F(AcpV1, PresentsAndChangesAgentSuppliedConfigOptions) {
  initialize();
  reply(R"({"sessionId":"session","configOptions":[
    {"id":"model","configId":{"extension":true},"name":"Model","category":"model","type":"select","currentValue":"fast","options":[
      {"group":"recommended","name":"Recommended","options":[{"value":"fast","name":"Fast"},{"value":"deep","name":"Deep"}]}]},
    {"id":"verbose","name":"Verbose","type":"boolean","currentValue":false},
    {"id":"future","name":"Future","type":"future","currentValue":{"some":1}}
  ]})");
  ASSERT_EQ(client.config_options().size(), 2);
  EXPECT_EQ(client.config_options()[0].category, "model");
  EXPECT_FALSE(client.config_options()[1].category);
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
  EXPECT_EQ(client.config_options()[0].current, acp::ConfigValue{true});
  update(R"({"sessionUpdate":"config_option_update","configOptions":[]})");
  EXPECT_TRUE(client.config_options().empty());
}

class AcpV1PresetSettings : public AcpV1 {
protected:
  AcpV1PresetSettings()
      : AcpV1({}, {.mcp_servers = {},
                   .agent_settings = {
                       {"engine", std::string("deep")}, {"effort", std::string("high")}, {"unknown", true}}}) {}
};

TEST_F(AcpV1PresetSettings, AppliesTheModelBeforeValidatingTheOtherChoices) {
  initialize();
  reply(R"({"sessionId":"session","configOptions":[
    {"id":"effort","name":"Effort","type":"select","currentValue":"low","options":[{"value":"low","name":"Low"}]},
    {"id":"engine","name":"Model","category":"model","type":"select","currentValue":"fast",
     "options":[{"value":"fast","name":"Fast"},{"value":"deep","name":"Deep"}]}
  ]})");
  ASSERT_EQ(client.state(), State::SettingConfig);
  EXPECT_FALSE(client.can_submit());
  EXPECT_TRUE(sent.back().contains(R"("configId":"engine","value":"deep")"));
  reply(R"({"configOptions":[
    {"id":"effort","name":"Effort","type":"select","currentValue":"low","options":[{"value":"high","name":"High"}]}
  ]})");
  ASSERT_EQ(client.state(), State::SettingConfig);
  EXPECT_TRUE(sent.back().contains(R"("configId":"effort","value":"high")"));
  reply(R"({"configOptions":[]})");
  EXPECT_TRUE(client.can_submit());
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  EXPECT_TRUE(std::get<acp::Message>(events.front()).text.contains("'unknown'"));
}

TEST_F(AcpV1PresetSettings, PreservesTheConfigOfAnExistingSession) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.load_session({"saved", "/workspace", {}, {}}));
  const auto requests = sent.size();
  reply(R"({"configOptions":[
    {"id":"engine","name":"Model","type":"select","currentValue":"fast",
     "options":[{"value":"fast","name":"Fast"},{"value":"deep","name":"Deep"}]}
  ]})");
  EXPECT_EQ(sent.size(), requests);
  ASSERT_EQ(client.config_options().size(), 1);
  EXPECT_EQ(client.config_options().front().current, acp::ConfigValue{std::string("fast")});
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV1, ReplacesPlanAndKeepsValidContextUsageForTheActiveSession) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true}})");
  reply(R"({"sessionId":"session"})");
  EXPECT_FALSE(client.context_usage());
  update(
      R"({"sessionUpdate":"plan","entries":[{"content":"First","status":"pending"},{"content":"Second","status":"pending"}]})");
  ASSERT_EQ(client.plans().size(), 1);
  EXPECT_EQ(std::get<std::vector<acp::PlanEntry>>(client.plans().front().content).size(), 2);
  update(R"({"sessionUpdate":"plan","entries":[{"content":"Second","status":"in_progress"}]})");
  ASSERT_EQ(client.plans().size(), 1);
  const auto& entries = std::get<std::vector<acp::PlanEntry>>(client.plans().front().content);
  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries.front().status, "in_progress");

  update(R"({"sessionUpdate":"usage_update","used":50,"size":200})");
  update(R"({"sessionUpdate":"usage_update","used":80,"size":100})", "other");
  update(R"({"sessionUpdate":"usage_update","used":80,"size":0})");
  ASSERT_TRUE(client.context_usage());
  EXPECT_EQ(client.context_usage()->used, 50);
  EXPECT_EQ(client.context_usage()->size, 200);

  ASSERT_TRUE(client.load_session({"other", "/workspace", {}, {}}));
  reply("{}");
  EXPECT_FALSE(client.context_usage());
  EXPECT_TRUE(client.plans().empty());
}

TEST_F(AcpV1, ReplacesPlansByIdAndRemovesOnlyTheNamedPlan) {
  ready();
  update(R"({"sessionUpdate":"plan_update","plan":{"planId":"one","type":"items","entries":[false,)"
         R"({"content":"first","status":"pending","priority":"high"}]}})");
  update(R"({"sessionUpdate":"plan_update","plan":{"planId":"two","type":"markdown","content":"# Keep"}})");
  ASSERT_EQ(client.plans().size(), 2);
  const auto& items = std::get<std::vector<acp::PlanEntry>>(client.plans().front().content);
  ASSERT_EQ(items.size(), 1);
  EXPECT_EQ(items.front().content, "first");

  update(R"({"sessionUpdate":"plan_update","plan":{"planId":"one","type":"markdown",)"
         R"("content":"# Replacement","path":"/workspace/plan.md"}})");
  update(R"({"sessionUpdate":"plan_removed","planId":"missing"})");
  update(R"({"sessionUpdate":"plan_removed","planId":"one"})", "other-session");
  ASSERT_EQ(client.plans().size(), 2);
  EXPECT_EQ(client.plans().front().id, "one");
  const auto& markdown = std::get<acp::PlanMarkdown>(client.plans().front().content);
  EXPECT_EQ(markdown.content, "# Replacement");
  EXPECT_EQ(markdown.path, "/workspace/plan.md");

  update(R"({"sessionUpdate":"plan_removed","planId":"one"})");
  ASSERT_EQ(client.plans().size(), 1);
  EXPECT_EQ(client.plans().front().id, "two");
  update(R"({"sessionUpdate":"plan_update","plan":{"planId":"two","type":"items","entries":[]}})");
  ASSERT_EQ(client.plans().size(), 1);
  EXPECT_TRUE(std::get<std::vector<acp::PlanEntry>>(client.plans().front().content).empty());
}

TEST_F(AcpV1, TracksReportedSessionCostIndependentlyOfContextUpdates) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true}})");
  reply(R"({"sessionId":"session"})");
  EXPECT_FALSE(client.session_cost());
  update(R"({"sessionUpdate":"usage_update","used":0,"size":0,"cost":{"amount":0,"currency":"credits"}})");
  ASSERT_TRUE(client.session_cost());
  EXPECT_EQ(client.session_cost()->amount, 0);
  EXPECT_EQ(client.session_cost()->currency, "credits");
  EXPECT_FALSE(client.context_usage());

  update(R"({"sessionUpdate":"usage_update","used":50,"size":200,"cost":{"amount":0.002,"currency":"USD"}})");
  update(R"({"sessionUpdate":"usage_update","used":60,"size":200,"cost":null})");
  update(R"({"sessionUpdate":"usage_update","used":70,"size":200,"cost":{"currency":"USD"}})");
  update(R"({"sessionUpdate":"usage_update","used":80,"size":200,"cost":{"amount":"invalid","currency":"USD"}})");
  ASSERT_TRUE(client.session_cost());
  EXPECT_DOUBLE_EQ(client.session_cost()->amount, 0.002);
  EXPECT_EQ(client.session_cost()->currency, "USD");
  ASSERT_TRUE(client.context_usage());
  EXPECT_EQ(client.context_usage()->used, 80);

  update(R"({"sessionUpdate":"usage_update","used":90,"size":200,"cost":{"amount":0.015,"currency":"USD"}})");
  ASSERT_TRUE(client.session_cost());
  EXPECT_DOUBLE_EQ(client.session_cost()->amount, 0.015);
  update(R"({"sessionUpdate":"usage_update","used":90,"size":200,"cost":{"amount":5,"currency":"USD"}})", "past");
  ASSERT_TRUE(client.session_cost());
  EXPECT_DOUBLE_EQ(client.session_cost()->amount, 0.015);
  ASSERT_TRUE(client.load_session({"past", "/workspace", {}, {}}));
  reply("{}");
  EXPECT_FALSE(client.session_cost());
}

TEST_F(AcpV1, PreservesTheCurrentSessionUntilASwitchSucceeds) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true}})");
  reply(R"({"sessionId":"session"})");
  EXPECT_FALSE(client.list_sessions(false));
  const acp::SessionInfo previous{"past", "/previous", {}, {}};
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
  const acp::SessionInfo target{"past", "/previous", {}, {}};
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
  const acp::SessionInfo target{"past", "/previous", {}, {}};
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
  ASSERT_EQ(client.auth_methods().size(), 1);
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
  reply("null");
  ASSERT_EQ(client.state(), State::AuthenticationRequired);
  client.authenticate("agent");
  reply("{}");
  EXPECT_EQ(client.state(), State::CreatingSession);
  reply(R"({"sessionId":"session"})");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV1, NegotiatesTerminalSignInWithoutSendingAuthenticate) {
  initialize(R"({"protocolVersion":1,"authMethods":[
    {"id":"unsupported","name":"Other","type":"other"},
    {"id":"invalid","name":"Invalid","type":"terminal","args":42},
    {"id":"login","name":"Terminal","type":"terminal","description":"Interactive sign-in",
     "args":["--login","two words"],"env":{"AUTH_MODE":"interactive"}},
    {"id":"default","name":"Defaults","type":"terminal","args":null,"env":null}]})",
             true);
  EXPECT_TRUE(sent[0].contains(R"("auth":{"terminal":true})"));
  ASSERT_EQ(client.auth_methods().size(), 2);
  const auto& terminal = client.auth_methods().front();
  EXPECT_EQ(terminal.description, "Interactive sign-in");
  ASSERT_TRUE(terminal.args);
  EXPECT_EQ(*terminal.args, (std::vector<std::string>{"--login", "two words"}));
  ASSERT_TRUE(terminal.env);
  EXPECT_EQ(*terminal.env, (NamedValues{{"AUTH_MODE", "interactive"}}));
  EXPECT_FALSE(client.auth_methods().back().args);
  EXPECT_FALSE(client.auth_methods().back().env);

  client.receive(R"({"jsonrpc":"2.0","id":2,"error":{"code":-32000,"message":"Sign in"}})");
  ASSERT_EQ(client.state(), State::AuthenticationRequired);
  client.authenticate("login");
  EXPECT_EQ(sent.size(), 2);
  EXPECT_EQ(client.reconnect_after_terminal_authentication(), "");
  ASSERT_EQ(client.state(), State::Starting);
  ASSERT_EQ(sent.size(), 3);
  EXPECT_TRUE(sent.back().contains(R"("method":"initialize")"));
  EXPECT_TRUE(sent.back().contains(R"("auth":{"terminal":true})"));
  reply(R"({"protocolVersion":1})");
  EXPECT_TRUE(sent.back().contains(R"("method":"session/new")"));
  reply(R"({"sessionId":"next"})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_TRUE(client.auth_methods().empty());
}

TEST_F(AcpV1, RetriesTheSelectedSessionAfterTerminalSignIn) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true}})", true);
  reply(R"({"sessionId":"first"})");
  const acp::SessionInfo target{"second", "/other", "Selected", {}};
  ASSERT_TRUE(client.load_session(target));
  client.receive(R"({"jsonrpc":"2.0","id":3,"error":{"code":-32000,"message":"Sign in"}})");
  ASSERT_EQ(client.state(), State::AuthenticationRequired);
  EXPECT_EQ(client.reconnect_after_terminal_authentication(), "second");
  reply(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"resume":{}}}})");
  EXPECT_EQ(
      sent.back(),
      R"({"jsonrpc":"2.0","id":5,"method":"session/resume","params":{"sessionId":"second","cwd":"/other","mcpServers":[]}})");
  reply("{}");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "second");
  EXPECT_EQ(client.cwd(), "/other");
  EXPECT_EQ(client.session_metadata().title, "Selected");
}

TEST_F(AcpV1, ReconnectsAfterTerminalSignInWithoutReopeningAClosedSession) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"close":{}}}})", true);
  reply(R"({"sessionId":"first"})");
  ASSERT_TRUE(client.close_session());
  reply("{}");
  ASSERT_EQ(client.state(), State::Closed);

  EXPECT_FALSE(client.reconnect_after_terminal_authentication());
  reply(R"({"protocolVersion":1})");
  EXPECT_EQ(client.state(), State::Closed);
  EXPECT_EQ(sent.size(), 4);
  ASSERT_TRUE(client.new_session());
  EXPECT_TRUE(sent.back().contains(R"("method":"session/new")"));
}

TEST_F(AcpV1, IgnoresMalformedAuthenticationMetadata) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"auth":true},"authMethods":{}})", true);
  ASSERT_EQ(client.state(), State::CreatingSession);
  EXPECT_TRUE(client.auth_methods().empty());
  EXPECT_FALSE(client.can_logout());
  reply(R"({"sessionId":"session"})");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV1, RequiresAnObjectCapabilityToLogOut) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"auth":{"logout":null}}})");
  reply(R"({"sessionId":"session"})");
  EXPECT_FALSE(client.can_logout());
  client.logout();
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(sent.size(), 2);
}

TEST_F(AcpV1, ReadsAccountQuotaOnlyWithAnObjectCapability) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"quota":null}})");
  reply(R"({"sessionId":"session"})");
  EXPECT_FALSE(client.quota());
  EXPECT_FALSE(connection.request_quota());
  EXPECT_FALSE(connection.apply_quota_update(R"({"pools":[]})"));
  EXPECT_EQ(sent.size(), 2);
}

TEST_F(AcpV1, ReplacesTheConnectionQuotaSnapshotInReceiptOrder) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"quota":{}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.quota());
  EXPECT_FALSE(client.quota()->pools);
  EXPECT_EQ(connection.request_quota(), true);
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":3,"method":"quota/status","params":{}})");
  EXPECT_EQ(connection.request_quota(), false);
  EXPECT_EQ(sent.size(), 3);
  EXPECT_TRUE(client.quota()->requesting);

  // An update can arrive before the response. Entries without their required identifiers are dropped.
  ASSERT_TRUE(connection.apply_quota_update(R"({"pools":[
    {"poolId":"plan","label":"Plan usage","state":"exhausted","_meta":{},"meters":[
      {"meterId":"five_hour","usedPercent":100,"window":"PT5H","resetsAt":"2026-10-06T18:00:00Z","status":"exceeded"},
      {"meterId":"","usedPercent":1}]},
    {"label":"No identifier","meters":[]}]})"));
  auto quota = client.quota();
  ASSERT_TRUE(quota && quota->pools && quota->received_at);
  ASSERT_EQ(quota->pools->size(), 1u);
  const auto& plan = quota->pools->front();
  EXPECT_EQ(plan.state, "exhausted");
  ASSERT_EQ(plan.meters.size(), 1u);
  EXPECT_EQ(plan.meters[0].used_percent, 100);
  EXPECT_EQ(plan.meters[0].resets_at, "2026-10-06T18:00:00Z");
  EXPECT_FALSE(plan.meters[0].used);

  // The response replaces the snapshot, and null means the agent did not report a value.
  auto response = connection.decode(R"({"jsonrpc":"2.0","id":3,"result":{"pools":[
    {"poolId":"credits","meters":[{"meterId":"balance","remaining":118.5,"unit":"credits","limit":null}]}]}})");
  ASSERT_TRUE(response.request && response.message);
  EXPECT_EQ(response.request->method, "quota/status");
  connection.apply_quota_response(*response.message);
  quota = client.quota();
  EXPECT_FALSE(quota->requesting);
  ASSERT_EQ(quota->pools->size(), 1u);
  EXPECT_EQ(quota->pools->front().pool_id, "credits");
  EXPECT_EQ(quota->pools->front().meters[0].remaining, 118.5);
  EXPECT_FALSE(quota->pools->front().meters[0].limit);

  // A failed read keeps the previous snapshot visible, and a later snapshot clears the failure.
  ASSERT_EQ(connection.request_quota(), true);
  response =
      connection.decode(R"({"jsonrpc":"2.0","id":4,"error":{"code":-32000,"message":"Authentication required"}})");
  ASSERT_TRUE(response.message);
  connection.apply_quota_response(*response.message);
  quota = client.quota();
  EXPECT_EQ(quota->error, "Sign in to the agent to see account quota.");
  EXPECT_EQ(quota->pools->front().pool_id, "credits");
  EXPECT_FALSE(connection.apply_quota_update(R"({"pools":{}})"));
  EXPECT_FALSE(connection.apply_quota_update(R"({"pools":null})"));
  EXPECT_FALSE(connection.apply_quota_update("{}"));
  ASSERT_TRUE(connection.apply_quota_update(R"({"pools":[]})"));
  quota = client.quota();
  EXPECT_FALSE(quota->error);
  EXPECT_TRUE(quota->pools->empty());
}

TEST_F(AcpV1, SkipsInvalidQuotaItemsAndReadsMalformedOptionalValuesAsUnreported) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"quota":{}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(connection.apply_quota_update(R"({"pools":[
    7,
    {"poolId":"no_meters"},
    {"poolId":42,"meters":[]},
    {"poolId":"plan","label":["Plan"],"state":"exhausted","url":false,"meters":[
      "invalid",
      {"meterId":"five_hour","usedPercent":"42","used":3,"unit":5,"resetsAt":"2026-10-06T18:00:00Z","status":{}},
      {"usedPercent":10},
      {"meterId":"seven_day","window":"P7D"}]},
    {"poolId":"credits","meters":null},
    {"poolId":"extra_usage","meters":[]}]})"));
  const auto quota = client.quota();
  ASSERT_TRUE(quota && quota->pools);
  const auto& pools = *quota->pools;
  ASSERT_EQ(pools.size(), 2u);
  EXPECT_EQ(pools[0].pool_id, "plan");
  EXPECT_FALSE(pools[0].label);
  EXPECT_FALSE(pools[0].url);
  EXPECT_EQ(pools[0].state, "exhausted");
  ASSERT_EQ(pools[0].meters.size(), 2u);
  const auto& meter = pools[0].meters[0];
  EXPECT_EQ(meter.meter_id, "five_hour");
  EXPECT_FALSE(meter.used_percent);
  EXPECT_EQ(meter.used, 3);
  EXPECT_FALSE(meter.unit);
  EXPECT_EQ(meter.resets_at, "2026-10-06T18:00:00Z");
  EXPECT_FALSE(meter.status);
  EXPECT_EQ(pools[0].meters[1].window, "P7D");
  EXPECT_EQ(pools[1].pool_id, "extra_usage");
}

TEST_F(AcpV1, SignsOutAndRetriesSessionCreationAfterSigningIn) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"auth":{"logout":{}}},"authMethods":[
    {"id":"login","name":"Agent","type":"agent"}]})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.can_logout());
  client.logout();
  ASSERT_EQ(client.state(), State::LoggingOut);
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":3,"method":"logout","params":{}})");
  EXPECT_FALSE(client.submit("Wait until logout finishes"));
  reply("{}");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "session");

  ASSERT_TRUE(client.new_session());
  client.receive(R"({"jsonrpc":"2.0","id":4,"error":{"code":-32000,"message":"Sign in"}})");
  ASSERT_EQ(client.state(), State::AuthenticationRequired);
  EXPECT_EQ(client.session_id(), "session");
  client.authenticate("login");
  reply("{}");
  ASSERT_EQ(client.state(), State::CreatingSession);
  EXPECT_EQ(client.session_id(), "session");
  reply(R"({"sessionId":"next"})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_id(), "next");
}

TEST_F(AcpV1, CorrelatesCatalogAndPromptRepliesWhileTheTurnIsRunning) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"list":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.submit("Input"));
  const auto prompt = rpc::parse(sent.back());
  ASSERT_TRUE(prompt && prompt->id);
  ASSERT_TRUE(client.list_sessions(false));
  EXPECT_EQ(client.state(), State::Running);
  reply(R"({"sessions":[{"sessionId":"saved"}]})");
  ASSERT_EQ(client.state(), State::Running);
  const auto page = take_session_page();
  ASSERT_TRUE(page);
  ASSERT_EQ(page->sessions.size(), 1u);
  EXPECT_EQ(page->sessions[0].session_id, "saved");
  EXPECT_TRUE(page->sessions[0].cwd.empty());
  reply_to(*prompt->id, R"({"stopReason":"end_turn"})");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV1, PreservesTheClosedStateAcrossLogoutAndAuthentication) {
  initialize(
      R"({"protocolVersion":1,"agentCapabilities":{"auth":{"logout":{}},"sessionCapabilities":{"close":{},"list":{}}},
    "authMethods":[{"id":"login","name":"Agent"}]})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.close_session());
  reply("{}");
  ASSERT_EQ(client.state(), State::Closed);

  client.logout();
  client.receive(R"({"jsonrpc":"2.0","id":4,"error":{"code":-32603,"message":"Failed"}})");
  EXPECT_EQ(client.state(), State::Closed);
  client.logout();
  reply("{}");
  EXPECT_EQ(client.state(), State::Closed);

  ASSERT_TRUE(client.list_sessions(false));
  client.receive(R"({"jsonrpc":"2.0","id":6,"error":{"code":-32000,"message":"Sign in"}})");
  ASSERT_EQ(client.state(), State::AuthenticationRequired);
  client.authenticate("login");
  reply("{}");
  EXPECT_EQ(client.state(), State::Closed);
  EXPECT_TRUE(client.session_id().empty());
  EXPECT_EQ(sent.size(), 7);
}

TEST_F(AcpV1Resume, PreservesTheOpeningInteractionUntilConnectionFailure) {
  begin_loading();
  const auto load = rpc::parse(sent.back());
  ASSERT_TRUE(load && load->id);
  permission(R"("replay-permission")");
  ASSERT_TRUE(client.permission());

  accepting_sends = false;
  client.reject_open("Replay limit exceeded");
  EXPECT_EQ(client.state(), State::LoadingSession);
  EXPECT_TRUE(client.permission());
  ASSERT_TRUE(connection.reply_failure());
  ASSERT_TRUE(connection.pending(*load->id));
  reply_to(*load->id, "{}");
  EXPECT_TRUE(connection.pending(*load->id));
  client.disconnected(std::string(*connection.reply_failure()));
  EXPECT_FALSE(connection.pending(*load->id));
  EXPECT_FALSE(client.permission());
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_TRUE(client.session_id().empty());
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
  initialize(
      R"({"protocolVersion":1,"agentCapabilities":{"loadSession":false,"sessionCapabilities":{"resume":null}}})");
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
  update(R"({"sessionUpdate":"available_commands_update","availableCommands":[{"name":"ask","description":"Ask"}]})");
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
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true,"sessionCapabilities":{"resume":{}}}})");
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
  const auto& notice = std::get<acp::Notice>(events.front());
  EXPECT_EQ(notice.severity, "warning");
  EXPECT_EQ(notice.title, "Service delayed");
  EXPECT_EQ(notice.description, "Try again soon");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV1Resume, AppliesCompactionChunksAndPatchesToTheSameEntity) {
  begin_loading();
  update(
      R"({"sessionUpdate":"compaction_summary_chunk","compactionId":"first","content":{"type":"text","text":"one"}})");
  update(R"({"sessionUpdate":"compaction_update","compactionId":"second","status":"completed"})");
  update(
      R"({"sessionUpdate":"compaction_summary_chunk","compactionId":"first","content":{"type":"text","text":"two"}})");
  update(R"({"sessionUpdate":"compaction_update","compactionId":"first","status":"failed","error":"failure"})");
  EXPECT_TRUE(client.take_events().empty());
  reply("{}");
  auto events = client.take_events();
  ASSERT_EQ(events.size(), 4);
  acp::Compaction first{"first", "in_progress", {}, {}};
  for (auto& event : events) {
    auto& patch = std::get<acp::Compaction>(event);
    if (patch.compaction_id == first.compaction_id) first.apply(std::move(patch));
  }
  EXPECT_EQ(first.status, "failed");
  EXPECT_EQ(first.summary, (std::vector<std::string>{"one", "two"}));
  EXPECT_EQ(first.error, "failure");

  update(
      R"({"sessionUpdate":"compaction_update","compactionId":"first","status":"completed","summary":[false,{"type":"text","text":"replacement"}],"error":null})");
  events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  first.apply(std::get<acp::Compaction>(std::move(events.front())));
  EXPECT_EQ(first.status, "completed");
  EXPECT_EQ(first.summary, (std::vector<std::string>{"replacement"}));
  ASSERT_TRUE(first.error);
  EXPECT_TRUE(first.error->empty());

  update(R"({"sessionUpdate":"compaction_update","compactionId":"first","status":"completed","summary":null})");
  events = client.take_events();
  ASSERT_EQ(events.size(), 1);
  first.apply(std::get<acp::Compaction>(std::move(events.front())));
  ASSERT_TRUE(first.summary);
  EXPECT_TRUE(first.summary->empty());
}

TEST_F(AcpV1, ReopensAListedSessionThroughResumeAndKeepsTheCurrentSessionOnFailure) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"list":{},"resume":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.list_sessions(true));
  reply(R"({"sessions":[{"sessionId":"past","cwd":"/previous","title":"Past session"}]})");
  const auto page = take_session_page();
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
  permission(R"("auth-replay-permission")");
  ASSERT_TRUE(client.permission());
  update(R"({"sessionUpdate":"user_message_chunk","content":{"type":"text","text":"Incomplete history"}})");
  client.receive(R"({"jsonrpc":"2.0","id":2,"error":{"code":-32000,"message":"Sign in"}})");
  ASSERT_EQ(client.state(), State::AuthenticationRequired);
  EXPECT_FALSE(client.has_pending_work());
  EXPECT_EQ(sent.back(),
            R"({"jsonrpc":"2.0","id":"auth-replay-permission","result":{"outcome":{"outcome":"cancelled"}}})");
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

TEST_F(AcpV1Resume, CancelsReplayInteractionsAfterAnInvalidLoadReply) {
  begin_loading();
  permission("7");
  client.receive(
      R"({"jsonrpc":"2.0","id":"replay-question","method":"elicitation/create","params":{"sessionId":"session","mode":"form","message":"Confirm replay?","requestedSchema":{"type":"object"}}})");
  ASSERT_TRUE(client.permission() && client.form());

  reply(R"({"configOptions":false})");
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_FALSE(client.has_pending_work());
  ASSERT_EQ(sent.size(), 4u);
  EXPECT_EQ(sent[2], R"({"jsonrpc":"2.0","id":7,"result":{"outcome":{"outcome":"cancelled"}}})");
  EXPECT_EQ(sent[3], R"({"jsonrpc":"2.0","id":"replay-question","result":{"action":"cancel"}})");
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
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":3,"method":"session/close","params":{"sessionId":"session"}})");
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
  const auto page = take_session_page();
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
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":3,"method":"session/delete","params":{"sessionId":"past"}})");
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

TEST_F(AcpV1, SetsTitlesDuringATurnAndKeepsThePersistedTitle) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"title":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.can_set_title());
  ASSERT_TRUE(client.submit("Input"));
  const auto prompt = rpc::parse(sent.back());
  ASSERT_TRUE(prompt && prompt->id);
  client.take_events();

  ASSERT_TRUE(client.set_title({"session", "/workspace"}, "  Fix   login  "));
  EXPECT_EQ(
      sent.back(),
      R"({"jsonrpc":"2.0","id":4,"method":"session/set_title","params":{"sessionId":"session","title":"  Fix   login  "}})");
  ASSERT_TRUE(client.set_title({"past", "/workspace"}, "Old work"));
  client.receive(R"({"jsonrpc":"2.0","id":5,"error":{"code":-32002,"message":"Unknown session"}})");
  reply_to(rpc::Id{std::int64_t{4}}, R"({"title":"Fix login"})");
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_EQ(client.session_metadata().title, "Fix login");

  const auto changes = client.take_title_changes();
  ASSERT_EQ(changes.size(), 2u);
  EXPECT_EQ(changes[0].target.session_id, "past");
  EXPECT_EQ(changes[0].title.error(), "Agent error -32002: Unknown session");
  EXPECT_EQ(changes[1].target.session_id, "session");
  EXPECT_EQ(changes[1].title.value(), "Fix login");
  EXPECT_TRUE(client.take_events().empty());

  reply_to(*prompt->id, R"({"stopReason":"end_turn"})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.session_metadata().title, "Fix login");
}

TEST_F(AcpV1, KeepsTheConfirmedTitleWhenATitleChangeFails) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"title":{}}}})");
  reply(R"({"sessionId":"session"})");
  update(R"({"sessionUpdate":"session_info_update","title":"Confirmed"})");
  ASSERT_TRUE(client.set_title({"session", "/workspace"}, "Rejected"));
  client.receive(R"({"jsonrpc":"2.0","id":3,"error":{"code":-32602,"message":"Title must not be empty."}})");
  EXPECT_EQ(client.session_metadata().title, "Confirmed");
  ASSERT_TRUE(client.set_title({"session", "/workspace"}, "Malformed"));
  reply(R"({"name":"Malformed"})");
  EXPECT_EQ(client.session_metadata().title, "Confirmed");
  const auto changes = client.take_title_changes();
  ASSERT_EQ(changes.size(), 2u);
  EXPECT_FALSE(changes[0].title);
  EXPECT_EQ(changes[1].title.error(), "Invalid session/set_title response");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV1, SetsTheTitleOfAnUnloadedSavedSessionFromTheCatalog) {
  client.start_catalog(false);
  reply(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"list":{},"title":{}}}})");
  ASSERT_EQ(client.state(), State::Closed);
  ASSERT_TRUE(client.can_set_title());
  ASSERT_TRUE(client.set_title({"saved", "/workspace"}, "Renamed"));
  EXPECT_EQ(rpc::parse(sent.back())->method, "session/set_title");
  reply(R"({"title":"Renamed"})");
  EXPECT_EQ(client.state(), State::Closed);
  EXPECT_FALSE(client.session_metadata().title);
  const auto changes = client.take_title_changes();
  ASSERT_EQ(changes.size(), 1u);
  EXPECT_EQ(changes[0].target.session_id, "saved");
  EXPECT_EQ(changes[0].title.value(), "Renamed");
}

TEST_F(AcpV1, ReportsPendingTitlesAsUncertainOnDisconnect) {
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"title":{}}}})");
  reply(R"({"sessionId":"session"})");
  ASSERT_TRUE(client.set_title({"session", "/workspace"}, "Lost"));
  client.disconnected("Agent exited");
  EXPECT_FALSE(client.can_set_title());
  EXPECT_FALSE(client.has_pending_titles());
  const auto changes = client.take_title_changes();
  ASSERT_EQ(changes.size(), 1u);
  EXPECT_EQ(changes[0].target.session_id, "session");
  EXPECT_TRUE(changes[0].title.error().contains("may have saved it"));
  reply(R"({"title":"Lost"})");
  EXPECT_FALSE(client.session_metadata().title);
  EXPECT_TRUE(client.take_title_changes().empty());
}

TEST_F(AcpV1, SkipsTitleChangesWithoutTheCapabilityOrATitle) {
  for (const auto* capabilities : {R"({"title":null})", R"({})", R"({"setTitle":{}})"}) {
    SCOPED_TRACE(capabilities);
    acp::AgentConnection unsupported([this](std::string message) {
      sent.push_back(std::move(message));
      return true;
    });
    acp::Session session(unsupported, "/workspace");
    session.start();
    const auto initialize = rpc::parse(sent.back());
    ASSERT_TRUE(initialize && initialize->id);
    session.receive(*glz::write_json(rpc::Response<rpc::Raw>{
        .id = *initialize->id,
        .result = rpc::Raw{R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":)" +
                           std::string(capabilities) + "}}"}}));
    const auto count = sent.size();
    EXPECT_FALSE(session.can_set_title());
    EXPECT_FALSE(session.set_title({"session", "/workspace"}, "Title"));
    EXPECT_EQ(sent.size(), count);
  }
  initialize(R"({"protocolVersion":1,"agentCapabilities":{"sessionCapabilities":{"title":{}}}})");
  reply(R"({"sessionId":"session"})");
  const auto count = sent.size();
  EXPECT_FALSE(client.set_title({"session", "/workspace"}, ""));
  EXPECT_FALSE(client.set_title({"", "/workspace"}, "Title"));
  EXPECT_EQ(sent.size(), count);
}

TEST_F(AcpV1, HandsPendingTitlesToAnotherSessionAndRenamesTheOpeningTarget) {
  client.start_catalog(false);
  reply(R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true,"sessionCapabilities":{"title":{}}}})");
  ASSERT_TRUE(client.set_title({"saved", "/saved"}, "Renamed"));
  EXPECT_TRUE(client.has_pending_title("saved"));
  EXPECT_FALSE(client.has_pending_title("other"));

  acp::Session opening(connection, "/saved");
  opening.prepare_reopen(connection, acp::SessionInfo{"saved", "/saved", "Listed", {}}, AgentCommand{});
  opening.adopt_pending_titles(client.take_pending_titles());
  EXPECT_FALSE(client.has_pending_titles());
  ASSERT_TRUE(opening.has_pending_title("saved"));
  const auto request = rpc::parse(sent.back());
  ASSERT_TRUE(request && request->id);
  opening.receive(
      *glz::write_json(rpc::Response<rpc::Raw>{.id = *request->id, .result = rpc::Raw{R"({"title":"Renamed"})"}}));
  EXPECT_FALSE(opening.has_pending_titles());
  ASSERT_TRUE(opening.load_target());
  EXPECT_EQ(opening.load_target()->title, "Renamed");
  const auto changes = opening.take_title_changes();
  ASSERT_EQ(changes.size(), 1u);
  EXPECT_EQ(changes[0].target.cwd, "/saved");
  EXPECT_TRUE(client.take_title_changes().empty());
}

}  // namespace
}  // namespace mitten
