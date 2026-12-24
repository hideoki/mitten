#pragma once

#include <atomic>
#include <chrono>
#include <deque>
#include <expected>
#include <filesystem>
#include <ftxui/component/app.hpp>
#include <ftxui/component/component_base.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/terminal.hpp>
#include <functional>
#include <span>
#include <string_view>
#include <utility>

#include "keybindings.hpp"
#include "link_openers.hpp"
#include "prompt_archive.hpp"
#include "prompt_history.hpp"
#include "prompt_snippet.hpp"
#include "scheduled_prompt.hpp"
#include "session_manager.hpp"
#include "session_types.hpp"
#include "tui.hpp"
#include "tui_commands.hpp"
#include "tui_form_editor.hpp"
#include "tui_single_flight.hpp"
#include "tui_transcript.hpp"
#include "tui_view_context.hpp"
#include "vi_prompt.hpp"
#include "working_directory.hpp"
#include "workspace_file_search.hpp"

namespace mitten::tui {

struct CommandSuggestion {
  std::string_view name;
  std::string_view description;
  bool accepts_argument = false;
  StyleRole description_role = StyleRole::HintDescription;
};

using acp::ElicitationForm;
using acp::FormAction;
using acp::FormField;
using acp::FormValue;
using acp::Message;
using State = acp::SessionState;

inline constexpr auto SPINNER_INTERVAL = std::chrono::milliseconds(120);
inline constexpr auto SEPARATOR_INTERVAL = std::chrono::milliseconds(80);
// Relative times show whole minutes, so this redraw keeps them at most half a minute behind without polling the agent.
inline constexpr auto CLOCK_REFRESH_INTERVAL = std::chrono::seconds(30);
inline constexpr auto PREFIX_HINT_DELAY = std::chrono::milliseconds(500);

// Everything Tui takes from the process environment. run_tui() supplies the user's directories and the real terminal.
struct TuiEnvironment {
  using Directory = std::expected<std::filesystem::path, std::string>;
  Directory config_directory;
  Directory state_directory;
  std::function<ftxui::Dimensions()> terminal_size = ftxui::Terminal::Size;
};

// The name of a key in keybindings.yml, or an empty string when it cannot be bound.
std::string keybinding_stroke(const ftxui::Event& event);

class Tui {
public:
  Tui(TuiEnvironment environment, AgentCommand command, LoadAgentCommand load_command, std::string cwd,
      std::string resume_id, std::string protocol_log_path, AppSettings settings,
      std::optional<std::vector<std::string>> startup_roots, std::string startup_prompt = {});
  // Runs the terminal event loop between start() and stop().
  int run();

  // Handles input and draws the view for an event loop.
  ftxui::Component component();
  // Connects the agent and shows the startup view. `wake` can be called from any thread when there is something to
  // apply. The loop then sends Event::Custom to the component and draws it.
  void start(std::function<void()> wake);
  // Cancels running turns, stops the agents and returns the exit status.
  int stop();

private:
  struct ConfigBrowser {
    std::vector<acp::ConfigOption> options;
    int selected = 0;
    std::optional<int> choice = std::nullopt;
    bool direct = false;
  };

  struct ToolBrowser {
    int selected = 0;
    bool background_only = false;
    std::optional<acp::ActivityId> selection;
    std::optional<acp::ActivityId> details;
    int top = 0;
    int bottom = 0;
  };

  struct LinkBrowser {
    TranscriptLinks links;
    bool all = links.prefers_all;
    int selected = links.selected;
    std::string error{};

    std::span<const MarkdownLink> choices() const {
      const std::span<const MarkdownLink> entries(links.entries);
      return all ? entries : entries.subspan(links.reply_start, links.reply_count);
    }
  };

