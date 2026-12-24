# ACP v2 schema review history

These observations apply to the releases reviewed below. See the [ACP v2 reference](../technical/acp-v2.md) for current client behavior.

The initial implementation used `schema-v2.0.0-beta.3` as its wire
reference. Each later review compares the stable `schema.json` and the
`schema.unstable.json` of a release with the previous reviewed release.
A schema review checks only the shapes that Mitten sends and decodes.
It does not test interoperability with an agent. See the
[agent compatibility matrix](../user/agent-compatibility.md) for observed
adapter behavior.

The `schema-v2.0.0-beta.6` review against beta.5 found one wire change that
affects Mitten: `usage_update` patch semantics. Other definitions that
Mitten sends and decodes are unchanged apart from descriptions.

| Beta.6 change | Effect on Mitten |
| --- | --- |
| `usage_update` no longer requires `used` and `size`. Each of `used`, `size`, and `cost` is an independent patch ([ACP PR #3091](https://github.com/agentclientprotocol/agent-client-protocol/pull/3091)). | Mitten applies the patches as described in [usage updates](../technical/acp-v2.md#usage-updates). |
| The stable schema adds the `session.title` capability and `session/set_title`. These were unstable in beta.5. | The wire format is unchanged. Client-set titles ([#103](https://github.com/hideoki/mitten/issues/103)) need no change. |
| The unstable schema adds error code `-32004` (overloaded). | The error is reported like other agent errors. |

The `session/new`, `session/resume`, and unstable `session/options` requests
keep `additionalDirectories` and `mcpServers` as optional arrays. Mitten omits
`additionalDirectories` when the agent does not advertise workspace roots and
otherwise sends an array, never `null`
([#101](https://github.com/hideoki/mitten/issues/101)). It does not send
`mcpServers` on v2. MCP-over-ACP and session fork remain unimplemented.

The `schema-v2.0.0-beta.5` review against beta.4 found only additions and
description changes. No implemented feature needs a wire change. Definitions
for permission requests, options, and outcomes, session setup, configuration
values, session updates, and prompts are unchanged.

| Beta.5 change | Effect on Mitten |
| --- | --- |
| The stable schema adds the `auth.status` agent capability, the `auth/status` request, and the `auth/status_update` notification. These were unstable in beta.4. | Mitten ignores the capability and does not send `auth/status`. The session manager does not route the notification, so the notification has no effect. V2 sign-in stays outside Mitten. |
| The stable schema adds the `speed` configuration option category. | Categories are optional strings. The settings line already shows a speed option, and boolean values are sent with `"type":"boolean"`. |
| The unstable schema adds the `quota` agent capability, the `quota/status` request, the `quota/status_update` notification, and error code `-32003` with `QuotaExceededErrorData`. | Mitten reads quota on request and applies the notification when the agent advertises the capability. See [ACP support](../technical/specification.md#acp-support). A `-32003` error is reported like other agent errors, and its data is ignored. |

The v1 schemas in the same release add the same authentication status,
speed category, and unstable quota definitions. Mitten supports the quota
definitions with both versions and ignores authentication status.
[Beta.6 release notes](https://github.com/agentclientprotocol/agent-client-protocol/releases/tag/schema-v2.0.0-beta.6) ·
[Beta.6 schema](https://github.com/agentclientprotocol/agent-client-protocol/blob/schema-v2.0.0-beta.6/schema/v2/schema.json) ·
[Beta.6 unstable schema](https://github.com/agentclientprotocol/agent-client-protocol/blob/schema-v2.0.0-beta.6/schema/v2/schema.unstable.json) ·
[Release notes](https://github.com/agentclientprotocol/agent-client-protocol/releases/tag/schema-v2.0.0-beta.5) ·
[Beta.5 schema](https://github.com/agentclientprotocol/agent-client-protocol/blob/schema-v2.0.0-beta.5/schema/v2/schema.json) ·
[Beta.5 unstable schema](https://github.com/agentclientprotocol/agent-client-protocol/blob/schema-v2.0.0-beta.5/schema/v2/schema.unstable.json) ·
[Compatibility tests](../../tests/acp_v2_test.cpp) ·
[Notification routing](../../src/session_manager_routing.cpp)
