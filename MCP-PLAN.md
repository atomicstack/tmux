# Native tmux MCP implementation plan

Build a native MCP interface that agents can use reliably when each terminal
tab represents a topic and owns a separate tmux session. A tmux server can
hold many such sessions. Session identity must determine where work runs;
the most recently focused terminal, client or window must never choose it.

## Progress and acceptance targets

| Stage | Status | Acceptance target |
| --- | --- | --- |
| 0. Native MCP foundation | Complete | stdio lifecycle, read-only discovery, capture and OSC 7501 queries; pipe tests and sanitizers pass; user confirmed live client/server tests pass |
| 1. Topic and session context | Complete | immutable connection scope, caller-session inference, explicit override, context tool and server instructions; accidental wrong-session targets and missing/deleted scopes fail; explicit cross-session operations work |
| 2. Incremental output | Complete | bounded raw output journal, opaque cursors, loss detection and reconnect/pane validation; no repeated screen scraping |
| 3. Nonblocking waits | Complete | output and status waits with timeouts and cancellation; one waiting call does not block other requests or tmux |
| 4. Status resources | Complete | session/pane resources, subscriptions, record removal and stale-working transitions; bounded queues and disconnect cleanup |
| 5. Scoped action tools | Complete | send literal text/named keys, create windows/panes with explicit directories, select windows/panes; no target inference from global focus |
| 6. Validation and packaging | Complete | multi-session regression suite, live integration script, ASan/UBSan, source distribution and documented client setup |
| 7. Self documentation | Complete | parameter descriptions and examples, output schemas, embedded help resource and discoverable workflow prompts |
| 8. Agent launcher | Complete | one command from the current directory, Codex/Claude Code/Gemini adapters, custom client configuration, installation and argument/cleanup tests |

## Session model

A terminal tab owns a tmux session. That session contains windows and panes.
Several topic sessions may live in the same tmux server. The server socket
identifies the server, not the topic.

An MCP connection binds once to a stable session ID. Prefer the launching
process's tmux session when it can be identified and verified. Support an
explicit startup target for MCP applications launched outside that tab. If
neither is available, allow discovery and an explicit initial binding;
never guess from recent activity. Losing the bound session must not select
another session. Renaming it must not break the binding.

Return server, session and target context with tool results. Creation uses
the bound session directly. Validate every window and pane against the operation session.
Cross-session operations require both an explicit session ID and an
`allow_cross_session` flag. Moves require an explicit destination session.
Linked windows and grouped sessions require the same explicit opt-in when
a mutation would affect another topic. This scope is an application guard, not a replacement for
operating-system permissions or restrictions on shell commands.

## Tool and resource targets

- `get_context`, `bind_session`, session/window/pane discovery.
- `read_output` with a cursor and explicit reporting of evicted bytes.
- `wait_for_output` and `wait_for_status_change`, with bounded timeouts and
  MCP request cancellation.
- `send_input` for literal text and named keys.
- `create_window` and `create_pane`, with a required absolute directory.
- `select_window`, `select_pane` and explicit `move_window` operations.
- Context, session status and pane status resources; standard MCP resource
  subscriptions and update notifications.
- Primary/subagent IDs, states, messages, heartbeat timestamps and derived
  working freshness. Preserve IDs when records disappear and report pane
  disappearance explicitly.

## Validation record

Baseline: native MCP live test passed in the user's terminal. The agent's
execution sandbox denies Unix socket access, so pipe-based tests exercise
production transport code with real tmux data structures. Run the separate
live test from an ordinary terminal for socket, PTY and process checks.

The installed binary and active sessions remain unchanged during development.
The original restricted JSON parser remains until its exact-integer and
escape-preservation compatibility requirements can be migrated explicitly.

## Current validation results

The normal pipe-based protocol suite and the topic/output suite pass. The
same suites pass with AddressSanitizer and UndefinedBehaviorSanitizer.
LeakSanitizer is disabled because the execution sandbox does not permit its
thread/ptrace inspection, and the fixture intentionally retains server state
until process exit. Manual-page rendering and source-distribution checks pass.

The expanded fixtures cover two simultaneous sessions, explicit cross-session
creation and moves, fixed home defaults, different-server environment rejection,
missing/deleted homes, read-only clients, raw binary output, journal eviction,
request cancellation and duplicate IDs, named-key encoding, stale transitions,
resource notifications and pane disappearance. JSON replies are also checked
for duplicate object keys.

The live script now checks real client/server startup, process/PTY creation,
two topic sessions, shell input, movement, subscriptions, nonblocking waits,
EOF and SIGINT. The user ran the expanded script from an ordinary terminal
and confirmed it passed, including the Ctrl+C fix. No default server or
installed binary was replaced.

Command: `python3 regress/mcp-live.py ./tmux`

```text
PASS: native MCP startup, two topic sessions, PTY input, creation, moves, waits, subscriptions, SIGINT and EOF
```

## Follow-up targets

