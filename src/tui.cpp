#include "tui.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <ftxui/component/app.hpp>
#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <map>
#include <ranges>
#include <utility>

#include "acp_v1.hpp"
#include "line_diff.hpp"
#include "prompt_attachment.hpp"
#include "prompt_snippet.hpp"
#include "stdio_transport.hpp"

namespace mitten {
namespace {

using namespace ftxui;
using acp_v1::ElicitationForm;
using acp_v1::FormAction;
using acp_v1::FormField;
using acp_v1::FormValue;
using acp_v1::Message;
using acp_v1::ToolCall;
using State = acp_v1::Client::State;

const Color ACCENT = Color::CyanLight;
const Color MUTED = Color::GrayLight;
const Color ATTENTION = Color::YellowLight;

struct CommandSuggestion {
  std::string_view name;
  std::string_view description;
  bool accepts_argument = false;
};

constexpr std::array LOCAL_COMMANDS{
    CommandSuggestion{"help", "Show keybindings and slash commands"},
    CommandSuggestion{"status", "Show connection and session details"},
    CommandSuggestion{"sessions", "Browse saved sessions"},
    CommandSuggestion{"restart-agent", "Restart the agent and reopen the session", true},
    CommandSuggestion{"new-session", "Start a new conversation in the current directory"},
    CommandSuggestion{"close-session", "Close the current session and keep its history"},
    CommandSuggestion{"config", "Change model, mode and session settings"},
    CommandSuggestion{"tools", "Inspect tool calls, output and diffs"},
    CommandSuggestion{"plan", "Show the agent's execution plan"},
    CommandSuggestion{"snippet", "Insert a saved prompt snippet", true},
    CommandSuggestion{"attach", "Attach a file to the next prompt", true},
    CommandSuggestion{"detach", "Clear attachments from the next prompt"},
    CommandSuggestion{"cancel", "Cancel the current turn"},
    CommandSuggestion{"auth", "List sign-in methods or authenticate with auth ID", true},
    CommandSuggestion{"quit", "Exit mitten and stop the agent"},
};

constexpr std::string_view KEY_HELP =
    "Enter sends · C-o inserts a newline\n"
    "C-a/C-e move to line ends · C-b/C-f move the cursor · M-b/M-f move by word\n"
    "C-p/C-n move by line · C-d/C-h delete · C-k cuts to the end of the line · C-y pastes\n"
    "M-v and C-v scroll by page · mouse wheel scrolls by line · M-> follows new output\n"
    "M-x opens local commands · Tab completes a command · C-g or C-c cancels · C-x C-c exits";

std::string display_text(std::string_view input, bool multiline = true) {
  std::string output;
  for (const unsigned char byte : input) {
    if (byte == '\n') {
      output += multiline ? '\n' : ' ';
    } else if (byte == '\t') {
      output += "    ";
    } else if (byte >= 32 && byte != 127) {
      output += static_cast<char>(byte);
    }
  }
  return output;
}

std::string fit_tail(std::string text, int width) {
  if (width <= 0) {
    return {};
  }
  if (string_width(text) <= width) {
    return text;
  }

  const auto glyphs = Utf8ToGlyphs(text);
  auto first = glyphs.size();
  int remaining = width - 1;
  while (first > 0) {
    const int glyph_width = string_width(glyphs[first - 1]);
    if (glyph_width > remaining) {
      break;
    }
    remaining -= glyph_width;
    --first;
  }

  std::string shortened = "…";
  for (const auto& glyph : glyphs | std::views::drop(first)) {
    shortened += glyph;
  }
  return shortened;
}

struct Row {
  std::string text;
  Color color = Color::Default;
  bool bold = false;
};

void wrap(std::vector<Row>& rows, std::string_view value, int width, Color color = Color::Default, bool bold = false,
          std::string_view prefix = {}) {
  const auto clean = display_text(value);
  const int prefix_width = string_width(prefix);
  const int indent_width = width >= prefix_width + 2 ? prefix_width : 0;
  const std::string indent(indent_width, ' ');
  std::string line(prefix);
  int columns = prefix_width;
  for (const auto part : std::views::split(clean, '\n')) {
    const auto line_text = std::string_view(part);
    for (const auto& glyph : Utf8ToGlyphs(line_text)) {
      const int glyph_width = string_width(glyph);
      if (columns > indent_width && columns + glyph_width > width) {
        rows.push_back({std::exchange(line, indent), color, bold});
        columns = indent_width;
      }
      line += glyph;
      columns += glyph_width;
    }
    rows.push_back({std::exchange(line, indent), color, bold});
    columns = indent_width;
  }
}

void describe_diff(std::vector<Row>& rows, std::string_view before, std::string_view after, int width) {
  const auto diff = line_diff(before, after);
  const auto mark_unterminated = [&](std::string_view text) {
    if (!text.empty() && !text.ends_with('\n')) {
      wrap(rows, "\\ No newline at end of file", width, MUTED);
    }
  };
  if (!diff) {
    wrap(rows, "Before", width, ATTENTION, true);
    wrap(rows, before, width);
    mark_unterminated(before);
    wrap(rows, "After", width, ACCENT, true);
    wrap(rows, after, width);
    mark_unterminated(after);
    return;
  }
  for (const auto& [kind, line] : *diff) {
    auto text = line;
    if (text.ends_with('\n')) text.remove_suffix(1);
    switch (kind) {
      case DiffLine::Kind::Context:
        wrap(rows, "  " + std::string(text), width, MUTED);
        break;
      case DiffLine::Kind::Removed:
        wrap(rows, "- " + std::string(text), width, Color::RedLight);
        break;
      case DiffLine::Kind::Added:
        wrap(rows, "+ " + std::string(text), width, Color::GreenLight);
        break;
    }
    mark_unterminated(line);
  }
}

void describe_tool(std::vector<Row>& rows, const ToolCall& tool, int width) {
  if (tool.kind) {
    wrap(rows, "Kind  " + *tool.kind, width, MUTED);
  }
  if (tool.locations) {
    for (const auto& location : *tool.locations) {
      const auto suffix = location.line ? ":" + std::to_string(*location.line) : "";
      wrap(rows, location.path + suffix, width);
    }
  }
  if (tool.raw_input) {
    wrap(rows, tool.raw_input->str, width);
  }
  if (tool.raw_output) {
    wrap(rows, "Output", width, MUTED, true);
    const auto text = rpc::read<std::string>(tool.raw_output->str);
    wrap(rows, text ? *text : tool.raw_output->str, width);
  }
  if (tool.content) {
    for (const auto& item : *tool.content) {
      if (item.path) {
        wrap(rows, *item.path, width);
      }
      if (item.content && item.content->text) {
        wrap(rows, *item.content->text, width);
      }
      if (item.type == "diff" && item.new_text) {
        const std::string_view before = item.old_text ? *item.old_text : std::string_view{};
        describe_diff(rows, before, *item.new_text, width);
      }
    }
  }
}

int last_page(std::size_t rows, int height) { return std::max(0, static_cast<int>(rows) - height); }

Element render_rows(const std::vector<Row>& rows, int top, int height, int highlight_start = -1,
                    int highlight_end = -1) {
  Elements lines;
  for (int index = top; index < static_cast<int>(rows.size()) && index < top + height; ++index) {
    const auto& row = rows[index];
    auto element = text(row.text) | color(row.color);
    if (row.bold) {
      element = element | bold;
    }
    if (index >= highlight_start && index < highlight_end) {
      element = element | inverted;
    }
    lines.push_back(std::move(element));
  }
  if (top + height >= static_cast<int>(rows.size())) {
    lines.push_back(filler());
  }
  return vbox(std::move(lines)) | size(HEIGHT, EQUAL, height);
}

int move_selection(const Event& event, int selected, int count, int page_size) {
  if (event == Event::ArrowUp || event == Event::CtrlP) --selected;
  if (event == Event::ArrowDown || event == Event::CtrlN) ++selected;
  if (event == Event::PageUp) selected -= page_size;
  if (event == Event::PageDown) selected += page_size;
  return std::clamp(selected, 0, count - 1);
}

Element render_menu(const std::vector<Row>& rows, int height, int selected, int selection_height = 1) {
  const int top = std::clamp(selected + selection_height - height, 0, last_page(rows.size(), height));
  return render_rows(rows, top, height, selected, selected < 0 ? -1 : selected + selection_height);
}

std::string form_value_label(const FormField& field, const FormValue& value) {
  const auto choice_label = [&](const std::string& item) {
    const auto found = std::ranges::find(field.choices, item, &acp_v1::FormChoice::value);
    return found == field.choices.end() ? item : found->title;
  };
  if (const auto* text = std::get_if<std::string>(&value)) return choice_label(*text);
  if (const auto* integer = std::get_if<std::int64_t>(&value)) return std::to_string(*integer);
  if (const auto* number = std::get_if<double>(&value)) return std::format("{}", *number);
  if (const auto* boolean = std::get_if<bool>(&value)) return *boolean ? "Yes" : "No";
  std::string result;
  for (const auto& choice : std::get<std::vector<std::string>>(value)) {
    if (!result.empty()) result += ", ";
    result += choice_label(choice);
  }
  return result.empty() ? "None" : result;
}

class Transcript {
public:
  void add(acp_v1::Event event) {
    if (auto* update = std::get_if<acp_v1::Compaction>(&event)) {
      const auto [entry, inserted] = compactions_.try_emplace(update->compaction_id, entries_.size());
      if (inserted) {
        entries_.emplace_back(acp_v1::Compaction{update->compaction_id, "in_progress", {}, {}});
      }
      std::get<acp_v1::Compaction>(entries_[entry->second]).apply(std::move(*update));
      invalidate(entry->second);
      return;
    }
    if (auto* tool = std::get_if<ToolCall>(&event)) {
      const auto [entry, inserted] = tools_.try_emplace(tool->tool_call_id, entries_.size());
      if (!inserted) {
        entries_[entry->second] = std::move(event);
        invalidate(entry->second);
        return;
      }
    } else if (const auto* message = std::get_if<Message>(&event); message && message->append && !entries_.empty()) {
      auto* previous = std::get_if<Message>(&entries_.back());
      if (previous && previous->role == message->role && previous->id == message->id) {
        previous->text += message->text;
        invalidate(entries_.size() - 1);
        return;
      }
    }
    entries_.push_back(std::move(event));
  }

