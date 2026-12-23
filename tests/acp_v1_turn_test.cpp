#include "acp_v1_fixture.hpp"

namespace mitten {
namespace {

using acp::Message;
using acp::ToolCall;
using test::AcpV1;
using test::State;

TEST_F(AcpV1, TimesDispatchedTurnsUntilTheySettle) {
  ready();
  EXPECT_FALSE(client.turn_timing());
  accepting_sends = false;
  EXPECT_FALSE(client.submit("Rejected before dispatch"));
  EXPECT_FALSE(client.turn_timing());
  accepting_sends = true;

  ASSERT_TRUE(client.submit("Permission wait"));
  const auto prompt = rpc::parse(sent.back());
  ASSERT_TRUE(prompt && prompt->id);
  ASSERT_TRUE(client.turn_timing());
  const auto start = client.turn_timing()->started_at;
  permission(R"("wait")");
  ASSERT_TRUE(client.permission());
  EXPECT_EQ(client.turn_timing()->started_at, start);
  EXPECT_FALSE(client.turn_timing()->finished_at);
  client.choose_permission(0);
  EXPECT_FALSE(client.turn_timing()->finished_at);
  reply_to(*prompt->id, R"({"stopReason":"end_turn"})");
  const auto finished = client.turn_timing()->finished_at;
  ASSERT_TRUE(finished);
  EXPECT_GE(*finished, start);

  ASSERT_TRUE(client.submit("Cancel"));
  EXPECT_GE(client.turn_timing()->started_at, *finished);
  const auto cancelled = rpc::parse(sent.back());
  ASSERT_TRUE(cancelled && cancelled->id);
  client.cancel();
  EXPECT_FALSE(client.turn_timing()->finished_at);
  reply_to(*cancelled->id, R"({"stopReason":"cancelled"})");
  EXPECT_TRUE(client.turn_timing()->finished_at);

  ASSERT_TRUE(client.submit("Disconnect"));
  client.disconnected("Agent quit");
  EXPECT_TRUE(client.turn_timing()->finished_at);
}

class AcpV1TurnConfig : public AcpV1 {
protected:
  void SetUp() override {
    initialize();
    reply(options(false));
    ASSERT_TRUE(client.submit("Work"));
    prompt = last_id();
  }

  static std::string options(bool verbose) {
    return std::string(R"({"sessionId":"session","configOptions":[)") +
           R"({"id":"verbose","name":"Verbose","type":"boolean","currentValue":)" + (verbose ? "true" : "false") + "}]}";
  }

  rpc::Id last_id() const { return *rpc::parse(sent.back())->id; }

  rpc::Id change(bool verbose) {
    EXPECT_TRUE(client.set_config("verbose", verbose));
    return last_id();
  }

  void fail(const rpc::Id& id, int code, std::string text) {
    client.receive(*glz::write_json(rpc::ErrorResponse{.id = id, .error = {code, std::move(text)}}));
  }

  bool verbose() const { return client.config_options().at(0).current == acp::ConfigValue{true}; }

