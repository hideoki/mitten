#pragma once

#include <string_view>

namespace mitten::tui {

enum class PaletteMode { Commands, FileMention, Recovery };

enum class ViewSurface {
  Transcript,
  SessionIntro,
  Prompt,
  QuitConfirmation,
  BufferControls,
  Permission,
  Url,
  Form,
  AuthReview,
  Sessions,
  Closing,
  Config,
  Tools,
  Links,
  Attachments,
  Information,
  Debug,
  Palette,
  TranscriptSearch,
  HistorySearch,
};

struct ViewLayers {
  bool quit_confirmation = false;
  bool restart_confirmation = false;
  bool close_confirmation = false;
  bool title_editor = false;
  bool buffer_picker_open = false;
  bool buffer_picker_visible = false;
  bool permission = false;
  bool url = false;
  bool form = false;
  bool auth_review = false;
  bool sessions = false;
  bool closing = false;
  bool config = false;
  bool tools = false;
  bool links = false;
  bool attachments = false;
  bool information = false;
  bool debug = false;
  bool session_intro = false;
  bool agent_stopped = false;
  bool elicitation = false;
  bool transcript_searching = false;
  bool history_searching = false;
  bool selecting_details = false;
  bool palette_open = false;
  PaletteMode palette_mode = PaletteMode::Commands;

  constexpr bool buffer_controls() const {
    return title_editor || restart_confirmation || close_confirmation || buffer_picker_visible;
  }

  constexpr bool pane_modal() const {
    return quit_confirmation || buffer_controls() || permission || url || form || auth_review || sessions || closing ||
           config || tools || links || attachments || information;
  }

  constexpr bool input_modal() const { return pane_modal() || buffer_picker_open; }

  constexpr bool stopped_display() const { return agent_stopped && !sessions && !buffer_controls(); }

  constexpr bool palette_visible() const {
    if (quit_confirmation) return false;
    const bool recovery = palette_mode == PaletteMode::Recovery && !sessions && !buffer_controls();
    return palette_open && (!pane_modal() || stopped_display() || recovery);
  }

  constexpr bool stopped_input() const {
    return agent_stopped && !sessions && !buffer_picker_open && !close_confirmation && !title_editor;
  }

  constexpr bool open_recovery() const {
    return !sessions && !buffer_picker_open && (closing || permission || elicitation);
  }

  constexpr bool recovery_palette() const {
    return palette_open && palette_mode == PaletteMode::Recovery && !sessions && !buffer_picker_open;
  }

  constexpr bool transcript_search() const { return !input_modal() && !palette_open && transcript_searching; }

  constexpr bool prompt() const {
    return !input_modal() && !palette_open && (!selecting_details || transcript_search());
  }

  constexpr bool searching() const { return history_searching || transcript_search(); }

  constexpr bool local_allowed() const { return !input_modal() && !palette_open && !searching(); }

  constexpr bool escape_allowed() const { return input_modal() || palette_open || searching() || selecting_details; }

  constexpr bool below_transcript(ViewSurface surface) const {
    return surface == ViewSurface::Permission ||
           (!sessions && (surface == ViewSurface::Url || (surface == ViewSurface::Form && elicitation)));
  }

  constexpr bool transcript_pane() const {
    const auto surface = pane();
    return surface == ViewSurface::Transcript || surface == ViewSurface::Closing;
  }

  // Transcript display commands also work while an interaction below the transcript owns input. Forms keep
  // Shift-Tab for field navigation, including as the first stroke of a custom sequence. Other interaction
  // inputs stay with the interaction.
  constexpr bool display_allowed(std::string_view sequence) const {
    if (local_allowed()) return true;
    const auto target = input_target();
    const bool shift_tab = sequence.substr(0, sequence.find(' ')) == "Shift-Tab";
    return below_transcript(target) && !(shift_tab && target == ViewSurface::Form);
  }

  constexpr bool information_window(ViewSurface surface) const {
    return surface == ViewSurface::Information || surface == ViewSurface::Debug ||
           surface == ViewSurface::QuitConfirmation;
  }

  constexpr ViewSurface pane() const {
    using enum ViewSurface;
    if (quit_confirmation) return QuitConfirmation;
    if (debug) return Debug;
    if (buffer_controls()) return BufferControls;
    if (permission) return Permission;
    if (url) return Url;
    if (form) return Form;
    if (auth_review) return AuthReview;
    if (sessions) return Sessions;
    if (closing) return Closing;
    if (config) return Config;
    if (tools) return Tools;
    if (links) return Links;
    if (attachments) return Attachments;
    if (information) return Information;
    return session_intro ? SessionIntro : Transcript;
  }

  constexpr ViewSurface input_target() const {
    using enum ViewSurface;
    const auto visible = pane();
    if (visible == QuitConfirmation || visible == Debug || visible == BufferControls) return visible;
    if (transcript_search()) return TranscriptSearch;
    if (recovery_palette() || (palette_open && stopped_input())) return Palette;
    if (prompt() && history_searching) return HistorySearch;
    // These views keep their keyboard precedence while the tools pane is visible.
    if (visible == Tools) {
      if (links) return Links;
      if (attachments) return Attachments;
      if (information) return Information;
    }
    if (visible != Transcript && visible != SessionIntro) return visible;
    return !input_modal() && palette_open ? Palette : Prompt;
  }
};

}  // namespace mitten::tui