  void scroll(int lines) {
    const int bottom = last_page(rows_.size(), height_);
    const int next = std::clamp(top_.value_or(bottom) + lines, 0, bottom);
    top_ = next < bottom ? std::optional{next} : std::nullopt;
  }

  void follow() { top_.reset(); }
  bool following() const { return !top_; }

  std::vector<const ToolCall*> tools() const {
    std::vector<const ToolCall*> result;
    for (const auto& event : entries_) {
      if (const auto* tool = std::get_if<ToolCall>(&event)) result.push_back(tool);
    }
    return result;
  }

  Element render(int width, int height) {
    height_ = height;
    if (width != width_) {
      width_ = width;
      invalidate(0);
    }
    for (auto index = row_offsets_.size(); index < entries_.size(); ++index) {
      row_offsets_.push_back(rows_.size());
      if (index != 0) {
        rows_.push_back({});
      }
      if (const auto* message = std::get_if<Message>(&entries_[index])) {
        render_message(*message, width);
      } else if (const auto* tool = std::get_if<ToolCall>(&entries_[index])) {
        const auto status = tool->status.value_or("pending");
        wrap(rows_, "Tool · " + status + " · " + tool->title.value_or(tool->tool_call_id), width, ATTENTION, true);
      } else if (const auto* notice = std::get_if<acp_v1::Notice>(&entries_[index])) {
        const bool error = notice->severity == "error";
        const bool warning = notice->severity == "warning";
        const auto prefix = error ? "Error · " : warning ? "Warning · " : "Notice · ";
        wrap(rows_, prefix + notice->title, width, error ? Color::RedLight : warning ? ATTENTION : ACCENT, true);
        if (notice->description) wrap(rows_, *notice->description, width);
      } else {
        const auto& compaction = std::get<acp_v1::Compaction>(entries_[index]);
        auto status = compaction.status == "in_progress" ? "in progress" : compaction.status;
        wrap(rows_, "Context compaction · " + status, width, MUTED, true);
        if (compaction.summary) {
          for (const auto& block : *compaction.summary) wrap(rows_, block, width);
        }
        if (compaction.error && !compaction.error->empty()) wrap(rows_, *compaction.error, width, ATTENTION);
      }
    }

    const int bottom = last_page(rows_.size(), height);
    if (top_ && *top_ >= bottom) {
      follow();
    }
    return render_rows(rows_, top_.value_or(bottom), height);
  }

private:
  void invalidate(std::size_t index) {
    if (index < row_offsets_.size()) {
      rows_.resize(row_offsets_[index]);
      row_offsets_.resize(index);
    }
  }

  void render_message(const Message& message, int width) {
    std::string_view prefix;
    switch (message.role) {
      case Message::Role::User:
        prefix = "> ";
        break;
      case Message::Role::Agent:
        prefix = "* ";
        break;
      case Message::Role::Thought:
        wrap(rows_, "Thinking", width, MUTED, true);
        break;
      case Message::Role::System:
        wrap(rows_, "mitten", width, ATTENTION, true);
        break;
    }
    wrap(rows_, message.text, width, message.role == Message::Role::Thought ? MUTED : Color::Default, false, prefix);
  }

  std::vector<acp_v1::Event> entries_;
  std::map<std::string, std::size_t, std::less<>> tools_;
  std::map<std::string, std::size_t, std::less<>> compactions_;
  std::vector<Row> rows_;
  std::vector<std::size_t> row_offsets_;
  std::optional<int> top_;
  int width_ = 0;
  int height_ = 0;
};

class Tui {
public:
  Tui(AgentCommand command, LoadAgentCommand load_command, std::string cwd, std::string resume_id)
      : load_command_(std::move(load_command)),
        command_name_(command.argv.front()),
        transport_(std::in_place, AgentCommand{std::move(command.argv), std::move(command.env)},
                   [this] { screen_.PostEvent(Event::Custom); }),
        client_(make_client(std::move(cwd), resume_id, std::move(command.mcp_servers))),
        restart_session_(resume_id.empty() ? std::nullopt : std::optional{std::move(resume_id)}) {
    screen_.ForceHandleCtrlC(false);
    auto options = InputOption::Default();
    options.cursor_position = &cursor_;
    input_ = Input(&draft_, "Type a prompt", options);
    options.cursor_position = &palette_cursor_;
    options.multiline = false;
    palette_input_ = Input(&palette_query_, "Local command", options);
  }

