# Component boundary review

**Historical and non-authoritative.** For current responsibilities and
invariants, see [Architecture](../technical/architecture.md).

The post-multi-session review in [GitHub issue #12](https://github.com/hideoki/mitten/issues/12)
identified three opportunities for simplification.

| Finding at the time | Review proposal |
| --- | --- |
| The TUI submitted callbacks that invoked mutable `Session` methods. Catalog callers also unwrapped separate dispatch and operation results. | Give `SessionManager` named commands with one result per call. Keep target and transition checks, route updates, and publication on the executor. Keep ACP behavior in `Session`. |
| A manager buffer cached its connection generation in its target. Fallback, reopen, and terminal sign-in updated that copy. | Derive the target from the stable buffer handle and current connection. Keep the generation in published snapshots so commands from an older view can still be rejected. |
| A prompt draft and cursor moved between the TUI's active input and per-buffer storage. Closing a buffer or applying an editor result had to select the right storage. | Give each buffer one draft and cursor and bind the prompt input to them. Cover cursor restoration, draft discard, and editor handoff across buffer switches. |

The first proposal landed in `3b63b91`. The other rows record alternatives
discussed during the review.