  rpc::Id prompt;
};

TEST_F(AcpV1TurnConfig, AppliesAConfirmedChangeBeforeThePromptSettles) {
  const auto id = change(true);
  EXPECT_FALSE(verbose());
  const auto requests = sent.size();
  EXPECT_FALSE(client.set_config("verbose", true));
  EXPECT_EQ(sent.size(), requests);

  update(R"({"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Still working"}})");
  permission(R"("review")");
  reply_to(id, options(true));
  EXPECT_TRUE(verbose());
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_TRUE(client.permission());
  EXPECT_FALSE(client.turn_timing()->finished_at);
  ASSERT_TRUE(client.choose_permission(0));
  reply_to(prompt, R"({"stopReason":"end_turn"})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.completed_turns(), 1);
}

TEST_F(AcpV1TurnConfig, HoldsTheIdleSessionUntilAnOutlivingChangeSettles) {
  const auto id = change(true);
  ASSERT_TRUE(client.cancel());
  EXPECT_EQ(client.state(), State::Cancelling);
  reply_to(prompt, R"({"stopReason":"cancelled"})");
  EXPECT_EQ(client.state(), State::SettingConfig);
  EXPECT_FALSE(client.can_submit());
  EXPECT_TRUE(client.has_pending_work());
  reply_to(id, options(true));
  EXPECT_TRUE(verbose());
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.status(), "Ready · cancelled");
  EXPECT_TRUE(client.can_submit());
}

TEST_F(AcpV1TurnConfig, KeepsTheTurnAndConfirmedValueAfterARejection) {
  // An authentication error for a side request must not end the turn either.
  for (const int code : {-32602, -32000}) {
    client.take_events();
    fail(change(true), code, "Rejected");
    EXPECT_EQ(client.state(), State::Running);
    EXPECT_FALSE(verbose());
    const auto events = client.take_events();
    ASSERT_EQ(events.size(), 1u);
    EXPECT_TRUE(std::get<Message>(events.front()).text.contains("Rejected"));
  }
  const auto other = R"({"id":"other","name":"Other","type":"boolean","currentValue":true})";
  for (const std::string invalid : {R"({})", R"({"id":"verbose","name":"Verbose","type":"boolean","currentValue":"on"})",
                                    R"({"id":"mode","name":"Mode","type":"select","currentValue":"ask"})"}) {
    client.take_events();
    reply_to(change(true), R"({"configOptions":[)" + std::string(other) + "," + invalid + "]}");
    EXPECT_EQ(client.state(), State::Running);
    ASSERT_EQ(client.config_options().size(), 1u);
    EXPECT_EQ(client.config_options()[0].id, "verbose");
    EXPECT_FALSE(verbose());
    EXPECT_EQ(client.take_events().size(), 1u);
  }
  // The agent may have applied a failed change, so the displayed value can be requested again.
  reply_to(change(false), R"({"configOptions":[{"id":"future","name":"Future","type":"future","currentValue":{}},)"
                          R"({"id":"verbose","name":"Verbose","type":"boolean","currentValue":false}]})");
  const auto requests = sent.size();
  EXPECT_TRUE(client.set_config("verbose", false));
  EXPECT_EQ(sent.size(), requests);
  reply_to(prompt, R"({"stopReason":"end_turn"})");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV1TurnConfig, KeepsAChangeQuestionWhileTheTurnIsCancelled) {
  const auto id = change(true);
  ASSERT_TRUE(client.cancel());
  client.receive(R"({"jsonrpc":"2.0","id":"q","method":"elicitation/create","params":{"requestId":)" +
                 std::to_string(std::get<std::int64_t>(id)) +
                 R"(,"mode":"form","message":"Confirm?","requestedSchema":{"type":"object"}}})");
  EXPECT_TRUE(client.form());
  reply_to(prompt, R"({"stopReason":"cancelled"})");
  EXPECT_TRUE(client.form());
  reply_to(id, options(true));
  EXPECT_FALSE(client.form());
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV1TurnConfig, DropsAPendingChangeOnDisconnect) {
  change(true);
  client.disconnected("Agent quit");
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_FALSE(client.has_pending_config());
  EXPECT_FALSE(client.can_set_config());
  EXPECT_FALSE(verbose());
}

TEST_F(AcpV1, RejectsOversizedEncodedPromptsBeforeSending) {
  ready();
  client.take_events();
  const auto sent_before = sent.size();
  EXPECT_FALSE(client.submit(std::string(StdioTransport::MAX_FRAME_BYTES / 2, '"')));
  EXPECT_EQ(sent.size(), sent_before);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 1u);
  EXPECT_TRUE(std::get<Message>(events.front()).text.contains("8 MiB"));
  EXPECT_TRUE(client.submit("Short prompt"));
}

TEST_F(AcpV1, PublishesTranscriptEventsAndSettlesPermissionState) {
  ready();
  ASSERT_TRUE(client.submit("Input"));
  const auto prompt = rpc::parse(sent.back());
  ASSERT_TRUE(prompt && prompt->id);
  update(R"({"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"First "}})");
  update(R"({"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"reply"}})");
  permission(R"("approval")");
  ASSERT_TRUE(client.permission());
  ASSERT_TRUE(client.permission()->tool());
  EXPECT_EQ(client.permission()->tool()->tool_call_id, "tool");
  client.choose_permission(0);
  const auto answer = rpc::parse(sent.back());
  ASSERT_TRUE(answer && answer->id);
  EXPECT_EQ(*answer->id, rpc::Id{std::string("approval")});
  reply_to(*prompt->id, R"({"stopReason":"end_turn"})");

  acp::TranscriptContent transcript;
  drain_transcript_events(transcript);
  const auto& entries = transcript.entries();
  ASSERT_EQ(entries.size(), 4);
  EXPECT_EQ(std::get<Message>(entries[0]).text, "Input");
  EXPECT_EQ(std::get<Message>(entries[1]).text, "First reply");
  const auto& history = std::get<acp::InteractionEntry>(entries[3]);
  ASSERT_TRUE(history.response && history.response->option);
  EXPECT_EQ(history.response->option->option_id, "allow");
  EXPECT_EQ(client.permission(), nullptr);
  EXPECT_EQ(client.status(), "Ready");
}