  int run() {
    client_.start();
    auto component = Renderer(input_, [this] { return render(); });
    screen_.Loop(CatchEvent(component, [this](Event event) { return handle(std::move(event)); }));
    client_.cancel();
    return client_.state() == State::Failed ? 1 : 0;
  }

private:
  struct SessionBrowser {
    bool all = false;
    bool waiting = true;
    bool confirm_delete = false;
    bool deleting = false;
    std::vector<acp_v1::SessionInfo> entries;
    std::optional<std::string> next_cursor;
    int selected = 0;
  };

  struct ConfigBrowser {
    std::vector<acp_v1::ConfigOption> options;
    std::optional<int> option;
    int selected = 0;
  };

  struct ToolBrowser {
    int selected = 0;
    bool details = false;
    int top = 0;
    int bottom = 0;
  };

  struct FormEditor {
    explicit FormEditor(const ElicitationForm& form) {
      auto options = InputOption::Default();
      options.cursor_position = &cursor;
      input = Input(&text, "Enter a value", options);
      for (const auto& field : form.fields) {
        if (field.initial) values.emplace(field.name, *field.initial);
      }
    }

    FormEditor(FormEditor&&) = delete;

    enum class Mode { Review, Text, Choices };
    Mode mode = Mode::Review;
    acp_v1::FormValues values;
    int selected = 0;
    int choice = 0;
    std::vector<std::string> checked;
    std::string error;
    std::string text;
    int cursor = 0;
    Component input;
  };

  struct SnippetEditor {
    explicit SnippetEditor(PromptSnippet prompt) : snippet(std::move(prompt)), form(snippet.form) {}

    PromptSnippet snippet;
    FormEditor form;
  };

  acp_v1::Client make_client(std::string cwd, std::string session_id, std::vector<McpServer> servers) {
    return {std::move(cwd), [this](std::string frame) { return transport_->send(std::move(frame)); },
            std::move(session_id), std::move(servers)};
  }

  void restart_agent(std::string_view argument) {
    if (!argument.empty() && argument != "new") {
      say("Use M-x restart-agent to reopen the session, or M-x restart-agent new to start a new one.");
      return;
    }
    const auto state = client_.state();
    if (state != State::Ready && state != State::Closed && state != State::Failed &&
        state != State::AuthenticationRequired) {
      say("Wait until the agent is idle to restart it.");
      return;
    }
    if (state == State::Ready && argument.empty() && !client_.can_reopen_sessions()) {
      say("This agent does not support reopening sessions. Use M-x restart-agent new to start a new conversation.");
      return;
    }
    auto command = load_command_();
    if (!command) {
      say("Could not reload the agent preset: " + command.error());
      return;
    }

    auto cwd = std::string(client_.cwd());
    if (argument == "new") {
      restart_session_.emplace();
    } else if (!restart_session_) {
      restart_session_.emplace(client_.session_id());
    }
    command_name_ = command->argv.front();
    transport_.emplace(AgentCommand{std::move(command->argv), std::move(command->env)},
                       [this] { screen_.PostEvent(Event::Custom); });
    client_ = make_client(std::move(cwd), *restart_session_, std::move(command->mcp_servers));
    permission_sequence_.reset();
    permission_choice_.reset();
    permission_top_ = 0;
    reveal_choice_ = false;
    form_sequence_.reset();
    form_editor_.reset();
    client_.start();
  }

  void update() {
    auto batch = transport_->drain();
    for (const auto& message : batch.messages) {
      client_.receive(message);
    }
    if (!batch.disconnect_reason.empty()) {
      client_.disconnected(std::move(batch.disconnect_reason));
    }
    const auto session_id = client_.session_id();
    const bool restarted = restart_session_ && !session_id.empty();
    const bool started_fresh = restarted && restart_session_->empty();
    if (restarted) restart_session_.reset();
    if (!restart_session_ && (started_fresh || active_session_ != session_id)) {
      active_session_ = session_id;
      transcript_ = Transcript{};
      tool_browser_.reset();
      attachments_.clear();
    } else if (restarted && client_.replays_session_history()) {
      transcript_ = Transcript{};
    }
    const auto deleted = client_.take_deleted_session();
    if (session_browser_ && session_browser_->deleting && client_.state() != State::DeletingSession) {
      if (deleted) {
        auto& browser = *session_browser_;
        std::erase_if(browser.entries, [&](const auto& entry) { return entry.session_id == *deleted; });
        browser.selected = std::clamp(browser.selected, 0, std::max(0, static_cast<int>(browser.entries.size()) - 1));
        browser.deleting = false;
      } else {
        session_browser_.reset();
      }
    }
    auto page = client_.take_session_page();
    if (session_browser_ && session_browser_->waiting && client_.state() != State::ListingSessions) {
      if (page) {
        auto& browser = *session_browser_;
        for (auto& entry : page->sessions) {
          if (std::ranges::find(browser.entries, entry.session_id, &acp_v1::SessionInfo::session_id) ==
              browser.entries.end()) {
            browser.entries.push_back(std::move(entry));
          }
        }
        browser.next_cursor = std::move(page->next_cursor);
        browser.waiting = false;
      } else {
        session_browser_.reset();
      }
    }
    for (auto& event : client_.take_events()) {
      transcript_.add(std::move(event));
    }
    const auto sequence = client_.permission_sequence();
    if (sequence != permission_sequence_) {
      permission_sequence_ = sequence;
      permission_choice_.reset();
      permission_top_ = 0;
      reveal_choice_ = false;
    }
    const auto form_sequence = client_.form_sequence();
    if (form_sequence != form_sequence_) {
      form_sequence_ = form_sequence;
      if (const auto* form = client_.form()) {
        form_editor_.emplace(*form);
      } else {
        form_editor_.reset();
      }
    }
  }

  void say(std::string text) {
    transcript_.add(Message{Message::Role::System, std::move(text)});
    transcript_.follow();
  }

  std::vector<CommandSuggestion> agent_suggestions() const {
    std::vector<CommandSuggestion> matches;
    if (!draft_.starts_with('/') || draft_.find_first_of(" \t\n") != std::string::npos) {
      return matches;
    }
    const auto prefix = std::string_view(draft_).substr(1);
    for (const auto& command : client_.commands()) {
      if (!command.name.empty() && command.name.starts_with(prefix)) {
        matches.push_back({command.name, command.description, command.input.has_value()});
      }
    }
    return matches;
  }

  void show_help() {
    std::string help{KEY_HELP};
    help += "\n\nLocal commands (M-x)";
    for (const auto& command : LOCAL_COMMANDS) {
      help += "\n" + std::string(command.name) + "  " + std::string(command.description);
    }
    if (!client_.commands().empty()) {
      help += "\n\nAgent commands";
      for (const auto& command : client_.commands()) {
        help += "\n/" + command.name;
        if (command.input) {
          help += " " + command.input->hint;
        }
        help += "  " + command.description;
      }
    }
    say(std::move(help));
  }

