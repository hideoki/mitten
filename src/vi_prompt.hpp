#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mitten::tui {

// Commands that act outside the draft. The application runs them.
enum class ViAction {
  None,
  CommandLine,
  SearchForward,
  SearchBackward,
  SearchNext,
  SearchPrevious,
  HistoryOlder,
  HistoryNewer,
  FirstPage,
  LastPage,
  Links,
  ToggleDetails,
  ExpandDetails,
  CollapseDetails,
  Quit,
};

// Vim-style modal editing for one draft. Offsets are UTF-8 byte offsets at glyph boundaries.
class ViPrompt {
public:
  enum class Mode { Insert, Normal, Visual, VisualLine };

  // The register is shared with the other inputs. As in Vim, its text is linewise when it ends in a newline.
  struct Draft {
    std::string& text;
    int& cursor;
    std::string& reg;
  };

  Mode mode() const { return mode_; }
  bool inserting() const { return mode_ == Mode::Insert; }
  bool visual() const { return mode_ == Mode::Visual || mode_ == Mode::VisualLine; }
  // The keys of an incomplete command.
  std::string pending() const;
  // The selected byte range in a Visual mode.
  std::optional<std::pair<int, int>> selection(std::string_view text, int cursor) const;
  // Text that a command yanked or deleted into the "+ or "* register since the last call.
  std::optional<std::string> take_clipboard() { return std::exchange(clipboard_, std::nullopt); }

  // Starts a new draft in Insert mode without undo history.
  void reset();
  // Cancels an incomplete command, or returns to Normal mode.
  void escape(Draft draft);
  // Handles one glyph outside Insert mode. C-r is "\x12" and Enter is "\n".
  ViAction key(std::string_view glyph, Draft draft);
  // Keeps the cursor on a glyph outside Insert mode after the application changed the draft.
  void normalize(std::string_view text, int& cursor) const;

private:
  struct Command {
    char reg = 0;
    bool counted = false;
    int count = 1;
    char op = 0;
    std::string name{};
    std::string arg{};
  };

  struct Snapshot {
    std::string text;
    int cursor = 0;
  };

  // What an insertion did relative to its start, so that it can be repeated.
  struct Insertion {
    int erased_glyphs = 0;
    std::string text;
  };

  struct Extent {
    Mode mode;
    int lines;
    int glyphs;
  };

  struct Range {
    int first;
    int last;
    bool linewise = false;
    // Where a linewise yank leaves the cursor.
    int cursor = 0;
  };

  struct Motion {
    enum class Kind { Exclusive, Inclusive, Linewise };
    int target;
    Kind kind = Kind::Exclusive;
  };

  struct Find {
    char kind = 0;
    std::string glyph;
  };

  enum class Parse { Incomplete, Invalid, Complete };
  Parse parse(Command& command) const;
  std::optional<Motion> motion(const Command& command, std::string_view text, int cursor, bool operating);
  std::optional<Range> motion_range(const Command& command, std::string_view text, int cursor);
  ViAction run(const Command& command, Draft draft);
  ViAction run_normal(const Command& command, Draft draft);
  void run_visual(const Command& command, Draft draft);
  void record(const Command& command);
  void operate(char op, Range range, char reg, Draft draft);
  void put(const Command& command, Draft draft);
  void repeat(const Command& command, Draft draft);
  void restore(std::vector<Snapshot>& from, std::vector<Snapshot>& to, int count, Draft draft);
  void begin_insert(Draft draft);
  void finish_insert(Draft draft);
  void apply_insertion(const Insertion& insertion, Draft draft) const;
  void checkpoint(Draft draft);

  Mode mode_ = Mode::Insert;
  std::vector<std::string> keys_;
  int anchor_ = 0;
  // The display column that j and k aim for.
  std::optional<int> column_;
  Find find_;
  // The last change for `.`, with the size of its selection in a Visual mode and with its insertion.
  std::optional<Command> change_ = Command{.name = "i"};
  std::optional<Extent> extent_;
  Insertion insertion_;
  // The draft when the current insertion began, after the command that began it.
  Snapshot insert_start_;
  int insert_count_ = 1;
  // The draft that the next undo step returns to.
  Snapshot last_;
  std::vector<Snapshot> undo_;
  std::vector<Snapshot> redo_;
  std::optional<std::string> clipboard_;
};

}  // namespace mitten::tui