  // A read-only bordered view for local inspection. Content is rebuilt from current state on every frame.
  struct InformationView {
    enum class Kind { Help, AgentCommands, Debug, BuildInfo, Status, Plan, Quota, UnansweredPrompts };
    Kind kind = Kind::Help;
    int top = 0;
    int bottom = 0;
    struct DebugView {
      std::uint64_t request;
      bool queued;
      std::string ui;
      std::optional<SessionManager::DebugSnapshot> snapshot{};
    };
    std::optional<DebugView> debug{};
  };

  struct SnippetEditor {
    explicit SnippetEditor(PromptSnippet prompt) : snippet(std::move(prompt)), form(snippet.form) {}

    PromptSnippet snippet;
    FormEditor form;
  };

  // Edits the buffer's scheduled prompt. Submission replaces any pending schedule for the same buffer.
  struct ScheduleEditor {
    static constexpr std::string_view TIME_FIELD = "time";
    static constexpr std::string_view TEXT_FIELD = "prompt";
    ScheduleEditor(std::string message, std::optional<std::string> time, std::optional<std::string> text);
    ElicitationForm form;
    FormEditor editor;
    // The instant the Time field resolved to, kept so that confirmation cannot reinterpret the shown local time.
    std::optional<ScheduleClock::time_point> at{};
    // The session and directory the prompt goes to, and the due time of the schedule this form would replace.
    std::string target{};
    std::optional<ScheduleClock::time_point> pending{};
    // Rebuilds the form message from the target and the resolved instant. The Time field keeps the editable syntax,
    // so the message carries the zone abbreviation that tells a repeated hour's occurrences apart.
    void describe();
  };

  struct DirectoryEditor {
    DirectoryEditor(acp::SessionInfo saved, bool edit_options);
    acp::SessionInfo saved;
    bool edit_options;
    ElicitationForm form;
    FormEditor editor;
  };

  struct WorkspaceEditor {
    static constexpr std::string_view DIRECTORY_FIELD_PREFIX = "directory:";
    // Shares the directory prefix for path display. Only new sessions have it, and it is never an additional root.
    static constexpr std::string_view PRIMARY_DIRECTORY_FIELD = "directory:primary";
    static constexpr std::string_view SYSTEM_PROMPT_FIELD = "system_prompt";
    enum class Mode { New, Saved, Disconnected, Pending };
    // `base` resolves a relative primary directory entered in a new-session form.
    WorkspaceEditor(const TuiEnvironment::Directory& config_directory, Mode mode, std::string cwd,
                    std::span<const std::string> roots, std::optional<acp::SessionInfo> saved = {},
                    std::string base = {});
    void add_directory_field();
    bool select_system_prompt(const std::string& choice);
    bool select_primary_directory(const std::string& path);
    // True while the user types the primary directory, which offers directory completion.
    bool editing_primary_directory() const;
    Mode mode;
    bool from_switcher = false;
    std::string cwd;
    std::string base;
    std::optional<acp::SessionInfo> saved;
    PromptSnippetFiles snippets;
    std::optional<PromptSnippet> snippet;
    std::size_t directories = 0;
    ElicitationForm form;
    FormEditor editor;
  };

  struct UrlReview : ReviewCoverage {
    std::string error;
  };

  struct AuthReview {
    acp::AuthMethod method;
    AgentCommand command;
    ReviewCoverage coverage{};
  };

  struct InteractionView {
    std::shared_ptr<const SessionSnapshot> snapshot{};
    std::optional<FormEditor> form_editor{};
    UrlReview url_review{};
    std::optional<AuthReview> auth_review{};
    bool catalog = false;

    const acp::Elicitation* question() const;
    const acp::UrlElicitation* url() const;
    std::optional<std::uint64_t> question_sequence() const;
    void apply_snapshot(std::shared_ptr<const SessionSnapshot> next);
  };

  struct PromptArchiveLoad {
    std::uint64_t id;
    std::size_t repeats = 0;
    bool accept = false;
  };

  struct PromptArchiveClear {
    std::uint64_t id;
    std::vector<std::pair<SessionHandle, std::size_t>> counts{};
  };