  void attach(std::string_view file) {
    if (client_.state() != State::Ready) {
      say("Wait until the agent is ready to attach a file.");
      return;
    }
    const std::filesystem::path path(file);
    auto attachment = prepare_attachment(client_.cwd(), path, client_.supports_images());
    if (!attachment) {
      say(attachment.error());
      return;
    }
    if (attachment->data) {
      constexpr std::size_t MAX_QUEUED_IMAGE_DATA = 6 * 1024 * 1024;
      auto bytes = attachment->data->size();
      for (const auto& queued : attachments_) {
        if (queued.data) bytes += queued.data->size();
      }
      if (bytes > MAX_QUEUED_IMAGE_DATA) {
        say("Too much image data for one prompt. Send or detach the queued images first.");
        return;
      }
    }
    attachments_.push_back(std::move(*attachment));
    say("Queued " + path.filename().string());
  }

  void run_local_command(std::string_view command, std::string_view argument) {
    if (command == "quit") {
      screen_.Exit();
    } else if (command == "help") {
      show_help();
    } else if (command == "status") {
      const auto& metadata = client_.session_metadata();
      std::string session;
      if (!client_.session_id().empty()) session = "\nSession  " + std::string(client_.session_id());
      if (metadata.title && !metadata.title->empty()) session += "\nTitle  " + display_text(*metadata.title, false);
      if (metadata.updated_at && !metadata.updated_at->empty()) {
        session += "\nUpdated  " + display_text(*metadata.updated_at, false);
      }
      say("ACP v1 · " + agent_name() + "\n" + std::string(client_.status()) +
          session + "\n" + context_label(true));
    } else if (command == "restart-agent") {
      restart_agent(argument.substr(0, argument.find_last_not_of(" \t") + 1));
    } else if (command == "new-session") {
      client_.new_session();
    } else if (command == "close-session") {
      client_.close_session();
    } else if (command == "sessions") {
      if (client_.list_sessions(false)) {
        session_browser_.emplace();
      }
    } else if (command == "config") {
      if (client_.state() != State::Ready) {
        say("Wait until the agent is ready to change settings.");
      } else if (client_.config_options().empty()) {
        say("The agent did not provide session settings.");
      } else {
        config_browser_ = ConfigBrowser{client_.config_options(), {}};
      }
    } else if (command == "tools") {
      if (transcript_.tools().empty()) {
        say("No tool calls in this conversation.");
      } else {
        tool_browser_.emplace();
      }
    } else if (command == "plan") {
      std::string plan;
      for (const auto& entry : client_.plan()) {
        if (!plan.empty()) plan += '\n';
        plan += "[" + entry.status + "] " + entry.content;
      }
      say(plan.empty() ? "The agent has not reported a plan." : std::move(plan));
    } else if (command == "attach") {
      if (argument.empty()) {
        say("Use M-x attach PATH to attach a file to the next prompt.");
      } else {
        attach(argument);
      }
    } else if (command == "detach") {
      attachments_.clear();
    } else if (command == "cancel") {
      client_.cancel();
    } else if (command == "auth") {
      if (!argument.empty()) {
        client_.authenticate(argument.substr(0, argument.find_last_not_of(" \t") + 1));
        return;
      }
      std::string text = "Sign in with the agent before starting mitten.";
      for (const auto& method : client_.auth_methods()) {
        if (!method.type || *method.type == "agent") {
          text += "\nM-x auth " + method.id + "  " + method.name;
        }
      }
      say(std::move(text));
    }
  }

  void submit() {
    const bool empty_prompt = draft_.find_first_not_of(" \r\n\t") == std::string::npos;
    if ((empty_prompt && attachments_.empty()) || !client_.submit(empty_prompt ? "" : draft_, attachments_)) {
      return;
    }
    attachments_.clear();
    transcript_.follow();
    draft_.clear();
    cursor_ = 0;
  }

  void insert_draft(std::string_view text) {
    draft_.insert(static_cast<std::size_t>(cursor_), text);
    cursor_ += static_cast<int>(text.size());
  }

  void open_snippet(const std::filesystem::path& path) {
    auto snippet = load_prompt_snippet(path);
    if (!snippet) {
      say(snippet.error());
    } else if (snippet->form.fields.empty()) {
      insert_draft(snippet->text);
    } else {
      snippet_editor_.emplace(std::move(*snippet));
    }
  }

  std::optional<std::string_view> snippet_prefix() const {
    const auto separator = palette_query_.find_first_of(" \t");
    const std::string_view query(palette_query_);
    if (separator == std::string::npos || query.substr(0, separator) != "snippet") return std::nullopt;
    return query.substr(separator + 1);
  }

  std::vector<CommandSuggestion> local_suggestions() {
    if (const auto prefix = snippet_prefix()) {
      if (!snippet_files_) {
        snippet_files_ = agent_config_directory().and_then(
            [](const auto& directory) { return list_prompt_snippets(directory / "prompts"); });
      }
      std::vector<CommandSuggestion> matches;
      if (*snippet_files_) {
        const auto& files = snippet_files_->value();
        for (auto it = files.lower_bound(*prefix); it != files.end() && it->first.starts_with(*prefix); ++it) {
          matches.push_back({it->first, {}});
        }
      }
      return matches;
    }

    const auto separator = palette_query_.find_first_of(" \t");
    const auto name = std::string_view(palette_query_).substr(0, separator);
    const bool has_argument = palette_query_.find_first_not_of(" \t", separator) != std::string::npos;
    std::vector<CommandSuggestion> matches;
    for (const auto& entry : LOCAL_COMMANDS) {
      if (separator == std::string::npos ? entry.name.starts_with(name)
                                        : entry.name == name && (!has_argument || entry.accepts_argument)) {
        matches.push_back(entry);
      }
    }
    return matches;
  }

  void handle_palette(Event event) {
    if (event == Event::Escape || event == Event::CtrlG || event == Event::CtrlC || event == Event::AltX) {
      palette_open_ = false;
      return;
    }
    const bool selecting =
        event == Event::ArrowUp || event == Event::CtrlP || event == Event::ArrowDown || event == Event::CtrlN;
    if (selecting || event == Event::Tab || event == Event::Return) {
      const auto matches = local_suggestions();
      if (matches.empty()) return;
      if (selecting) {
        palette_selected_ = move_selection(event, palette_selected_, static_cast<int>(matches.size()), 1);
      } else {
        const auto& match = matches[palette_selected_];
        const auto separator = palette_query_.find_first_of(" \t");
        if (snippet_prefix()) {
          if (event == Event::Tab) {
            palette_query_ = "snippet " + std::string(match.name);
            palette_cursor_ = static_cast<int>(palette_query_.size());
            palette_selected_ = 0;
          } else {
            palette_open_ = false;
            open_snippet(snippet_files_->value().find(match.name)->second);
          }
        } else if (separator == std::string::npos && (event == Event::Tab || match.name == "snippet")) {
          palette_query_ = match.name;
          if (match.accepts_argument) palette_query_ += ' ';
          palette_cursor_ = static_cast<int>(palette_query_.size());
          palette_selected_ = 0;
        } else if (event == Event::Return) {
          const auto start = palette_query_.find_first_not_of(" \t", separator);
          const auto argument = std::string_view(palette_query_).substr(std::min(start, palette_query_.size()));
          palette_open_ = false;
          run_local_command(match.name, argument);
        }
      }
      return;
    }

    const auto previous = palette_query_;
    if (event == Event::CtrlH) event = Event::Backspace;
    if (event == Event::CtrlD) event = Event::Delete;
    palette_input_->OnEvent(event);
    if (palette_query_ != previous) palette_selected_ = 0;
  }

