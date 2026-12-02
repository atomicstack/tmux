# Native tmux MCP usage

This is the setup and API reference for the native tmux MCP interface.
For a human-oriented capability tour, worked examples, and explanations
of returned data, start with [MCP-GUIDE.md](MCP-GUIDE.md).

An MCP client runs `tmux -M` over standard input and standard output.
That tmux client connects to the server through its usual Unix socket.
Each MCP connection keeps its own fixed home session.

## Credits and starting point

This branch builds on [upstream tmux](https://github.com/tmux/tmux) and
[Matt Koscica's (atomicstack) OSC 7501 program-status work](https://github.com/atomicstack/tmux/tree/feat/osc-7501-program-status).

Matt's work lets a program report its state to tmux, such as working,
waiting for input, done, or error. It also supports reports for subagents,
messages, and timestamps. Those reports can be used in tmux window colours
and terminal titles.

The native MCP interface and `tmux-agent` launcher are additions in
[`yves/integral_mcp`](https://github.com/atomicstack/tmux/tree/yves/integral_mcp).
The MCP status tools read the existing OSC 7501 reports. The rest of the
interface adds session selection safeguards, output reading, waits, and
actions such as creating a window or sending input to a pane.

## One terminal tab per topic

A server socket identifies a server containing sessions. Each terminal tab
in this workflow owns a topic session. That session contains windows and
panes. The last focused terminal is never a default target for MCP actions.

The initialization response explains this model to the agent. `get_context`
returns the server socket, server PID, stable home session ID, session name,
topic, directory, launching pane when identifiable, and selected window and
pane. Every successful tool result includes the home context; targeted
results also identify the session, window and pane actually used.

A connection binds its home session once. The launching environment is
accepted only when `TMUX` identifies this exact socket and server process,
and `TMUX_PANE` belongs solely to the indicated session. A moved or shared
pane, a different server, or missing context does not cause a guess.

For an MCP application launched inside the topic's tmux pane, use:

```sh
/path/to/tmux -N -M
```

For an application launched elsewhere, explicitly identify the session:

```sh
/path/to/tmux -N -M -t topic-one
```

A quoted stable ID such as `-t '$0'` also works. Names are resolved once;
renaming the session does not redirect the connection. If the session
exits, the home ID stays fixed and ordinary operations fail until the client
reconnects or explicitly requests another session for that operation.

An unbound connection can discover sessions with `list_sessions` and bind
once with `bind_session`. It cannot accidentally create work in a session
chosen by global focus. An explicitly invalid startup target is reported
in `get_context`.

Optionally set a human-readable topic label using normal tmux options:

```sh
tmux set-option -t topic-one @topic 'Compiler performance investigation'
```

These are MCP subprocess launch commands, not background services to start
manually. EOF closes the MCP connection after replies drain. Ctrl+D sends
EOF when testing interactively. A newly built MCP client also handles
Ctrl+C/SIGINT by exiting with status 130, leaving sessions running.

## Launch an agent from any directory

After `make install`, change to your project and run:

```sh
cd /path/to/project
tmux-agent codex
tmux-agent codex resume
```

Each command is a separate invocation. Outside tmux, `tmux-agent` creates a
new session in that exact directory on a separate `tmux-agent` server,
with a name based on the directory and a unique suffix. It starts the
requested agent with native MCP bound to that session. The agent's main pane
closes when the agent exits; there is no leftover launcher shell to exit.
Other windows in the topic remain, and detaching leaves the topic running.
Use `tmux-agent --keep-shell codex resume` to explicitly keep a shell after
agent exit. Launching inside an existing shell returns to that caller as usual.

Inside tmux, it uses the verified current session without nesting tmux or
creating a different topic. A moved/shared pane or a server without native
MCP fails with an explanation before the agent starts. Existing servers
must already contain the MCP implementation; installing a binary does not
upgrade a running server.

The launcher names its tmux window and pane `agent-directory`, such as
`codex-perldev`. It also enables terminal titles for this session and makes
the terminal tab follow the selected tmux window. The configured OSC status
indicator is retained when using the documented title format. This also
applies when launching inside an existing session; other sessions' title
settings are unchanged.

For Codex, the initial name is a fallback. Once Codex publishes a task title,
the window follows that title: `⠧ Dumper | perldev` in the pane becomes
`Dumper` in the window and terminal tab. Updating a task through
`codex_tui.set_thread_title` reaches the window through the resulting pane
title update. The pane retains its full title, including its activity marker
and directory.

A native tmux format monitor follows Codex panes throughout the topic,
including task windows opened without the launcher. It normally notices a
change within a second (up to two seconds when a pane first appears).
Spinner-only changes are ignored. Each window follows its designated Codex
pane, so another pane cannot keep changing its name. Existing title-change
hooks are preserved. A manual window rename is kept until the next task-title
change; it does not disable title following. Claude Code, Gemini and custom
clients retain their initial launcher names.

To pin a particular window's name, turn off its title owner before renaming:

```sh
tmux -L tmux-agent set-window-option -t '@940' @tmux-agent-title-pane off
tmux -L tmux-agent rename-window -t '@940' 'my fixed name'
```

Replace `@940` and the server selection with your actual window and server.
A later `tmux-agent codex` launch in that window enables title following again.

The same launcher supports all three clients, which must be installed
separately:

```sh
tmux-agent codex resume
tmux-agent claude --resume
tmux-agent gemini --resume
```

Everything after the client command is forwarded as arguments, including
empty strings and quoted prompts. Use `tmux-agent --help` for launcher help,
or `tmux-agent codex --help` for the client's help. An absolute client path
also works. The launcher works both from the source checkout and alongside
the installed tmux binary. It requires Python 3.

Codex receives per-invocation `-c` MCP settings. Claude Code receives
[`--mcp-config`](https://code.claude.com/docs/en/mcp) with an inline server
configuration. Gemini receives a temporary
[`GEMINI_CLI_SYSTEM_SETTINGS_PATH`](https://geminicli.com/docs/reference/configuration/)
override containing the existing system settings plus this server.
Other system settings and MCP entries are retained. The temporary file
lasts for the client process and is removed on normal exit or a handled
error. Existing user and project settings files are not edited. Client
trust prompts and permission rules still apply.

Codex's MCP `-c` overrides currently select an embedded server instead of its
usual shared background server. A conversation still owned by the shared
server can therefore report "open in another app" through this launcher even
when plain `codex resume` can rejoin it. Ending the owning Codex conversation
allows transfer; the launcher does not delete locks or force other clients
to release active conversations. This remains a Codex integration limitation,
separate from the launcher cleanup change. If the previous instance has
closed but the warning remains, press `r` on Codex's warning screen to retry.
In the observed `codex-ai` case, retry succeeded without restarting tmux.
See [Codex's startup policy](https://github.com/openai/codex/blob/main/codex-rs/tui/src/daemon_startup.rs).

MCP standardizes the server protocol, not client configuration. Additional
clients can be registered in `$XDG_CONFIG_HOME/tmux-agent/clients.json`,
defaulting to `~/.config/tmux-agent/clients.json`. For example, for a client
that accepts an MCP JSON file through `--mcp-config`:

```json
{
  "other-agent": {
    "args": ["--mcp-config", "{mcp_config_file}"]
  }
}
```

Then use `tmux-agent other-agent args...`. Adapter `args` precede the user's
arguments. An optional `env` object sets client environment variables.
Placeholders are `{mcp_config}` (inline JSON with a `mcpServers` object),
`{mcp_config_file}` (the same JSON in a temporary file), `{mcp_command}`,
`{mcp_args}` (JSON argument array), `{socket}` and `{session_id}`. Values are
substituted once as literal strings, not evaluated as shell commands.
Unknown clients fail before creating a session, rather than running without
MCP. Built-in adapters take precedence over custom entries.

## Codex trial launcher

`scripts/codex-topic` is the compatibility entry point for launching Codex
inside an existing session. Prefer `tmux-agent codex` for new usage.
It launches Codex with a per-run `topic_tmux` MCP entry.
It checks the actual tmux server PID and the launching pane's session
membership, then pins the MCP command to that exact socket and stable
session ID. No global Codex configuration is changed. Other Codex arguments,
including `resume`, are forwarded normally.

From the tmux source checkout, start a session using the MCP-capable build
on a separate development socket:

```sh
./tmux -L mcp-codex new-session -A -s mcp-dev
```

To start a topic in a particular project, pass `-c /absolute/project` to
`new-session`. Then invoke `/absolute/tmux-checkout/scripts/codex-topic`
from inside that session. Codex inherits the project directory, and the
launcher locates the built tmux binary relative to its own script. Each
simultaneous topic needs a distinct session name.

Inside it, resume this conversation from its original working directory:

```sh
cd /path/to/your/tmux-checkout
./scripts/codex-topic resume
```

Select this conversation in the resume picker. The first check after resuming
is to call the `topic_tmux` server's `get_context` tool and confirm its socket,
home session and selected pane. This validates the real Codex integration
before using action tools. `scripts/codex-topic --check` shows Codex's parsed
MCP entry without starting an agent.

The launcher uses Codex's command-line configuration overrides. Its MCP tool
timeout is 330 seconds so the server's supported five-minute waits fit inside
it. It preserves the user's model and approval settings.

## Agent instructions and shell fallback

The MCP initialization instructions and tool descriptions teach the session
model to connected agents. Prefer these tools for tmux operations. Their
guards apply to MCP calls; an agent that invokes bare tmux commands through
a separate shell can still use tmux's ordinary implicit targeting.

For that fallback, use `get_context` first and pass both the reported socket
and an explicit stable session target. For example:

```sh
tmux -S /path/from/get_context new-window -d -t '$0:' -c /absolute/project
```

The socket chooses the server; the quoted `$0:` chooses the topic session
inside it. Do not infer either from whichever terminal was active last.

## Intentional cross-session work

A fixed home is a useful default, not a ban on working elsewhere. Most tools
accept an optional `session_id`. If it differs from home, also supply
`allow_cross_session: true`. Both fields are needed to choose another topic.
A window or pane must belong to the operation session.

For example, a `tools/call` request can deliberately create work elsewhere:

```json
{
  "name": "create_window",
  "arguments": {
    "session_id": "$1",
    "allow_cross_session": true,
    "cwd": "/absolute/project/directory",
    "name": "integration tests",
    "command": "make test"
  }
}
```

The home session remains unchanged. Linked windows and grouped sessions
require explicit cross-session opt-in when an operation affects other
sessions too. Server socket permissions still govern access. This targeting
guard does not restrict what an intentionally executed shell command can do.

## Tools

| Tool | Behaviour |
| --- | --- |
| `get_context` | Identify the home topic and selected window/pane |
| `bind_session` | Bind an unbound connection to a stable session ID |
| `list_sessions` | Discover sessions and their selected windows |
| `list_windows` | List windows in the operation session, defaulting to home |
| `list_panes` | List panes in an explicit window |
| `capture_pane` | Read rendered screen text and up to 1000 history lines |
| `get_program_status` | Read primary/subagent states, messages, heartbeat times, stale flags and a revision token |
| `read_output` | Read raw output after an opaque cursor, with explicit gap reporting |
| `wait_for_output` | Wait for literal text with a bounded timeout |
| `wait_for_status_change` | Wait for status, record removal, pane disappearance or working freshness to change |
| `send_input` | Send literal `text` followed by optional named `keys`, such as `Enter` or `C-c` |
| `create_window` | Create a detached window in the operation session |
| `create_pane` | Split an explicit pane horizontally or vertically, retaining selection |
| `select_window` | Select an explicit window in the operation session |
| `select_pane` | Select an explicit pane and its window |
| `move_window` | Move a window to an explicit `destination_session_id`, with cross-session opt-in |

Creation requires an absolute, accessible `cwd`. An invalid directory is
rejected before spawning. An optional `command` is intentionally a shell
command, just as with tmux's native creation commands. Omitting it starts
the configured shell/default command. An empty command creates an empty
pane. Names and directories are passed as values, without tmux format
expansion. Creation does not switch the user's selected window or pane.

`move_window` never overwrites a destination window. As in normal tmux,
moving the source session's last window destroys that source session; the
processes continue in the destination. Subsequent default operations on a
connection whose home was destroyed fail instead of selecting another topic.

Read-only server clients can discover and wait but cannot use action tools.
All keys are validated before any input is sent, so an invalid key cannot
leave partially sent text behind.

## Output cursors and waits

The first output reader or wait starts observation. A `read_output` call
without a cursor returns a cursor at the current end. Pass that cursor to later calls to retrieve only new bytes.
The journal retains the most recent 256 KiB per observed pane. It is enabled
lazily and freed when the pane is destroyed. It does not hold up tmux's
normal output processing or depend on the visible screen retaining text.

Results include `cursor`, `end_cursor`, `more`, `gap`, `lost_bytes`,
`data_base64` and an escaped human-readable `text`. The base64 field preserves
all raw terminal bytes, including control sequences, NUL and invalid UTF-8.
The default chunk is 64 KiB; `max_bytes` can request a smaller chunk. Loop
while `more` is true. If the journal evicts bytes before the requested
cursor, `gap` and `lost_bytes` make that loss explicit. Cursors identify the
server process and pane and are rejected on a different server or pane.
They continue across a respawn of the same logical pane.

`wait_for_output` accepts a literal `text` and optional cursor. With a cursor,
it searches the raw output since that position, including across read
chunks. Without a cursor, current rendered screen text also satisfies the
wait. A gap during an output wait returns a tool error rather than claiming
that text never occurred.

`wait_for_status_change` accepts the opaque `after` revision from a status
query. Without it, the current status is the baseline. Results distinguish
changes from timeouts and include the latest state, including `exists: false`
when the pane leaves the operation session or disappears.

Both waits accept `timeout_ms` between 0 and 300000, defaulting to 30000.
They do not block other MCP requests or the tmux event loop. Up to 16 waits
can be outstanding on one connection. Send a standard
`notifications/cancelled` notification with the request ID to cancel one;
cancellation has no response. Closing the connection releases waits too.

## Status resources and subscriptions

`resources/list` exposes context, the home session's aggregate agent status,
and each pane's agent status. The canonical URIs include server identity:

```text
tmux://server-123/context
tmux://server-123/sessions/0/status
tmux://server-123/sessions/0/panes/7/status
```

Use `resources/read`, `resources/subscribe` and `resources/unsubscribe`.
Updates use standard `notifications/resources/updated` notifications;
clients then read the resource. Catalog changes use
`notifications/resources/list_changed`. Explicit cross-session resource
queries use the same `session_id` and `allow_cross_session` fields.

Status includes primary and named subagents, optional messages and blocked
kinds, heartbeat timestamps in Unix seconds, and derived working `stale`
flags. Freshness follows the session's `@ps-stale-after`, defaulting to 60
seconds. Removal of an agent record changes the snapshot. A vanished pane
has `exists: false` and an empty status list.

Notifications are coalesced at 100 ms intervals and pause under output
backpressure. They describe current state, not an archival event log.
Each connection allows up to 32 resource subscriptions. Repeated reads
and subscriptions do not create duplicate resources.

## Validation and deployment

Run the socket-free protocol, scope, output and subscription suites:

```sh
make -j8 check
```

From an ordinary terminal, run the full private-server and PTY suite:

```sh
python3 regress/mcp-live.py ./tmux
```

The live suite uses its own temporary socket and two test sessions. It
checks that creation stays in the correct topic, intentional moves work,
input reaches a real shell, subscriptions and waits work, and EOF/SIGINT
leave sessions alive. It does not use the default server.

Installing the new binary does not replace any running server. Use matching
client/server builds on a separate socket while developing. Do not restart
a server holding work merely to run the tests.

Implementation targets and validation status are tracked in [MCP-PLAN.md](MCP-PLAN.md).

## Built-in discovery

`tools/list` describes every parameter with examples and publishes an
`outputSchema` for each successful `structuredContent` result. Tool failures
use `isError: true` and text; they do not contain a success-shaped result.
Every successful tool result includes the fixed connection context.

`resources/list` includes `tmux://server-PID/help`, a `text/markdown` copy of
this manual compiled into the binary. It is available before session binding
and needs no source checkout at runtime.

`prompts/list` and `prompts/get` expose `inspect_topic`, `run_in_topic` and
`move_between_topics`. These argument-free workflow templates guide topic
selection, monitoring and deliberate cross-session work. Retrieving a prompt
only returns instructions; it performs no actions.
