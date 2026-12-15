# Visual design guidelines

Use these rules when designing or reviewing a Mitten view. “Must” marks a requirement. “Prefer” marks a default with an exception.

## Reading and comparing

- Keep candidates in the same group on adjacent rows. When a named section follows a populated list, leave one blank row before its heading and put its first entry directly below it.
- Add a frame only when it identifies a separate interaction surface, such as a review over the transcript.
- Prefer one row per candidate in a picker. Align comparable fields across candidates, reserve the marker column on every row, and put long descriptions in the selected item's details.
- Between populated table columns, reserve at least one blank cell before truncating content. A title that fills its column must still be visibly separate from its status.
- For groups of short key-value fields, align values after the widest label. If the group includes paths, commands, or free-form values, stack each value below its label and align both to the same left edge.
- Alignment, clipping, and wrapping must use terminal cell widths. Wrapped list text must start under the item text so continuation lines cannot be mistaken for new items.

## Focus and changing state

- When an asynchronous update changes a list, preserve selection by item identity. If the selected item disappears, show the new selection before accepting a key that acts on it.
- In a form, the keyboard target and the recorded answer must be distinguishable at the same time. Keep the focus marker separate from the choice mark and scroll the focused action into view before accepting confirmation.
- Reuse [existing bindings](../user/keybindings.md) for equivalent actions in similar views. Show shortcut hints only for actions available to the [current input target](tui.md#components-and-data-flow).
- Use the same [named glyph](../../src/tui_glyphs.hpp) for the same UI meaning across views. Define new UI markers in that header.
- Tool outcomes shown in multiple views must use the shared activity presentation. Keep the outcome word or established glyph visible in monochrome, and retain the change sign on diff lines.
- Put routine active-session state in the prompt separator. Reserve the echo message for feedback the user can act on or needs to read after an operation.
- A spinner must occupy the same cell on every frame. Reserve its width before fitting the neighboring text so animation cannot move the input or truncate a different label on each tick.

## Form review screens

- Put editable values on an indented row below their labels. Keep the focused field's label and value visible together.
- Put the focus marker beside the label. Limit reverse video to the visible value, focused choice text, or action, including any brackets around the action.
- Separate the field list from its actions with a blank row. Use brackets to identify each action.
- Show an ellipsis when a value preview is shortened. Keep the end of directory paths visible.

## Fitting the screen

- At 80 × 24, reserve space to identify the active field or selected item and its action. Truncate or omit optional metadata first, and scroll long review content within its own region.
- A shortened list preview may omit text when the full value is available in details. For approval, keep the subject inspectable and require the complete focused action to be visible before confirmation.

Check changed layouts with the [TUI screen tool](tui-check.md) at 80 × 24 and at a wider size if the arrangement changes. [Sources and maintenance](design-sources.md)