  void move_choice(int step) {
    const auto* request = client_.permission();
    if (request) {
      const int size = static_cast<int>(request->options.size());
      const int current = permission_choice_.value_or(step > 0 ? -1 : size);
      permission_choice_ = std::clamp(current + step, 0, size - 1);
      reveal_choice_ = true;
    }
  }

  void handle_sessions(const Event& event) {
    auto& browser = *session_browser_;
    if (browser.confirm_delete) {
      if (event == Event::Character('y')) {
        browser.confirm_delete = false;
        browser.deleting = client_.delete_session(browser.entries[browser.selected].session_id);
      } else if (event == Event::Escape || event == Event::CtrlG || event == Event::CtrlC ||
                 event == Event::Character('n')) {
        browser.confirm_delete = false;
      }
      return;
    }
    if (event == Event::Escape || event == Event::CtrlG || event == Event::CtrlC) {
      session_browser_.reset();
      return;
    }
    if (browser.waiting || browser.deleting) {
      return;
    }
    if (event == Event::Tab) {
      const bool all = !browser.all;
      if (client_.list_sessions(all)) {
        session_browser_.emplace();
        session_browser_->all = all;
      }
      return;
    }
    if (event == Event::Character('n') && browser.next_cursor) {
      browser.waiting = client_.list_sessions(browser.all, browser.next_cursor);
      return;
    }
    if (browser.entries.empty()) {
      return;
    }
    browser.selected = move_selection(event, browser.selected, static_cast<int>(browser.entries.size()),
                                      std::max(1, pane_height_ / 2));
    if (event == Event::Return) {
      client_.load_session(browser.entries[browser.selected]);
      session_browser_.reset();
    } else if (client_.can_delete_sessions() && (event == Event::Character('d') || event == Event::Delete)) {
      browser.confirm_delete = true;
    }
  }

  void handle_config(const Event& event) {
    auto& browser = *config_browser_;
    if (event == Event::CtrlG || event == Event::CtrlC || (event == Event::Escape && !browser.option)) {
      config_browser_.reset();
      return;
    }
    if (event == Event::Escape) {
      browser.selected = *browser.option;
      browser.option.reset();
      return;
    }
    const auto* option = browser.option ? &browser.options[*browser.option] : nullptr;
    const auto count = option ? option->choices.size() : browser.options.size();
    browser.selected = move_selection(event, browser.selected, static_cast<int>(count), std::max(1, pane_height_ - 1));
    if (event != Event::Return) {
      return;
    }
    if (option) {
      client_.set_config(option->id, option->choices[browser.selected].value);
      config_browser_.reset();
      return;
    }
    browser.option = browser.selected;
    const auto& selected = browser.options[browser.selected];
    const auto current = std::ranges::find(selected.choices, selected.current, &acp_v1::ConfigChoice::value);
    browser.selected = current == selected.choices.end() ? 0 : static_cast<int>(current - selected.choices.begin());
  }

  void handle_tools(const Event& event, int scroll) {
    auto& browser = *tool_browser_;
    if (event == Event::Escape) {
      if (browser.details) {
        browser.details = false;
      } else {
        tool_browser_.reset();
      }
    } else if (browser.details) {
      browser.top = std::clamp(browser.top + scroll, 0, browser.bottom);
    } else {
      const auto count = static_cast<int>(transcript_.tools().size());
      browser.selected = move_selection(event, browser.selected, count, std::max(1, pane_height_ - 1));
      if (event == Event::Return) {
        browser.details = true;
        browser.top = 0;
      }
    }
  }

  void store_form_value(FormEditor& editor, const FormField& field, FormValue value) {
    if (!acp_v1::valid_form_value(field, value)) {
      editor.error = "Check the value for " + field.title;
      return;
    }
    editor.values.insert_or_assign(field.name, std::move(value));
    editor.mode = FormEditor::Mode::Review;
    editor.error.clear();
  }

  void handle_form_edit(const Event& event, FormEditor& editor, const FormField& field) {
    if (editor.mode == FormEditor::Mode::Text) {
      if (event != Event::Return) {
        editor.input->OnEvent(event);
      } else if (field.type == FormField::Type::Text) {
        store_form_value(editor, field, editor.text);
      } else if (const auto number = acp_v1::read_form_value(field.type, editor.text)) {
        store_form_value(editor, field, *number);
      } else {
        editor.error = field.type == FormField::Type::Integer ? "Enter a 64-bit integer" : "Enter a number";
      }
      return;
    }

    editor.choice =
        move_selection(event, editor.choice, static_cast<int>(field.choices.size()), std::max(1, pane_height_ - 3));
    const auto& choice = field.choices[editor.choice];
    if (field.type == FormField::Type::Select && event == Event::Return) {
      store_form_value(editor, field, choice.value);
    } else if (field.type == FormField::Type::MultiSelect) {
      if (event == Event::Character(' ')) {
        if (std::erase(editor.checked, choice.value) == 0) editor.checked.push_back(choice.value);
      } else if (event == Event::Return) {
        store_form_value(editor, field, editor.checked);
      }
    }
  }

  FormEditor* active_form_editor() {
    if (form_editor_) return &*form_editor_;
    return snippet_editor_ ? &snippet_editor_->form : nullptr;
  }

  const ElicitationForm& active_form() const {
    return form_editor_ ? *client_.form() : snippet_editor_->snippet.form;
  }

  void finish_form(FormEditor& editor, FormAction action) {
    if (form_editor_) {
      if (const auto result = client_.answer_form(action, editor.values); !result) editor.error = result.error();
      return;
    }
    if (action == FormAction::Accept) {
      const auto expanded = expand_prompt_snippet(snippet_editor_->snippet, editor.values);
      if (!expanded) {
        editor.error = expanded.error();
        return;
      }
      insert_draft(*expanded);
    }
    snippet_editor_.reset();
  }

