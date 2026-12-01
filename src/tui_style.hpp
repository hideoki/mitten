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
  ActivitySummaryLabel,
  Permission,
  Elicitation,
  DiffAdded,
  DiffRemoved,
  PromptMarker,
  PromptDirectory,
  PromptBranch,
  PromptActivity,
  Spinner,
  ReadyBuffer,
  RunningBuffer,
  PendingBuffer,
  Selection,
  SearchMatch,
  MarkdownLink,
  SettingsAgent,
  SettingsModel,
  SettingsSpeed,
  SettingsReview,
  EchoStatus,
  HintDescription,
  HelpCommand,
};

ftxui::Decorator style(StyleRole role, bool emphasized = false);

}  // namespace mitten::tui