  struct BufferView : InteractionView {
    explicit BufferView(TranscriptDetailLevel detail_level) : transcript(detail_level) {}

    std::string draft;
    int cursor = 0;
    // The editing mode and undo history of the draft, used with editing-mode: vi.
    ViPrompt vi;
    std::uint64_t edited = 0;
    std::uint64_t link_operation = 0;
    std::uint64_t visited = 0;
    std::uint64_t seen_turns = 0;
    // The buffer that started this new session. If setup fails while this buffer is shown, the view returns there.
    std::optional<SessionHandle> creation_origin;
    // Created while the startup root override was held. Its successful creation consumes the override.
    bool startup_roots = false;
    // The first and last user prompts with text in the loaded transcript, or null when there are none.
    struct UserPrompts {
      const Message* first = nullptr;
      const Message* last = nullptr;
    };
    UserPrompts user_prompts() const;
    std::string switcher_title() const;
    bool waiting() const;
    // A running turn or pending agent request that quitting would interrupt.
    bool unfinished_work() const;
    bool unseen_completion() const;
    Transcript transcript;
    std::optional<ConfigBrowser> config_browser;
    std::optional<ToolBrowser> tool_browser;
    std::optional<LinkBrowser> link_browser;
    std::optional<int> attachment_selection;
    std::vector<acp::Content> attachments;
    std::optional<SnippetEditor> snippet_editor;
    std::optional<ScheduleEditor> schedule_editor;
    // The text of a scheduled prompt that was due but not sent, offered again when the next schedule is edited.
    std::optional<std::string> unsent_schedule;
    std::optional<DirectoryEditor> directory_editor;
    std::optional<WorkspaceEditor> workspace_editor;
    PromptHistory prompt_history;
    std::optional<PromptArchiveLoad> prompt_archive_load;
    int permission_top = 0;
    int permission_bottom = 0;
    std::optional<std::uint64_t> permission_sequence;
    std::optional<int> permission_choice;
    bool reveal_choice = false;
    bool permission_details = false;
  };

  struct RenderedPermission {
    SessionTarget target;
    std::uint64_t sequence;
    int width;
    int height = 0;
    int pane_height;
    int top;
    std::optional<int> choice;
    int choice_start;
    int choice_end;
    int subject_end;
    bool raw_details;
    int reviewed_subject = 0;
    bool confirmable = false;
    std::vector<bool> reviewed_rows{};
  };

  struct RenderedQuestion {
    SessionTarget target;
    std::uint64_t sequence;
    int width;
    int height;
  };

  struct CatalogSearch {
    CatalogSearch();
    std::string text;
    int cursor = 0;
    ftxui::Component input;
  };

  struct CatalogFilter {
    std::string cwd;
    std::filesystem::path normalized_cwd;
    bool all;
    std::optional<CatalogSearch> search{};

    bool in_current_directory(std::string_view directory) const;
    bool matches(std::string_view id, std::string_view directory, std::string_view title) const;
    bool filtering() const { return search && !search->text.empty(); }
  };

  struct CatalogEntry {
    acp::SessionInfo session;
    bool in_current_directory;
    std::string directory;
  };

  struct DeleteSessionReview {
    acp::SessionInfo target;
    ReviewCoverage coverage{};
  };

  static bool same_catalog_entry(const acp::SessionInfo& left, const acp::SessionInfo& right);

  struct SessionBrowser {
    SessionTarget target;
    InteractionView interaction{.catalog = true};
    bool requested = false;
    std::optional<rpc::Id> query{};
    std::optional<std::string> request_cursor{};
    std::string error{};
    bool waiting = true;
    std::optional<DeleteSessionReview> confirm_delete{};
    bool deleting = false;
    std::vector<CatalogEntry> entries{};
    std::optional<std::string> next_cursor{};
    int auth_selected = 0;
    // Titles confirmed while `query` is outstanding. The reply can carry older titles.
    std::vector<std::pair<acp::TitleTarget, std::string>> query_titles{};

