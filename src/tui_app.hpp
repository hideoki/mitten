#pragma once

#include <atomic>
#include <chrono>
#include <filesystem>
#include <ftxui/component/app.hpp>
#include <ftxui/component/component_base.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>
#include <span>
#include <string_view>
#include <utility>

#include "keybindings.hpp"
#include "prompt_history.hpp"
#include "prompt_snippet.hpp"
#include "session_manager.hpp"
#include "tui.hpp"
#include "tui_commands.hpp"
#include "tui_transcript.hpp"
#include "working_directory.hpp"

namespace mitten::tui {

using acp_v1::ElicitationForm;
using acp_v1::FormAction;
using acp_v1::FormField;
using acp_v1::FormValue;
using acp_v1::Message;
using State = acp_v1::Session::State;

inline constexpr auto SPINNER_INTERVAL = std::chrono::milliseconds(120);

class Tui {
public:
  Tui(AgentCommand command, LoadAgentCommand load_command, std::string cwd, std::string resume_id,
      std::string protocol_log_path, AppSettings settings);
  int run();

private:
  struct WelcomeView {
    bool requested = false;
    std::vector<acp_v1::SessionInfo> sessions;
    std::optional<int> selected;
  };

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
    int selected = 0;
    std::optional<int> choice = std::nullopt;
    bool direct = false;
  };

  struct ToolBrowser {
    int selected = 0;
    bool background_only = false;
    std::optional<acp_v1::ActivityId> selection;
    std::optional<acp_v1::ActivityId> details;
    int top = 0;
    int bottom = 0;
  };

  struct LinkBrowser {
    TranscriptLinks links;
    bool all = false;
    int selected = links.selected;
    std::string error{};

    std::span<const MarkdownFileLink> choices() const {
      const std::span<const MarkdownFileLink> entries(links.entries);
      return all ? entries : entries.subspan(links.reply_start, links.reply_count);
    }
  };

  struct HelpView {
    bool agent_commands = false;
    int top = 0;
    int bottom = 0;
  };

  struct FormEditor {
    explicit FormEditor(const ElicitationForm& form);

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
    ftxui::Component input;
  };

  struct SnippetEditor {
    explicit SnippetEditor(PromptSnippet prompt) : snippet(std::move(prompt)), form(snippet.form) {}

    PromptSnippet snippet;
    FormEditor form;
  };

  struct UrlReview {
    int top = 0;
    int bottom = 0;
    bool reviewed = false;
    std::string error;
  };

  struct AuthReview {
    acp_v1::AuthMethod method;
    int top = 0;
    int bottom = 0;
    bool reviewed = false;
  };

  template <auto Method, class... Args>
  auto session_command(Args&&... args) {
    auto result = manager_.command(client_->target(), [&](acp_v1::Session& session) {
      return std::invoke(Method, session, std::forward<Args>(args)...);
    });
    if (!result) say(result.error());
    if constexpr (std::is_same_v<typename decltype(result)::value_type, bool>) {
      return result.value_or(false);
    }
  }

  void choose_permission(std::size_t index);
  std::expected<void, std::string> answer_elicitation(FormAction action, std::optional<acp_v1::FormValues> values);
  void restart_agent(std::string_view argument);
  void update();
  void update_config_browser();
  void update_welcome(std::optional<std::vector<acp_v1::SessionInfo>> sessions);
  void say(std::string text);
  std::string agent_name() const;
  std::string context_label(bool detailed = false) const;
  std::string plan_summary() const;

  std::vector<CommandSuggestion> agent_suggestions() const;
  std::vector<CommandSuggestion> local_suggestions();
  void attach(std::string_view file);
  void retry_prompt(std::string_view argument);
  void run_local_command(std::string_view command, std::string_view argument);
  void open_snippet(const std::filesystem::path& path);
  void open_palette(std::string query = {});
  std::optional<std::string_view> snippet_prefix() const;
  void handle_palette(ftxui::Event event);
  static bool terminal_auth_available(const AgentCommand& command);
  void authenticate(std::string_view method);
  void handle_auth_review(const ftxui::Event& event);
  ftxui::Element render_auth_review(int width);

