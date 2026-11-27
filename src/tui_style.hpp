#pragma once

#include <cstdint>
#include <ftxui/dom/elements.hpp>

namespace mitten::tui {

enum class StyleRole : std::uint8_t {
  Plain,
  Heading,
  Secondary,
  Action,
  Warning,
  Error,
  UserMessage,
  PromptPreview,
  AgentReply,
  Thinking,
  ToolAction,
  ToolStatus,
  ActivityRunning,
  ActivitySucceeded,
  ActivitySummarySucceeded,
  DiffAdded,
  DiffRemoved,
  PromptMarker,
  Spinner,
  RunningBuffer,
  Selection,
  SearchMatch,
  StatusBar,
  StatusSettings,
  StatusDirectory,
  StatusLabel,
  StatusAttention,
  PrefixHints,
  HintLabel,
};

ftxui::Decorator style(StyleRole role, bool emphasized = false);

}  // namespace mitten::tui