TEST_F(AcpV1, IgnoresAStalePromptResponseWhileTheNextTurnIsPending) {
  ready();
  ASSERT_TRUE(client.submit("First prompt"));
  const auto first = rpc::parse(sent.back());
  ASSERT_TRUE(first && first->id);
  reply(R"({"stopReason":"end_turn"})");
  ASSERT_TRUE(client.submit("Second prompt"));
  permission(R"("second-turn")");
  const auto sequence = client.permission_sequence();
  ASSERT_TRUE(sequence);
  const auto sent_count = sent.size();

  reply_to(*first->id, R"({"stopReason":"end_turn"})");
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_EQ(client.permission_sequence(), sequence);
  EXPECT_EQ(sent.size(), sent_count);

  reply(R"({"stopReason":"end_turn"})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_EQ(client.permission(), nullptr);
  ASSERT_EQ(sent.size(), sent_count + 1);
  const auto answer = rpc::parse(sent.back());
  ASSERT_TRUE(answer && answer->id);
  EXPECT_EQ(*answer->id, rpc::Id{std::string("second-turn")});
  EXPECT_TRUE(answer->result.str.contains(R"("outcome":"cancelled")"));
}

TEST_F(AcpV1, FailedFormCancellationPreservesInteractionsUntilDisconnect) {
  ready();
  ASSERT_TRUE(client.submit("Prompt"));
  permission("42");
  client.receive(R"({"jsonrpc":"2.0","id":"form","method":"elicitation/create","params":)"
                 R"({"mode":"form","message":"Confirm","sessionId":"session","requestedSchema":)"
                 R"({"type":"object","properties":{"confirm":{"type":"boolean"}}}}})");
  ASSERT_NE(client.form(), nullptr);
  ASSERT_NE(client.permission(), nullptr);
  client.take_events();
  accepting_sends = false;

  reply(R"({"stopReason":"end_turn"})");
  ASSERT_TRUE(connection.reply_failure());
  EXPECT_EQ(client.state(), State::Running);
  EXPECT_NE(client.form(), nullptr);
  EXPECT_NE(client.permission(), nullptr);
  client.disconnected(std::string(*connection.reply_failure()));
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_EQ(client.form(), nullptr);
  EXPECT_EQ(client.permission(), nullptr);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 3);
  EXPECT_EQ(std::get<acp::InteractionResolved>(events[0]).outcome,
            acp::InteractionResolved::Outcome::Interrupted);
  EXPECT_EQ(std::get<acp::InteractionResolved>(events[1]).outcome,
            acp::InteractionResolved::Outcome::Interrupted);
  EXPECT_EQ(std::get<Message>(events.back()).text, "The agent transport is closed.");
  EXPECT_TRUE(client.unanswered_prompts().empty());

  reply(R"({"stopReason":"end_turn"})");
  EXPECT_EQ(client.state(), State::Failed);
  EXPECT_TRUE(client.take_events().empty());
}