    void rename_rows(const acp::TitleTarget& target, const std::string& title);

    const SessionSnapshot* snapshot() const { return interaction.snapshot.get(); }
    bool can_delete() const {
      return !waiting && !deleting && snapshot() && snapshot()->can_delete_sessions() &&
             (snapshot()->state() == State::Ready || snapshot()->state() == State::Closed);
    }
  };

  // A single-line title edit for an open or saved session. The request goes through `sender`, which is either the
  // buffer attached to the session or the catalog connection for the same agent.
  struct TitleEditor {
    TitleEditor(SessionTarget sender, std::string session_id, std::string directory, std::string title);
    TitleEditor(TitleEditor&&) = delete;

    SessionTarget sender;
    std::string session_id;
    std::string directory;
    std::string text;
    int cursor = 0;
    ftxui::Component input;
    std::string error{};
  };

  struct Navigation {
    SessionHandle target;
    std::uint64_t sequence;
  };

  struct BufferChoice {
    SessionHandle handle = 0;
    const acp::SessionInfo* saved = nullptr;
    std::string_view directory{};
    bool create = false;
  };

  struct BufferPicker {
    SessionHandle selected_handle;
    std::optional<acp::SessionInfo> selected_saved{};
    bool selected_create = false;
    bool catalog_interaction = false;
    std::string error{};
    bool edit_options = false;
  };

  void select_buffer(SessionHandle handle);
  void apply_publication(BufferView& view, SessionManager::Publication& publication);
  std::expected<void, std::string> request_open(std::string_view path, std::optional<acp::SessionInfo> saved,
                                                SessionOpenOptions options = {});
  void open_buffer(std::string_view path, std::optional<acp::SessionInfo> saved = {});
  void close_buffer(SessionHandle handle, bool discard = false);
  void reopen_buffer(bool edit_options = false);
  void edit_new_workspace(std::string_view path);
  void edit_saved_workspace(acp::SessionInfo session);
  void show_buffers(bool edit_options = false);
  bool handle_buffers(const ftxui::Event& event);
  ftxui::Element render_buffers(int width, int terminal_height);
  void append_quit_confirmation_rows(std::vector<Row>& rows, int width) const;
  std::vector<BufferChoice> buffer_choices() const;
  struct BackgroundNotice {
    std::string waiting;
    std::string completed;
    int width() const;
  };
  // Summarizes inactive buffers, preferring waiting requests when `width` is too narrow for both counts.
  BackgroundNotice background_notice(int width) const;
  int selected_buffer_choice(std::span<const BufferChoice> choices) const;
  void select_buffer_choice(const BufferChoice& choice);
  bool can_create_from_switcher() const;
  bool can_delete_choice(const BufferChoice& choice) const;
  SessionHandle highlighted_buffer() const;
  const SessionSnapshot* title_sender(const SessionSnapshot* open) const;
  bool can_rename(const BufferChoice& choice) const;
  void edit_title(const SessionSnapshot* open, std::string_view session_id, std::string_view directory,
                  const std::optional<std::string>& title);
  void edit_choice_title(const BufferChoice& choice);
  void handle_title_editor(const ftxui::Event& event);
  ftxui::Element render_title_editor(int width) const;
  void apply_title_change(const SessionTitleChange& outcome);
  void open_saved(acp::SessionInfo session, bool all, bool edit_options = false,
                  const AgentIdentity* identity = nullptr);
  void finish_directory(FormEditor& editor, FormAction action);
  void finish_workspace(FormEditor& editor, FormAction action);
  void start_catalog();
  void dismiss_catalog();
  bool catalog_needs_attention() const;
  bool showing_buffer_picker() const { return buffer_picker_ && !buffer_picker_->catalog_interaction; }
  bool catalog_search_available() const;
  bool query_catalog(const std::optional<std::string>& cursor = {});
  void load_more_sessions();
  void run_catalog_binding(std::string_view action);
  static bool is_shift_enter(const ftxui::Event& event);
  bool handle_catalog_filter(const ftxui::Event& event);
  ftxui::Elements render_catalog_filter(std::string_view heading, int width, int& height) const;
  void update_session_browser(SessionManager::Publication& publication);
  InteractionView* interaction_view();
  std::vector<const acp::AuthMethod*> catalog_auth_methods() const;