  void submit();
  void edit_prompt();
  void insert_draft(std::string_view text);
  void kill_draft(std::size_t begin, std::size_t end);
  bool handle(ftxui::Event event);
  bool handle_welcome(const ftxui::Event& event);
  bool handle_keybinding(ftxui::Event& event, bool local_allowed, bool escape_allowed, bool prompt_allowed);
  void run_prompt_binding(std::string_view action);
  void handle_history_search(const ftxui::Event& event);
  static int move_selection(const ftxui::Event& event, int selected, int count, int page_size);
  void move_choice(int step);
  void handle_sessions(const ftxui::Event& event);
  void handle_config(const ftxui::Event& event);
  void select_config_option(int index);
  void handle_agent_setting_shortcut(bool cycle_mode);
  void handle_tools(const ftxui::Event& event, int scroll);
  std::vector<acp_v1::ActivityId> tool_choices() const;
  void handle_links(const ftxui::Event& event);
  void handle_help(const ftxui::Event& event, int scroll);

  FormEditor* active_form_editor();
  const ElicitationForm& active_form() const;
  void store_form_value(FormEditor& editor, const FormField& field, FormValue value);
  void handle_form_edit(const ftxui::Event& event, FormEditor& editor, const FormField& field);
  void finish_form(FormEditor& editor, FormAction action);
  void handle_form(const ftxui::Event& event, FormEditor& editor);
  void handle_url(const ftxui::Event& event, const acp_v1::UrlElicitation& request);

  ftxui::Element render();
  ftxui::Element render_welcome(int width) const;
  ftxui::Element render_status_line(int width, bool attention);
  void draw_spinner();
  void wake_ui();
  void with_external_terminal(const ftxui::Closure& command);
  std::string view_hint(bool palette);
  ftxui::Element render_permission(const acp_v1::PermissionRequest& request, int width);
  ftxui::Element render_sessions(int width) const;
  ftxui::Element render_config() const;
  ftxui::Element render_tools(int width);
  ftxui::Element render_links(int width) const;
  ftxui::Element render_help(int width);
  ftxui::Element render_form(int width, const FormEditor& editor);
  ftxui::Element render_url(int width, const acp_v1::UrlElicitation& request);

  ftxui::App screen_ = ftxui::App::Fullscreen();
  LoadAgentCommand load_command_;
  AgentCommand command_;
  const AppSettings settings_;
  std::atomic_bool external_terminal_ = false;
  GitBranchStatus git_branch_status_{[this] { wake_ui(); }};
  SessionManager manager_;
  SessionHandle active_handle_ = 0;
  std::shared_ptr<const SessionSnapshot> client_;
  std::optional<std::string> restart_session_;
  Transcript transcript_;
  std::optional<WelcomeView> welcome_{std::in_place};
  std::string active_session_;
  std::optional<SessionBrowser> session_browser_;
  std::optional<ConfigBrowser> config_browser_;
  std::optional<ToolBrowser> tool_browser_;
  std::optional<LinkBrowser> link_browser_;
  std::optional<HelpView> help_view_;
  std::vector<acp_v1::Content> attachments_;
  std::optional<std::uint64_t> elicitation_sequence_;
  std::optional<FormEditor> form_editor_;
  UrlReview url_review_;
  std::optional<AuthReview> auth_review_;
  std::optional<SnippetEditor> snippet_editor_;
  std::optional<std::expected<PromptSnippetFiles, std::string>> snippet_files_;
  bool palette_open_ = false;
  std::string palette_query_;
  int palette_cursor_ = 0;
  int palette_selected_ = 0;
  ftxui::Component palette_input_;
  std::string draft_;
  PromptHistory prompt_history_;
  std::string kill_buffer_;
  int cursor_ = 0;
  ftxui::Component input_;
  int pane_height_ = 1;
  int permission_top_ = 0;
  int permission_bottom_ = 0;
  std::optional<std::uint64_t> permission_sequence_;
  std::optional<int> permission_choice_;
  bool reveal_choice_ = false;
  NamedValues keybindings_ = default_keybindings();
  std::string pending_key_;
  std::string binding_notice_;
  ftxui::Box spinner_box_;
  std::string_view drawn_spinner_;
  std::atomic_bool animate_status_ = false;
};

}  // namespace mitten::tui
