# Mitten documentation

The user guides describe how to use Mitten. For development, use the
[technical specification](technical/specification.md) for current behavior
and limits, and the [architecture](technical/architecture.md) for how the
implementation works. The archive records earlier decisions and reviews.

## User guides

| Document | Use it to |
| --- | --- |
| [Usage](user/usage.md) | Launch Mitten, work with sessions, send prompts, and recover after a disconnect. |
| [Configuration](user/configuration.md) | Set up agent presets, application settings, prompt history, and external commands. |
| [Keybindings](user/keybindings.md) | Look up default shortcuts and define custom bindings. |
| [Agent compatibility](user/agent-compatibility.md) | See what was observed with specific adapter versions and reproduce those checks. |

## Technical references

| Document | Scope |
| --- | --- |
| [Technical specification](technical/specification.md) | Supported behavior, capability requirements, error handling, and limits. |
| [Architecture](technical/architecture.md) | Component responsibilities, ownership, threading, publication, and invariants. |
| [Session lifecycle](technical/session-lifecycle.md) | Session states, routing, staged replay, catalog operations, and connection replacement. |
| [ACP v2 preview](technical/acp-v2.md) | Mitten's v2 negotiation, wire behavior, and preview-specific constraints. |
| [Transcript benchmark](technical/transcript-benchmark.md) | Reproducible workloads and measurements for the listed revisions and environment. |
| [Test strategy and CI policy](technical/test-strategy.md) | Test responsibilities, audit findings, verification commands, and the proposed CI matrix. |

## Archive

Archived material is historical and non-authoritative. For current behavior,
consult the technical references above.

- [Multi-session review history](archive/multi-session-implementation-issues.md) records review findings, fixes, and verification at earlier revisions.
- [Component boundary review](archive/component-boundary-review.md) records the review that led to named session commands and the alternatives discussed at the time.

Use [GitHub Issues](https://github.com/hideoki/mitten/issues) to find or track
outstanding work. See [AGENTS.md](../AGENTS.md#documentation) for documentation
maintenance and the [project README](../README.md) for build and test commands.