  bool report_session_result(std::expected<bool, std::string> result);
  void choose_permission(std::optional<std::size_t> index);
  std::expected<void, std::string> answer_elicitation(FormAction action, std::optional<acp::FormValues> values);
  void restart_agent(std::string_view argument);
  void perform_restart(SessionTarget target, SessionManager::RestartMode mode, bool force);

  struct RestartConfirmation {
    SessionTarget target;
    SessionManager::RestartMode mode;
    int top = 0;
    int bottom = 0;
  };
  void update();
  void update_config_browser();
  void say(std::string text);
  void say(BufferView& view, std::string text);
  std::string agent_name() const { return agent_name(active_session()); }
  std::string agent_name(const SessionSnapshot& snapshot) const;
  std::string context_label() const;
  std::string plan_summary() const;

  std::vector<CommandSuggestion> agent_suggestions() const;
  std::vector<CommandSuggestion> local_suggestions() { return local_suggestions(palette_offers_display()); }
  std::vector<CommandSuggestion> local_suggestions(bool display);
  int directory_choice_count() const;
  CommandSuggestion directory_choice(int index) const;
  std::vector<Row> directory_choice_rows(int width, int height, int selected) const;
  // The new-session form's primary directory shares the palette's directory search while it is edited.
  WorkspaceEditor* editing_primary_directory();
  void sync_directory_field(bool adopt);
  bool handle_directory_field(const ftxui::Event& event, FormEditor& editor);
  bool palette_offers_display() const;
  void sync_palette_candidates();
  void attach(std::string_view file);
  void retry_prompt(std::string_view argument);
  void request_quit();
  void run_local_command(LocalCommandId command, std::string_view argument);
  void open_snippet(std::string_view name);
  PromptSnippetContext snippet_context() const;
  void open_palette(std::string query = {}, PaletteMode mode = PaletteMode::Commands);
  void close_palette();
  void update_mention_matches(bool new_palette = false);
  bool replay_mention_keys();
  std::optional<LocalCommandId> name_completion() const;
  void handle_palette(ftxui::Event event);
  static bool terminal_auth_available(const AgentCommand& command);
  void authenticate(std::string_view method);
  void report_auth_review(std::string message);
  void handle_auth_review(const ftxui::Event& event);
  ftxui::Element render_auth_review(int width);

  void submit();
  // Sends through the same path as the prompt input. Returns false when nothing was sent. With `error`, a rejection is
  // stored there instead of being reported in the buffer.
  bool send_prompt(BufferView& view, std::string_view prompt, std::span<const acp::Content> attachments,
                   std::optional<IdleSubmission> idle = {}, std::string* error = nullptr);
  void submit_startup_prompt();
  void edit_schedule();
  void finish_schedule(FormEditor& editor, FormAction action);
  void cancel_schedule();
  // Submits due scheduled prompts once each and drops the entries of buffers that no longer exist.
  void run_scheduled_prompts(const std::map<SessionHandle, SessionManager::Publication>& publications);
  void sync_schedule_timer();
  // The startup draft is read-only until its automatic submission is sent or cancelled.
  bool prompt_locked() const { return startup_submission_ && startup_submission_->handle == active_handle_; }
  bool reject_locked_prompt();
  void edit_prompt();
  void insert_draft(std::string_view text);
  struct TextInput {
    std::string& text;
    int& cursor;
    const ftxui::Component& component;
    bool multiline = false;
    std::string* private_cut = nullptr;
  };
  struct ViewContext {
    const SessionSnapshot* session;
    InteractionView* interaction;
    const acp::PermissionRequest* permission;
    const acp::UrlElicitation* url;
    FormEditor* editor;
    ViewLayers layers;
    bool catalog_search;
    std::optional<TextInput> text_input;
  };