TEST_F(AcpV1, RejectedTurnCancelPreservesTheRunningTurnAndPermission) {
  ready();
  ASSERT_TRUE(client.submit("Prompt"));
  const auto prompt = rpc::parse(sent.back());
  ASSERT_TRUE(prompt && prompt->id);
  permission("42");

  accepting_sends = false;
  const auto result = client.cancel();
  ASSERT_FALSE(result);
  EXPECT_TRUE(result.error().contains("transport is closed"));
  EXPECT_FALSE(connection.reply_failure());
  EXPECT_EQ(client.state(), State::Running);
  ASSERT_TRUE(client.permission());
  EXPECT_TRUE(connection.pending(*prompt->id));

  accepting_sends = true;
  reply_to(*prompt->id, R"({"stopReason":"end_turn"})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_FALSE(client.permission());
}

TEST_F(AcpV1, RejectsAnOversizedReplyWithoutClearingTheForm) {
  ready();
  client.receive(R"({"jsonrpc":"2.0","id":"form","method":"elicitation/create","params":)"
                 R"({"mode":"form","message":"Respond","sessionId":"session","requestedSchema":)"
                 R"({"type":"object","properties":{"text":{"type":"string"}}}}})");
  ASSERT_TRUE(client.elicitation());
  const auto sequence = client.elicitation()->sequence;
  const auto sent_count = sent.size();
  const auto rejected = client.answer_elicitation(
      sequence, acp::FormAction::Accept, acp::FormValues{{"text", std::string(StdioTransport::MAX_FRAME_BYTES, 'x')}});

  ASSERT_FALSE(rejected);
  EXPECT_TRUE(rejected.error().contains("8 MiB transport limit"));
  EXPECT_TRUE(connection.reply_failure());
  ASSERT_TRUE(client.elicitation());
  EXPECT_EQ(client.elicitation()->sequence, sequence);
  EXPECT_EQ(sent.size(), sent_count);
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
      acp::Content{.type = "resource_link", .text = {}, .uri = "file:///workspace/a", .name = "a"},
      acp::Content{.type = "image", .text = {}, .uri = {}, .mime_type = "image/png", .data = "YQ=="},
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
  EXPECT_EQ(client.form()->fields[2].initial, acp::FormValue{false});
  const auto count = sent.size();
  EXPECT_FALSE(client.answer_form(acp::FormAction::Accept));
  EXPECT_FALSE(client.answer_form(acp::FormAction::Accept,
                                  {{"strategy", std::string("unknown")}, {"tags", std::vector<std::string>{"a"}}}));
  EXPECT_FALSE(client.answer_form(acp::FormAction::Accept,
                                  {{"strategy", std::string("safe")}, {"tags", std::vector<std::string>{"a", "a"}}}));
  EXPECT_EQ(sent.size(), count);
  ASSERT_TRUE(client.answer_form(acp::FormAction::Accept, {{"copies", std::int64_t{2}},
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
  const auto empty = acp::read_form_schema(R"({"required":null})");
  ASSERT_TRUE(empty);
  EXPECT_TRUE(empty->empty());
  EXPECT_FALSE(acp::read_form_schema(R"({"required":["missing"]})"));
  EXPECT_FALSE(acp::read_form_schema(R"({"properties":{"items":{"type":"array",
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
  EXPECT_FALSE(client.answer_form(acp::FormAction::Accept, {{"id", std::int64_t{9007199254740992LL}}}));
  EXPECT_FALSE(acp::read_form_value(field.type, "9223372036854775808"));
  EXPECT_FALSE(acp::read_form_value(field.type, "1.25"));
  const auto value = acp::read_form_value(field.type, "9223372036854775807");
  ASSERT_TRUE(value);
  ASSERT_TRUE(client.answer_form(acp::FormAction::Accept, {{"id", *value}}));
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
  ASSERT_TRUE(client.answer_form(acp::FormAction::Decline));
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":44,"result":{"action":"decline"}})");
  EXPECT_EQ(client.form(), nullptr);
  client.receive(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"session"}})");
  EXPECT_EQ(client.state(), State::Ready);
  EXPECT_TRUE(client.take_events().empty());
}

TEST_F(AcpV1, RecordsAnswersOnlyAfterValidationAndQueueAcceptance) {
  using acp::InteractionResolved;
  using acp::InteractionStarted;
  ready();
  const auto question = R"({"jsonrpc":"2.0","id":51,"method":"elicitation/create","params":{
    "mode":"form","sessionId":"session","message":"Supply values","requestedSchema":{"type":"object","properties":{
      "description":{"type":"string","title":"Description"},
      "login":{"type":"string","writeOnly":true}},"required":["description"]}}})";
  client.receive(question);
  client.receive(question);
  const auto pending = client.take_events();
  ASSERT_EQ(pending.size(), 1);
  const auto& request = std::get<InteractionStarted>(pending.front());
  const auto id = request.id;
  EXPECT_EQ(request.field_labels, (std::vector<std::string>{"Description", "login"}));
  EXPECT_FALSE(client.answer_form(acp::FormAction::Accept, {}));
  EXPECT_TRUE(client.take_events().empty());

  const acp::FormValues values{{"description", "Visible answer"}, {"login", "Fixture secret"}};
  ASSERT_TRUE(client.answer_form(acp::FormAction::Accept, values));
  ASSERT_NE(sent.back().find("Fixture secret"), std::string::npos);
  const auto accepted = client.take_events();
  ASSERT_EQ(accepted.size(), 1);
  const auto& answer = std::get<InteractionResolved>(accepted.front());
  EXPECT_EQ(answer.id, id);
  EXPECT_EQ(answer.outcome, InteractionResolved::Outcome::Answered);
  ASSERT_EQ(answer.fields.size(), 2);
  EXPECT_EQ(answer.fields[0].field, 0);
  EXPECT_EQ(answer.fields[0].value, acp::FormValue{std::string{"Visible answer"}});
  EXPECT_EQ(answer.fields[1].field, 1);
  EXPECT_FALSE(answer.fields[1].value);

  client.receive(question);
  const auto replacement = client.take_events();
  ASSERT_EQ(replacement.size(), 1);
  const auto replacement_id = std::get<InteractionStarted>(replacement.front()).id;
  EXPECT_NE(replacement_id, id);
  accepting_sends = false;
  EXPECT_FALSE(client.answer_form(acp::FormAction::Accept, values));
  EXPECT_TRUE(client.take_events().empty());
  client.disconnected("Fixture disconnected");
  const auto interrupted = client.take_events();
  ASSERT_EQ(interrupted.size(), 2);
  const auto& failed = std::get<InteractionResolved>(interrupted.front());
  EXPECT_EQ(failed.id, replacement_id);
  EXPECT_EQ(failed.outcome, InteractionResolved::Outcome::Interrupted);
  EXPECT_TRUE(failed.fields.empty());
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

TEST_F(AcpV1, QueuesUrlElicitationsWithFormsAndTracksCompletionAfterConsent) {
  ready();
  client.receive(R"({"jsonrpc":"2.0","id":51,"method":"elicitation/create","params":{
    "mode":"url","sessionId":"session","message":"Connect the test account",
    "elicitationId":"login","url":"https://login.example.test:8443/oauth?state=one"}})");
  client.receive(R"({"jsonrpc":"2.0","id":52,"method":"elicitation/create","params":{
    "mode":"form","sessionId":"session","message":"Continue?",
    "requestedSchema":{"type":"object","properties":{}}}})");
  const auto opened = client.take_events();
  ASSERT_EQ(opened.size(), 2);
  EXPECT_EQ(std::get<std::string>(std::get<acp::InteractionStarted>(opened.front()).context), "login.example.test");
  ASSERT_TRUE(client.url_elicitation());
  EXPECT_EQ(client.url_elicitation()->host, "login.example.test");
  EXPECT_EQ(client.url_elicitation()->url, "https://login.example.test:8443/oauth?state=one");
  EXPECT_FALSE(client.form());
  EXPECT_FALSE(client.answer_form(acp::FormAction::Accept));

  const auto complete = R"({"jsonrpc":"2.0","method":"elicitation/complete","params":{"elicitationId":"login"}})";
  client.receive(complete);
  EXPECT_TRUE(client.take_events().empty());
  ASSERT_TRUE(client.answer_url(acp::FormAction::Accept));
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":51,"result":{"action":"accept"}})");
  EXPECT_TRUE(client.form());
  EXPECT_FALSE(client.url_elicitation());

  client.receive(complete);
  client.receive(complete);
  const auto events = client.take_events();
  ASSERT_EQ(events.size(), 2);
  EXPECT_EQ(std::get<acp::InteractionResolved>(events.front()).outcome,
            acp::InteractionResolved::Outcome::OpenApproved);
  EXPECT_TRUE(std::get<Message>(events.back()).text.contains("browser interaction completed"));
}