  void handle_form(const Event& event, FormEditor& editor) {
    const auto& fields = active_form().fields;
    if (event == Event::CtrlG || event == Event::CtrlC ||
        (event == Event::Escape && editor.mode == FormEditor::Mode::Review)) {
      finish_form(editor, FormAction::Cancel);
      return;
    }
    if (event == Event::Escape) {
      editor.mode = FormEditor::Mode::Review;
      editor.error.clear();
      return;
    }
    if (editor.mode != FormEditor::Mode::Review) {
      handle_form_edit(event, editor, fields[editor.selected]);
      return;
    }
    const auto field_count = static_cast<int>(fields.size());
    editor.selected = move_selection(event, editor.selected, field_count + 2, std::max(1, pane_height_ - 3));
    if (editor.selected >= field_count) {
      if (event == Event::Return) {
        const auto action = editor.selected == field_count ? FormAction::Accept : FormAction::Decline;
        finish_form(editor, action);
      }
      return;
    }
    const auto& field = fields[editor.selected];
    if (event == Event::Backspace || event == Event::Delete) {
      editor.values.erase(field.name);
      editor.error.clear();
      return;
    }
    if (event != Event::Return) {
      return;
    }
    editor.error.clear();
    const auto current = editor.values.find(field.name);
    if (field.type == FormField::Type::Boolean) {
      store_form_value(editor, field, current == editor.values.end() || !std::get<bool>(current->second));
    } else if (!field.choices.empty()) {
      editor.mode = FormEditor::Mode::Choices;
      editor.choice = 0;
      editor.checked.clear();
      if (current != editor.values.end()) {
        if (const auto* selected = std::get_if<std::string>(&current->second)) {
          const auto choice = std::ranges::find(field.choices, *selected, &acp_v1::FormChoice::value);
          if (choice != field.choices.end()) editor.choice = static_cast<int>(choice - field.choices.begin());
        } else {
          editor.checked = std::get<std::vector<std::string>>(current->second);
        }
      }
    } else {
      editor.mode = FormEditor::Mode::Text;
      editor.text = current == editor.values.end() ? "" : form_value_label(field, current->second);
      editor.cursor = static_cast<int>(editor.text.size());
    }
  }

  bool handle(Event event) {
    update();
    if (event == Event::Custom) {
      return true;
    }
    if (event == Event::CtrlX) {
      ctrl_x_ = true;
      return true;
    }
    if (std::exchange(ctrl_x_, false) && event == Event::CtrlC) {
      screen_.Exit();
      return true;
    }
    if (auto* editor = active_form_editor(); editor && !client_.permission()) {
      handle_form(event, *editor);
      return true;
    }
    if (session_browser_) {
      handle_sessions(event);
      return true;
    }
    if (config_browser_) {
      handle_config(event);
      return true;
    }
    if (!client_.permission() && !tool_browser_) {
      if (palette_open_) {
        handle_palette(event);
        return true;
      }
      if (event == Event::AltX) {
        palette_query_.clear();
        palette_cursor_ = 0;
        palette_selected_ = 0;
        snippet_files_.reset();
        palette_open_ = true;
        return true;
      }
    }
    if (event == Event::CtrlG || event == Event::CtrlC) {
      client_.cancel();
      return true;
    }

    int scroll = 0;
    if (event == Event::PageUp || event == Event::AltV) scroll = -std::max(1, pane_height_ - 1);
    if (event == Event::PageDown || event == Event::CtrlV) scroll = std::max(1, pane_height_ - 1);
    if (event.is_mouse() && event.mouse().button == Mouse::WheelUp) scroll = -3;
    if (event.is_mouse() && event.mouse().button == Mouse::WheelDown) scroll = 3;
    if (scroll != 0) {
      if (client_.permission()) {
        permission_top_ = std::clamp(permission_top_ + scroll, 0, permission_bottom_);
      } else if (tool_browser_) {
        handle_tools(event, scroll);
      } else {
        transcript_.scroll(scroll);
      }
      return true;
    }

    if (client_.permission()) {
      if (event == Event::ArrowUp || event == Event::CtrlP) move_choice(-1);
      if (event == Event::ArrowDown || event == Event::CtrlN || event == Event::Tab) move_choice(1);
      if (event == Event::Return && permission_choice_) {
        client_.choose_permission(static_cast<std::size_t>(*permission_choice_));
        permission_choice_.reset();
        permission_top_ = 0;
      }
      return true;
    }
    if (tool_browser_) {
      handle_tools(event, 0);
      return true;
    }

    if (event == Event::Special("\x1b>")) {
      transcript_.follow();
      return true;
    }
    if (event == Event::Return) {
      submit();
      return true;
    }
    if (event == Event::Tab) {
      const auto matches = agent_suggestions();
      if (!matches.empty()) {
        const auto& first = matches.front();
        draft_ = "/" + std::string(first.name);
        if (first.accepts_argument) {
          draft_ += ' ';
        }
        cursor_ = static_cast<int>(draft_.size());
      }
      return true;
    }

    if (event == Event::CtrlO) {
      draft_.insert(static_cast<std::size_t>(cursor_++), 1, '\n');
      return true;
    }
    if (event == Event::CtrlA || event == Event::CtrlE || event == Event::CtrlK) {
      const auto position = static_cast<std::size_t>(cursor_);
      const auto newline = draft_.find('\n', position);
      const auto end = std::min(draft_.size(), newline);
      if (event == Event::CtrlA) {
        const auto previous = position == 0 ? std::string::npos : draft_.rfind('\n', position - 1);
        cursor_ = previous == std::string::npos ? 0 : static_cast<int>(previous + 1);
      } else if (event == Event::CtrlE) {
        cursor_ = static_cast<int>(end);
      } else {
        const auto length = end == position && newline != std::string::npos ? 1 : end - position;
        kill_buffer_ = draft_.substr(position, length);
        draft_.erase(position, length);
      }
      return true;
    }
    if (event == Event::CtrlY) {
      insert_draft(kill_buffer_);
      return true;
    }
    if (event == Event::CtrlB) return input_->OnEvent(Event::ArrowLeft);
    if (event == Event::CtrlF) return input_->OnEvent(Event::ArrowRight);
    if (event == Event::CtrlP) return input_->OnEvent(Event::ArrowUp);
    if (event == Event::CtrlN) return input_->OnEvent(Event::ArrowDown);
    if (event == Event::AltB) return input_->OnEvent(Event::ArrowLeftCtrl);
    if (event == Event::AltF) return input_->OnEvent(Event::ArrowRightCtrl);
    if (event == Event::CtrlH) return input_->OnEvent(Event::Backspace);
    if (event == Event::CtrlD) return input_->OnEvent(Event::Delete);
    return false;
  }

  std::string agent_name() const { return client_.agent().empty() ? command_name_ : std::string(client_.agent()); }

  std::string context_label(bool detailed = false) const {
    const auto& usage = client_.context_usage();
    if (!usage) {
      return detailed ? "Context usage unavailable" : "Ctx —";
    }
    const auto rate = 100.0 * static_cast<double>(usage->used) / static_cast<double>(usage->size);
    if (detailed) {
      return std::format("Context {:.0f}% ({}/{} tokens)", rate, usage->used, usage->size);
    }
    return std::format("Ctx {:.0f}%", rate);
  }

  std::string plan_summary() const {
    const auto& plan = client_.plan();
    if (plan.empty() || (client_.state() != State::Running && client_.state() != State::Cancelling)) {
      return {};
    }
    const auto done = std::ranges::count(plan, "completed", &acp_v1::PlanEntry::status);
    const auto current = std::ranges::find(plan, "in_progress", &acp_v1::PlanEntry::status);
    return std::format("Plan {}/{}{}", done, plan.size(),
                       current == plan.end() ? "" : "  " + display_text(current->content, false));
  }