  bool handle_text_editing(const ftxui::Event& event, TextInput input);
  void kill_text(TextInput input, std::size_t begin, std::size_t end);
  void run_text_binding(std::string_view action, TextInput input);
  // Handles an event and then keeps the vi cursor valid. The component calls this instead of handle().
  bool handle_event(ftxui::Event event);
  bool handle(ftxui::Event event);
  // Vi mode either consumes a key, or translates it to the event or scroll distance that the ordinary handlers expect.
  bool handle_vi(ftxui::Event& event, const ViewContext& context, bool newline, int& scroll);
  bool handle_vi_prompt(ftxui::Event& event, bool newline);
  bool handle_vi_view(ftxui::Event& event, const ViewContext& context, int& scroll);
  // Handles n and N while an accepted search still shows its match.
  bool handle_vi_search_result(const ftxui::Event& event);
  void repeat_vi_search(bool same_direction);
  void run_vi_action(ViAction action);
  // A terminal sends the same bytes for a Meta key and for Escape followed closely by a key. True for a Meta key that
  // has no meaning of its own, which is then taken as the latter.
  bool is_quick_escape(const ftxui::Event& event);
  // True when the user bound this key, which then takes precedence over its vi meaning.
  bool vi_overridden(const ftxui::Event& event) const;
  ViPrompt::Draft vi_draft();
  std::string vi_mode_label() const;
  ftxui::Element render_vi_draft();
  bool showing_session_intro() const;
  ViewContext view_context();
  bool keybinding_available(const NamedValues::value_type& binding, const ViewContext& context) const;
  bool handle_keybinding(ftxui::Event& event, const ViewContext& context);
  bool transcript_paging_available(const ViewLayers& layers) const;
  void clear_pending_key();
  void run_prompt_binding(std::string_view action);
  void handle_history_search(const ftxui::Event& event);
  void poll_prompt_archive();
  void clear_prompt_history();
  void move_choice(int step);
  void handle_sessions(const ftxui::Event& event);
  void handle_config(const ftxui::Event& event);
  void select_config_option(int index);
  // Explains in the echo line why settings cannot change now.
  bool settings_available();
  void handle_agent_setting_shortcut(bool cycle_mode);
  void handle_tools(const ftxui::Event& event, int scroll);
  std::vector<acp::ActivityId> tool_choices() const;
  void launch(const ExternalOpener& launcher);
  std::expected<void, std::string> run_external(std::vector<std::string> argv, bool terminal, std::string cwd,
                                                std::uint64_t operation);
  void handle_links(const ftxui::Event& event);
  void update_link_openers();
  void handle_attachments(const ftxui::Event& event);
  void handle_information(const ftxui::Event& event, int scroll);

  FormEditor* form_editor(InteractionView* interaction);
  const ElicitationForm& active_form();
  FormEditor::TextEditing form_text_editing();
  void finish_form(FormEditor& editor, FormAction action);
  void handle_form(const ftxui::Event& event, FormEditor& editor, int scroll);
  void handle_url(const ftxui::Event& event, const acp::UrlElicitation& request, int scroll);