- Codex trial launcher connected successfully. A real `topic_tmux.get_context`
  call matched the resumed Codex process: socket `/tmp/tmux-1000/mcp-codex`,
  home session `$0` (`mcp-dev`), window `@0` (`codex`), pane `%0`.
  Real agent smoke testing passed: detached creation, pane split, literal
  input and named keys, incremental output and waits, OSC status changes,
  resource discovery/read, accidental cross-session rejection, explicit
  cross-session creation/movement/selection, and complete test cleanup.
  Home remained `$0`, window `@0`, pane `%0` throughout.
- Keep shell fallbacks explicitly targeted; MCP guards cannot rewrite bare
  tmux commands issued through another tool.
- Migrate the old JSON callers after preserving their exact-integer and
  escape-spelling requirements; the cJSON compatibility notes are in
  vendor/cJSON/README.

## Remaining feature audit

The current API deliberately exposes a bounded subset of tmux. In priority order:

- Session lifecycle: create, rename and close sessions; rename windows and set
  topic metadata. The connected smoke test currently uses shell commands to
  bootstrap and remove its temporary second session.
- Command completion: run a command and return its exit status, distinguishing
  actual completion from a matching output string or a shell prompt.
- Output navigation: search retained history and select bounded ranges, beyond
  the current literal waits, captures and raw cursors.
- Pane/window lifecycle: resize, rename and close through explicit tools.
- Pagination and more efficient event-driven notifications for very large
  servers. Current status notifications coalesce at 100 ms intervals.
- Protocol compatibility and native JSON consolidation: preserve exact integer
  and escaping behaviour before replacing the original restricted parser.
- Optional network transport if a real client needs it; stdio already serves
  the local multi-agent workflow.

GNOME Terminal native tab integration remains a separate application project.

The discovery follow-up passes all three regression suites in the normal
build and in an out-of-tree ASan/UBSan build extracted from the source
archive. Successful synchronous and asynchronous tool replies are checked
against their advertised result schemas. Tests also verify parameter
descriptions, exact embedded manual text before session binding, prompt
argument errors and retrieval without session changes. The user can test
the new binary on a separate server without restarting the active topic.

The `tmux-agent` launcher supports Codex, Claude Code and Gemini CLI, plus
user-defined adapters. Four regression suites pass, including eight launcher
tests. A subprocess integration fixture exercises installed layout, topic
creation, re-entry and argument forwarding for all three client adapters
without requiring sockets or those clients. Codex configuration is also
parsed by the installed Codex CLI. Claude Code and Gemini are not installed
here; their adapters follow the linked official configuration documentation
and have not received real-client smoke testing. Source packaging and a
staged installation pass. Installing to ~/.local/bin requires running
`make install` outside the agent's read-only home-directory sandbox.

## Codex resume follow-up

Per-run MCP overrides select Codex's embedded server rather than its shared
background server. This can conflict with conversation ownership in the
shared server. A live inspection found no inherited writer lock or Codex
environment in the leftover shell; an explicit retry succeeded before the
shell was closed. The original timing-dependent failure is not fully
reproduced or fixed.

The local symptom workaround ends the launcher-created main pane when the
agent exits. Codex and Claude replace the launcher process directly, while
clients with temporary config files retain supervision for cleanup. Keeping
a shell is now explicit through --keep-shell. Regression coverage checks
exit status, direct exec and literal argument forwarding. The optional
regress/tmux-agent-live.py checks actual pane exit, lock release and survival
of unrelated windows on a private tmux server.

Validation: all four make check suites pass, including ten launcher tests.
The isolated live lifecycle test also passed when launched through the
connected tmux MCP: direct agent PID, closed main pane, released advisory
writer lock, and surviving unrelated session/window. The test uses a
simulated client, not a Codex conversation-ownership transfer. Staged
installation and source packaging passed.

Agent windows and pane titles now use agent-directory, such as
codex-perldev. Terminal titles follow the selected tmux window while
retaining the documented status indicator. Settings are scoped to the
launching window/session. The live suite verifies literal directory/title
formats, inherited status-prefix preservation and window selection updates;
all four regression suites pass. The change was also applied to the open
perldev and matt_tmux topic sessions without restarting their agents.

## Task-title propagation (2026-12-02)

The launcher originally pinned its window name, so Codex task-title updates
changed the pane title but left the window behind. Codex launches now install
a topic-scoped native format monitor. It removes the reported directory suffix
and activity markers, follows task-title changes and retains the initial name
as a fallback. It also covers new Codex task windows opened without the
launcher. A per-pane title cache prevents spinner-only updates from undoing
manual names; a native clock handles titles emitted before a monitor's first
check. No per-frame helper processes are started.

The live regression sends actual OSC 0 title updates from the simulated
Codex process. It covers the reported yves/regop_docs-to-Dumper case, inactive
agent panes and windows, spinner-only updates, manual renames, literal format
and command characters, clearing a title, existing hooks and unrelated panes.