TEST_F(AcpV1, RejectsUnsafeBrowserDestinationsAndDuplicateElicitationIds) {
  ready();
  const auto request = [&](int id, std::string_view url) {
    client.receive(R"({"jsonrpc":"2.0","id":)" + std::to_string(id) +
                   R"(,"method":"elicitation/create","params":{"mode":"url","sessionId":"session",)"
                   R"("message":"Open link","elicitationId":"one","url":")" +
                   std::string(url) + R"("}})");
  };
  for (const auto url :
       {"file:///etc/hosts", "https://safe.example@other.example/", "https://%65xample.test", "https://example.test:/",
        "https://example.test:65536/", "https:///path", "https://one two/"}) {
    request(51, url);
    const auto reply = rpc::parse(sent.back());
    ASSERT_TRUE(reply && reply->error);
    EXPECT_EQ(reply->error->code, -32602);
    EXPECT_FALSE(client.url_elicitation());
  }
  request(51, "http://[::1]:8000/auth");
  ASSERT_TRUE(client.url_elicitation());
  EXPECT_EQ(client.url_elicitation()->host, "[::1]");
  request(52, "https://example.test/");
  const auto reply = rpc::parse(sent.back());
  ASSERT_TRUE(reply && reply->error);
  EXPECT_EQ(reply->error->code, -32602);
  ASSERT_TRUE(client.answer_url(acp::FormAction::Decline));
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":51,"result":{"action":"decline"}})");
}