  Element render_header(int width, bool attention) const {
    const auto context = "  " + context_label();
    const int status_space = width - string_width(context) - 2;
    const auto status = fit_tail(display_text(client_.status(), false), status_space);
    const int available = std::max(0, status_space - string_width(status));
    auto cwd = display_text(client_.cwd(), false);
    const int agent_width = available - 2 - std::min(string_width(cwd), available / 2);
    const auto agent = fit_tail(display_text(agent_name(), false), agent_width);
    const auto agent_label = agent.empty() ? std::string{} : agent + "  ";
    cwd = fit_tail(std::move(cwd), available - string_width(agent_label));

    return hbox({text(cwd) | bold | color(ACCENT) | flex, text("  " + agent_label),
                 text(status) | color(attention ? ATTENTION : ACCENT) | bold, text(context) | color(MUTED)});
  }

  Element render_permission(const acp_v1::PermissionRequest& request, int width) {
    std::vector<Row> rows;
    wrap(rows, "Permission request", width, ATTENTION, true);
    wrap(rows, request.tool_call.title.value_or(request.tool_call.tool_call_id), width);
    describe_tool(rows, request.tool_call, width);
    rows.push_back({});

    int start = -1;
    int end = -1;
    for (auto index = 0; index < static_cast<int>(request.options.size()); ++index) {
      const auto& option = request.options[index];
      const int first = static_cast<int>(rows.size());
      wrap(rows, "  " + option.name + " [" + option.kind + "]", width);
      if (permission_choice_ == index) {
        start = first;
        end = static_cast<int>(rows.size());
      }
    }

    permission_bottom_ = last_page(rows.size(), pane_height_);
    if (std::exchange(reveal_choice_, false) && start >= 0) {
      if (start < permission_top_ || end - start > pane_height_) {
        permission_top_ = start;
      } else if (end > permission_top_ + pane_height_) {
        permission_top_ = end - pane_height_;
      }
    }
    permission_top_ = std::clamp(permission_top_, 0, permission_bottom_);
    return render_rows(rows, permission_top_, pane_height_, start, end);
  }

  Element render_sessions(int width) const {
    const auto& browser = *session_browser_;
    std::vector<Row> rows;
    if (browser.confirm_delete) {
      const auto& target = browser.entries[browser.selected];
      wrap(rows, "Remove this session from the session list?", width, ATTENTION, true);
      if (target.title) wrap(rows, *target.title, width);
      wrap(rows, "Session  " + target.session_id, width);
      wrap(rows, target.cwd, width, MUTED);
      return render_menu(rows, pane_height_, -1);
    }
    rows.push_back({browser.all ? "Sessions · all directories" : "Sessions · current directory", ACCENT, true});
    if (browser.entries.empty()) {
      rows.push_back({browser.waiting ? "Loading sessions…" : "No sessions found", MUTED});
    }
    const auto& metadata = client_.session_metadata();
    for (const auto& entry : browser.entries) {
      const bool active = entry.session_id == client_.session_id();
      const auto& title = active && metadata.title ? metadata.title : entry.title;
      const auto& timestamp = active && metadata.updated_at ? metadata.updated_at : entry.updated_at;
      rows.push_back({display_text(title && !title->empty() ? *title : entry.session_id, false)});
      auto details = display_text(entry.cwd, false);
      if (timestamp && !timestamp->empty()) details += "  " + display_text(*timestamp, false);
      rows.push_back({fit_tail(std::move(details), width), MUTED});
    }
    const int selected = browser.entries.empty() ? -1 : 1 + browser.selected * 2;
    return render_menu(rows, pane_height_, selected, 2);
  }

  Element render_config() const {
    const auto& browser = *config_browser_;
    std::vector<Row> rows;
    if (browser.option) {
      const auto& option = browser.options[*browser.option];
      rows.push_back({display_text(option.name, false), ACCENT, true});
      for (const auto& choice : option.choices) {
        auto name = display_text(choice.name, false);
        if (choice.value == option.current) name += " (current)";
        if (choice.description) name += "  " + display_text(*choice.description, false);
        rows.push_back({std::move(name)});
      }
    } else {
      rows.push_back({"Session settings", ACCENT, true});
      for (const auto& option : browser.options) {
        auto line = display_text(option.name, false);
        const auto selected = std::ranges::find(option.choices, option.current, &acp_v1::ConfigChoice::value);
        if (selected != option.choices.end()) line += "  " + display_text(selected->name, false);
        rows.push_back({std::move(line)});
      }
    }
    return render_menu(rows, pane_height_, browser.selected + 1);
  }

  Element render_tools(int width) {
    auto& browser = *tool_browser_;
    const auto tools = transcript_.tools();
    std::vector<Row> rows;
    if (!browser.details) {
      rows.push_back({"Tool calls", ACCENT, true});
      for (const auto* tool : tools) {
        rows.push_back(
            {display_text(tool->status.value_or("pending") + "  " + tool->title.value_or(tool->tool_call_id), false)});
      }
      return render_menu(rows, pane_height_, browser.selected + 1);
    }
    const auto& tool = *tools[browser.selected];
    wrap(rows, tool.title.value_or(tool.tool_call_id), width, ACCENT, true);
    wrap(rows, tool.status.value_or("pending"), width, MUTED);
    describe_tool(rows, tool, width);
    browser.bottom = last_page(rows.size(), pane_height_);
    browser.top = std::clamp(browser.top, 0, browser.bottom);
    return render_rows(rows, browser.top, pane_height_);
  }

  Element render_form(int width, const FormEditor& editor) {
    const auto& form = active_form();
    const bool snippet = !form_editor_;
    std::vector<Row> rows;
    wrap(rows, snippet ? "Prompt snippet" : "Question from " + agent_name(), width, ACCENT, true);
    wrap(rows, form.message, width);
    int selection = static_cast<int>(rows.size());
    const bool editing_text = editor.mode == FormEditor::Mode::Text;
    if (editor.mode == FormEditor::Mode::Review) {
      selection += editor.selected;
      for (const auto& field : form.fields) {
        const auto value = editor.values.find(field.name);
        const auto label = display_text(field.title, false) + (field.required ? " (required)" : "");
        const auto response = value == editor.values.end() ? "—" : form_value_label(field, value->second);
        rows.push_back({label + "  " + display_text(response, false)});
      }
      rows.push_back({snippet ? "Insert into prompt" : "Submit answer", ACCENT});
      rows.push_back({snippet ? "Cancel" : "Decline", ATTENTION});
    } else {
      const auto& field = form.fields[editor.selected];
      wrap(rows, field.title, width, ACCENT, true);
      if (!field.description.empty()) wrap(rows, field.description, width, MUTED);
      if (field.format) wrap(rows, "Format  " + *field.format, width, MUTED);
      selection = static_cast<int>(rows.size()) + editor.choice;
      for (const auto& choice : field.choices) {
        const auto prefix = field.type == FormField::Type::MultiSelect
                                ? (std::ranges::contains(editor.checked, choice.value) ? "[x] " : "[ ] ")
                                : "";
        rows.push_back({prefix + display_text(choice.title, false)});
      }
    }
    const bool error = !editor.error.empty();
    const auto height = std::max(1, pane_height_ - editing_text - error);
    Elements layout{render_menu(rows, height, selection)};
    if (editing_text) {
      layout.push_back(hbox({text("› ") | color(ACCENT), editor.input->Render() | flex}));
    }
    if (error) layout.push_back(text(display_text(editor.error, false)) | color(ATTENTION));
    return vbox(std::move(layout));
  }