  ftxui::Element render();
  ftxui::Element render_pane(int width, int terminal_height, bool working, const ViewContext& context);
  ftxui::Element render_session_intro(int width) const;
  ftxui::Element render_prefix_hints(int width, int height, const ViewContext& context) const;
  ftxui::Element render_prompt_header(int width, std::chrono::steady_clock::time_point now);
  ftxui::Element render_settings_line(int width) const;
  ftxui::Element render_echo(int width, const ViewContext& context, std::chrono::steady_clock::time_point now);
  ftxui::Element render_echo_line(int width, std::string_view elapsed) const;
  struct Spinner {
    ftxui::Box box{.x_max = -1};
    bool selected = false;
    ftxui::Element render(std::string_view frame) const;
  };
  ftxui::Element render_spinner(Spinner spinner);
  void draw_prompt_updates();
  void wake_ui();
  void copy_transcript_text(std::string_view text, std::string_view copied = "Copied transcript text");
  void poll_clipboard();
  enum class ExternalScreen { Restore, KeepVisible };
  void with_external_terminal(const ftxui::Closure& command, ExternalScreen mode = ExternalScreen::Restore);
  std::string view_hint(const ViewContext& context);
  // A framed interaction shows its heading in the frame title instead of the first row.
  struct InteractionHeading {
    std::string text;
    StyleRole role;
  };
  InteractionHeading interaction_heading(ViewSurface surface);
  ftxui::Element render_permission(const acp::PermissionRequest& request, int width, int& height, bool framed);
  void review_permission_frame(std::optional<RenderedPermission>& previous, int height);
  ftxui::Element render_sessions(int width, int terminal_height);
  ftxui::Element render_config(int width) const;
  ftxui::Element render_tools(int width);
  ftxui::Element render_links(int width) const;
  ftxui::Element render_attachments(int width) const;
  void open_information(InformationView::Kind kind);
  // copy renders text for the clipboard, keeping values that the screen shortens.
  std::vector<Row> information_rows(ViewSurface surface, int width, bool copy = false);
  std::string information_title(ViewSurface surface) const;
  ftxui::Element render_information(ViewSurface surface, int width, int& height);
  void append_help_rows(std::vector<Row>& rows, int width, bool agent_commands) const;
  void append_status_rows(std::vector<Row>& rows, int width, bool copy) const;
  void append_plan_rows(std::vector<Row>& rows, int width) const;
  void append_unanswered_prompt_rows(std::vector<Row>& rows, int width) const;
  std::string agent_display_name() const;
  void show_debug_info();
  void append_debug_rows(std::vector<Row>& rows, int width);
  void set_event_trace_enabled(bool enabled);
  void dump_event_trace(std::string_view path);
  void poll_event_trace_export();
  ftxui::Element render_form(int width, const FormEditor& editor);
  ftxui::Element render_inline_form(int width, FormEditor& editor, int& height, bool framed);
  ftxui::Element render_url(int width, const acp::UrlElicitation& request, int& height, bool framed);

