#include "tui_view_context.hpp"

#include <gtest/gtest.h>

namespace mitten::tui {
namespace {

using enum ViewSurface;

TEST(TuiViewContext, TranscriptOrIntroSharesPromptInput) {
  ViewLayers layers;
  EXPECT_EQ(layers.pane(), Transcript);
  EXPECT_EQ(layers.input_target(), Prompt);
  EXPECT_TRUE(layers.local_allowed());
  EXPECT_FALSE(layers.escape_allowed());

  layers.session_intro = true;
  EXPECT_EQ(layers.pane(), SessionIntro);
  EXPECT_EQ(layers.input_target(), Prompt);
  EXPECT_FALSE(layers.escape_allowed());

  layers.history_searching = true;
  EXPECT_EQ(layers.input_target(), HistorySearch);
  EXPECT_FALSE(layers.local_allowed());
  layers.transcript_searching = true;
  EXPECT_EQ(layers.input_target(), TranscriptSearch);
  layers.palette_open = true;
  EXPECT_EQ(layers.input_target(), Palette);
  EXPECT_TRUE(layers.palette_visible());
  EXPECT_FALSE(layers.prompt());
}

TEST(TuiViewContext, RecoveryPaletteCoexistsWithPermissionPane) {
  ViewLayers layers{.permission = true, .form = true, .palette_open = true};
  EXPECT_EQ(layers.pane(), Permission);
  EXPECT_EQ(layers.input_target(), Permission);
  EXPECT_TRUE(layers.open_recovery());
  EXPECT_FALSE(layers.palette_visible());
  EXPECT_TRUE(layers.below_transcript(layers.pane()));

  layers.palette_mode = PaletteMode::Recovery;
  EXPECT_EQ(layers.pane(), Permission);
  EXPECT_EQ(layers.input_target(), Palette);
  EXPECT_TRUE(layers.palette_visible());
  EXPECT_FALSE(layers.local_allowed());

  layers.restart_confirmation = true;
  EXPECT_EQ(layers.pane(), BufferControls);
  EXPECT_EQ(layers.input_target(), BufferControls);
  EXPECT_FALSE(layers.palette_visible());

  layers.information = true;
  layers.debug = true;
  EXPECT_EQ(layers.pane(), Debug);
  EXPECT_EQ(layers.input_target(), Debug);
}

TEST(TuiViewContext, DisplayCommandsReachTheTranscriptAbovePendingInteractions) {
  EXPECT_TRUE(ViewLayers{}.display_allowed("Shift-Tab"));
  EXPECT_FALSE((ViewLayers{.tools = true}.display_allowed("F2")));

  ViewLayers layers{.permission = true};
  EXPECT_FALSE(layers.local_allowed());
  EXPECT_TRUE(layers.display_allowed("Shift-Tab"));
  EXPECT_TRUE(layers.display_allowed("Shift-Tab x"));
  layers.palette_open = true;
  layers.palette_mode = PaletteMode::Recovery;
  EXPECT_FALSE(layers.display_allowed("F2"));

  // Forms keep Shift-Tab for field navigation, also as a sequence prefix. Other display bindings still apply.
  layers = ViewLayers{.form = true, .elicitation = true};
  EXPECT_TRUE(layers.display_allowed("F2"));
  EXPECT_TRUE(layers.display_allowed("C-x Shift-Tab"));
  EXPECT_FALSE(layers.display_allowed("Shift-Tab"));
  EXPECT_FALSE(layers.display_allowed("Shift-Tab x"));
  layers.url = true;
  EXPECT_TRUE(layers.display_allowed("Shift-Tab"));

  // An interaction reviewed from the session switcher does not sit below the transcript.
  layers.sessions = true;
  EXPECT_FALSE(layers.display_allowed("F2"));
  layers = ViewLayers{.form = true};
  EXPECT_FALSE(layers.display_allowed("F2"));
}

TEST(TuiViewContext, CatalogInteractionCanOwnAnOpenBufferPicker) {
  ViewLayers layers{.buffer_picker_open = true,
                    .form = true,
                    .sessions = true,
                    .palette_open = true,
                    .palette_mode = PaletteMode::Recovery};
  EXPECT_EQ(layers.pane(), Form);
  EXPECT_EQ(layers.input_target(), Form);
  EXPECT_FALSE(layers.below_transcript(layers.pane()));
  EXPECT_FALSE(layers.palette_visible());

  layers.url = true;
  EXPECT_EQ(layers.pane(), Url);
  EXPECT_EQ(layers.input_target(), Url);
  EXPECT_FALSE(layers.below_transcript(layers.pane()));

  layers.buffer_picker_visible = true;
  EXPECT_EQ(layers.pane(), BufferControls);
  EXPECT_EQ(layers.input_target(), BufferControls);
}

TEST(TuiViewContext, SessionElicitationUsesTheAreaBelowTheTranscript) {
  ViewLayers layers{.form = true};
  EXPECT_FALSE(layers.below_transcript(layers.pane()));
  layers.elicitation = true;
  EXPECT_EQ(layers.input_target(), Form);
  EXPECT_TRUE(layers.below_transcript(layers.pane()));
  layers.url = true;
  EXPECT_EQ(layers.input_target(), Url);
  EXPECT_TRUE(layers.below_transcript(layers.pane()));
}

TEST(TuiViewContext, PendingInteractionsTakePrecedenceOverInformation) {
  ViewLayers layers{.permission = true, .information = true};
  EXPECT_EQ(layers.pane(), Permission);
  EXPECT_EQ(layers.input_target(), Permission);
  EXPECT_FALSE(layers.information_window(layers.pane()));
  layers.permission = false;
  EXPECT_EQ(layers.pane(), Information);
  EXPECT_TRUE(layers.information_window(layers.pane()));
}

TEST(TuiViewContext, PreservesDistinctPaneAndInputPrecedence) {
  ViewLayers layers{.tools = true, .links = true, .attachments = true, .information = true};
  EXPECT_EQ(layers.pane(), Tools);
  EXPECT_EQ(layers.input_target(), Links);
  layers.links = false;
  EXPECT_EQ(layers.input_target(), Attachments);
  layers.attachments = false;
  EXPECT_EQ(layers.input_target(), Information);
  layers.information = false;
  EXPECT_EQ(layers.input_target(), Tools);

  layers.closing = true;
  EXPECT_EQ(layers.pane(), Closing);
  EXPECT_EQ(layers.input_target(), Closing);
  EXPECT_TRUE(layers.open_recovery());
  layers.agent_stopped = true;
  layers.palette_open = true;
  EXPECT_EQ(layers.pane(), Closing);
  EXPECT_EQ(layers.input_target(), Palette);
  EXPECT_TRUE(layers.palette_visible());
}

}  // namespace
}  // namespace mitten::tui