  Element render() {
    update();
    const auto [columns, lines] = Terminal::Size();
    const int width = std::max(2, columns - 4);
    const auto* permission = client_.permission();
    const auto* editor = active_form_editor();
    const bool modal = permission || editor || session_browser_ || config_browser_ || tool_browser_;
    const bool palette = palette_open_ && !modal;
    const auto matches = modal ? std::vector<CommandSuggestion>{}
                               : palette ? local_suggestions() : agent_suggestions();
    const int draft_height =
        std::clamp(static_cast<int>(std::ranges::count(draft_, '\n')) + 1, 1, std::clamp(lines / 4, 1, 5));
    const int input_height = modal ? 0 : palette ? 1 : draft_height;
    const int matches_height =
        std::min(palette && matches.empty() ? 1 : static_cast<int>(matches.size()), std::clamp(lines / 6, 0, 5));
    const auto summary = modal ? std::string{} : plan_summary();
    pane_height_ = std::max(1, lines - 4 - input_height - matches_height - !summary.empty());
    Elements layout{render_header(width, permission || editor || client_.state() == State::Failed)};
    if (!summary.empty()) layout.push_back(text(summary) | color(MUTED));
    layout.push_back(separator());
    layout.push_back(permission         ? render_permission(*permission, width)
                     : editor           ? render_form(width, *editor)
                     : session_browser_ ? render_sessions(width)
                     : config_browser_  ? render_config()
                     : tool_browser_    ? render_tools(width)
                                        : transcript_.render(width, pane_height_));
    layout.push_back(separator());
    if (palette) {
      std::vector<Row> rows;
      for (const auto& match : matches) {
        auto label = std::string(match.name);
        if (!match.description.empty()) label += "  " + std::string(match.description);
        rows.push_back({display_text(label, false), MUTED});
      }
      if (rows.empty()) {
        if (snippet_prefix()) {
          const auto message = *snippet_files_ ? "No matching prompt snippets" : snippet_files_->error();
          rows.push_back({display_text(message, false), MUTED});
        } else {
          rows.push_back({"No matching local commands", MUTED});
        }
      }
      if (matches_height > 0) {
        layout.push_back(render_menu(rows, matches_height, matches.empty() ? -1 : palette_selected_));
      }
      layout.push_back(hbox({text("M-x ") | color(ACCENT) | bold, palette_input_->Render() | flex}));
    } else if (!modal) {
      for (int index = 0; index < matches_height; ++index) {
        const auto& match = matches[index];
        const std::string name = "/" + std::string(match.name);
        layout.push_back(hbox({text(display_text(name, false)) | color(ACCENT) | bold,
                               text("  " + display_text(match.description, false)) | color(MUTED) | flex}));
      }
      layout.push_back(hbox({text("› ") | color(ACCENT) | bold, input_->Render() | flex}) |
                       size(HEIGHT, EQUAL, input_height));
    }

    const char* footer = "Enter send · C-g cancel · M-v/C-v scroll · M-x local commands";
    if (permission) {
      footer = "↑/↓ select · Enter confirm · PgUp/PgDn scroll · C-g cancel";
    } else if (editor) {
      switch (editor->mode) {
        case FormEditor::Mode::Review:
          footer = form_editor_ ? "↑/↓ select · Enter edit or submit · Del clear · Esc cancel"
                                : "↑/↓ select · Enter edit or insert · Del clear · Esc cancel";
          break;
        case FormEditor::Mode::Text:
          footer = "Enter keep value · Esc back · C-g cancel";
          break;
        case FormEditor::Mode::Choices:
          footer = "↑/↓ select · Space toggle multiple · Enter keep · Esc back";
          break;
      }
    } else if (session_browser_) {
      if (session_browser_->confirm_delete) {
        footer = "y remove · n/Esc keep";
      } else if (session_browser_->deleting) {
        footer = "Removing session…";
      } else {
        footer = session_browser_->next_cursor ? "↑/↓ select · Enter open · Tab scope · n more · Esc close"
                                               : "↑/↓ select · Enter open · Tab scope · Esc close";
      }
    } else if (config_browser_) {
      footer = "↑/↓ select · Enter confirm · Esc back · C-g close";
    } else if (tool_browser_) {
      footer = tool_browser_->details ? "PgUp/PgDn scroll · Esc back" : "↑/↓ select · Enter inspect · Esc close";
    } else if (palette) {
      footer = "↑/↓ select · Tab complete · Enter run · Esc close";
    } else if (!transcript_.following()) {
      footer = "M-v/C-v scroll · M-> follow · M-x local commands";
    }
    if (ctrl_x_) {
      footer = "C-x · press C-c to exit";
    }
    const auto queued = !modal && !attachments_.empty() ? std::format("{} attached · ", attachments_.size()) : "";
    const bool show_delete = session_browser_ && !session_browser_->confirm_delete && !session_browser_->deleting &&
                             !session_browser_->waiting && !session_browser_->entries.empty() &&
                             !permission && !editor && client_.can_delete_sessions() && !ctrl_x_;
    layout.push_back(text(queued + (show_delete ? "d remove · " : "") + footer) | color(MUTED));
    return hbox({text("  "), vbox(std::move(layout)) | flex, text("  ")});
  }

  App screen_ = App::Fullscreen();
  LoadAgentCommand load_command_;
  std::string command_name_;
  std::optional<StdioTransport> transport_;
  acp_v1::Client client_;
  std::optional<std::string> restart_session_;
  Transcript transcript_;
  std::string active_session_;
  std::optional<SessionBrowser> session_browser_;
  std::optional<ConfigBrowser> config_browser_;
  std::optional<ToolBrowser> tool_browser_;
  std::vector<acp_v1::Content> attachments_;
  std::optional<std::uint64_t> form_sequence_;
  std::optional<FormEditor> form_editor_;
  std::optional<SnippetEditor> snippet_editor_;
  std::optional<std::expected<PromptSnippetFiles, std::string>> snippet_files_;
  bool palette_open_ = false;
  std::string palette_query_;
  int palette_cursor_ = 0;
  int palette_selected_ = 0;
  Component palette_input_;
  std::string draft_;
  std::string kill_buffer_;
  int cursor_ = 0;
  Component input_;
  int pane_height_ = 1;
  int permission_top_ = 0;
  int permission_bottom_ = 0;
  std::optional<std::uint64_t> permission_sequence_;
  std::optional<int> permission_choice_;
  bool reveal_choice_ = false;
  bool ctrl_x_ = false;
};

}  // namespace

int run_tui(AgentCommand command, LoadAgentCommand load_command, std::string cwd, std::string resume_id) {
  return Tui(std::move(command), std::move(load_command), std::move(cwd), std::move(resume_id)).run();
}

}  // namespace mitten