  ftxui::App screen_ = ftxui::App::Fullscreen();
  const TuiEnvironment::Directory config_directory_;
  const std::function<ftxui::Dimensions()> terminal_size_;
  // Set by start(). Worker threads of the members below call it, so it must outlive them.
  std::function<void()> wake_;
  LoadAgentCommand load_command_;
  AgentCommand command_;
  const AppSettings settings_;
  const std::string startup_cwd_;
  const bool start_in_switcher_;
  std::optional<std::vector<std::string>> startup_roots_;
  std::atomic_bool external_terminal_ = false;
  std::optional<PromptArchiveWorker> prompt_archive_;
  std::optional<PromptArchiveClear> prompt_archive_clear_;
  GitBranchStatus git_branch_status_{[this] { wake_ui(); }};
  WorkspaceFileSearch workspace_file_search_{[this] { wake_ui(); }};
  BackgroundOpeners link_openers_{[this] { wake_ui(); }};
  std::uint64_t link_operation_ = 0;
  // The --prompt-file text is the startup buffer's draft. Automatic submission stays bound to that buffer and the
  // session it opens until the draft is sent once or the submission is cancelled.
  struct StartupSubmission {
    SessionHandle handle;
    std::string session_id;
  };
  std::optional<StartupSubmission> startup_submission_;
  PromptSchedule prompt_schedule_;
  // The earliest scheduled prompt, read by the timer thread to wake the UI when it is due.
  std::atomic<ScheduleClock::time_point> schedule_due_at_{ScheduleClock::time_point::max()};
  SessionManager manager_;
  SessionHandle active_handle_ = 0;
  std::map<SessionHandle, BufferView> views_;
  BufferView& active_view() { return views_.at(active_handle_); }
  const BufferView& active_view() const { return views_.at(active_handle_); }
  const SessionSnapshot& active_session() const { return *active_view().snapshot; }
  std::uint64_t navigation_sequence_ = 0;
  std::uint64_t visit_sequence_ = 0;
  std::optional<Navigation> navigation_;
  std::optional<BufferPicker> buffer_picker_;
  std::optional<RenderedPermission> rendered_permission_;
  std::optional<RenderedQuestion> rendered_question_;
  ftxui::Box interaction_box_{.x_max = -1};
  bool transcript_above_information_ = false;
  bool quit_confirmation_ = false;
  std::optional<SessionTarget> close_confirmation_;
  std::optional<TitleEditor> title_editor_;
  std::optional<RestartConfirmation> restart_confirmation_;
  std::optional<CatalogFilter> catalog_filter_;
  std::optional<SessionBrowser> session_browser_;
  std::optional<InformationView> information_view_;
  std::uint64_t debug_request_ = 0;
  const std::chrono::steady_clock::time_point started_at_ = std::chrono::steady_clock::now();
  std::optional<std::expected<PromptSnippetFiles, std::string>> snippet_files_;
  bool palette_open_ = false;
  PaletteMode palette_mode_ = PaletteMode::Commands;
  // Opened with `:` in vi mode. It accepts Vim's names for some commands.
  bool palette_command_line_ = false;
  bool vi_command_line_requested_ = false;
  char vi_view_prefix_ = 0;
  std::string vi_search_query_;
  bool vi_search_forward_ = true;
  bool vi_search_result_ = false;
  std::string palette_query_;
  std::string palette_placeholder_;
  std::vector<std::string> mention_matches_;
  std::deque<ftxui::Event> mention_keys_;
  bool mention_search_pending_ = false;
  bool mention_index_limited_ = false;
  bool mention_selection_moved_ = false;
  std::optional<std::string> directory_query_;
  std::optional<WorkspaceFileSearch::Result> directory_choices_;
  int directory_field_selected_ = 0;
  int palette_cursor_ = 0;
  int palette_selected_ = 0;
  // A pending interaction adds display commands to the recovery palette and can end without input. These record
  // the candidate set that was last drawn, and whether the selection has moved since then and must be drawn first.
  bool palette_display_ = false;
  bool palette_selection_stale_ = false;
  ftxui::Component palette_input_;
  std::string draft_;
  std::string kill_buffer_;
  int cursor_ = 0;
  ftxui::Component input_;
  int pane_height_ = 1;
  NamedValues keybindings_ = default_keybindings();
  std::string pending_key_;
  std::atomic<std::chrono::steady_clock::time_point> prefix_hint_at_{};
  ftxui::Box prefix_hint_box_{.x_max = -1};
  ftxui::Box activity_box_{.x_max = -1};
  ftxui::Box echo_box_{.x_max = -1};
  struct Separator {
    std::string_view glyph;
    StyleRole base;
    std::optional<StyleRole> highlight;
    ftxui::Element render(int width, int position) const;
  };
  Separator prompt_separator() const;
  Separator separator_{};
  int drawn_activity_ = -1;
  std::string drawn_elapsed_;
  std::string echo_mode_;
  std::string echo_status_;
  std::string echo_hint_;
  bool echo_hint_keyed_ = false;
  bool echo_status_priority_ = false;
  std::string binding_notice_;
  // Reflected boxes must keep their addresses while the frame is assembled.
  std::deque<Spinner> spinners_;
  std::string_view drawn_spinner_;
  std::atomic_bool tick_display_ = false;
  // Set while a view shows times relative to the wall clock, such as quota reset countdowns.
  std::atomic_bool tick_clock_ = false;
  SingleFlightTask<std::string> clipboard_{[this] { wake_ui(); }};
  SingleFlightTask<std::string> event_trace_export_{[this] { wake_ui(); }};
};

}  // namespace mitten::tui
