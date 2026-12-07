# Styling policy

## Choose a role

Use the [StyleRole enum](../../src/tui_style.hpp) as the vocabulary. Match what the text represents before choosing emphasis.

| Content | Default role |
| --- | --- |
| Body, section title, supporting detail | Plain, Heading, Secondary |
| Action, caution requiring attention, failure | Action, Warning, Error |
| Permission or question heading | Permission, Elicitation |
| Tool verb, running tool, successful tool, failed tool | ToolAction, ActivityRunning, ActivitySucceeded, Error |
| Added or removed diff text | DiffAdded, DiffRemoved |
| Selected range, search hit | Selection, SearchMatch |

- Use an existing domain role when the content matches it. A reply stays AgentReply even where it looks identical to Plain. A heading in a new picker uses Heading.
- Give each independently meaningful part its own span. For an emphasized instance of a role, use the existing emphasis flag. For selection or search, apply the interaction overlay at render time and retain the underlying role in the row.

## Add or change a role

- Introduce a role only if a concrete caller conveys a meaning the existing roles cannot express and that meaning needs independent styling. A different hue, stronger weight, or second caller alone is insufficient.
- Name roles in PascalCase for the content or state. Use a domain qualifier when its meaning is local (PromptDirectory), and reuse the same role wherever that meaning appears. Keep roles with distinct responsibilities even when they share a mapping.
- Renderers must pass semantic roles to the [style mapper](../../src/tui_style.cpp). Keep palette decisions and terminal decorators there. Use row layout for indentation, padding, and borders.
- When assigning a custom background, resolve its foreground and fallback together. With a nonempty NO_COLOR or monochrome output, preserve recognition through text, marks, underline, or reverse video. Check both color modes when changing a role's mapping.

[Current rendering contract](tui.md#presentation-rules) · [Sources and maintenance](design-sources.md)