TEST_F(AcpV1, CancelsARequestScopedUrlWhenTheOriginatingRequestEnds) {
  initialize();
  client.receive(R"({"jsonrpc":"2.0","id":51,"method":"elicitation/create","params":{
    "mode":"url","requestId":2,"message":"Sign in","elicitationId":"login","url":"https://login.example.test/"}})");
  ASSERT_TRUE(client.url_elicitation());
  client.receive(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"session"}})");
  EXPECT_FALSE(client.url_elicitation());
  EXPECT_EQ(sent.back(), R"({"jsonrpc":"2.0","id":51,"result":{"action":"cancel"}})");
  EXPECT_EQ(client.state(), State::Ready);
}

TEST_F(AcpV1, RepliesWithExplicitSelectionAndPreservesPermissionIdType) {
  ready();
  ASSERT_TRUE(client.submit("Prompt"));
  update(
      R"({"sessionUpdate":"tool_call","toolCallId":"tool","title":"Read a file","kind":"read","rawInput":{"path":"file"}})");
  permission(R"("first")");
  permission("12");
  ASSERT_NE(client.permission(), nullptr);
  const auto* tool = client.permission()->tool();
  ASSERT_TRUE(tool && tool->raw_input);
  EXPECT_EQ(tool->title, "Read a file");
  EXPECT_EQ(tool->raw_input->str, R"({"path":"file"})");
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
  ASSERT_EQ(cancelled.size(), 3);
  EXPECT_EQ(std::get<ToolCall>(cancelled[0]).status, "cancelled");
  EXPECT_EQ(std::get<acp::InteractionResolved>(cancelled[1]).outcome,
            acp::InteractionResolved::Outcome::Cancelled);
  EXPECT_EQ(std::get<acp::InteractionResolved>(cancelled[2]).outcome,
            acp::InteractionResolved::Outcome::Cancelled);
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
