# What you can do with the tmux MCP interface

This guide is for people using or evaluating the MCP features in this
branch. It describes the jobs the interface can do, shows what you might
ask an agent, and explains the data returned by each group of tools.

For installation, client configuration, exact limits, and protocol details,
see [MCP.md](MCP.md). For work still to be done, see
[MCP-PLAN.md](MCP-PLAN.md#remaining-feature-audit).

## Contents

- [What can I ask my agent to do?](#what-can-i-ask-my-agent-to-do)
- [Starting an agent](#starting-an-agent)
- [Sessions, windows, and panes](#sessions-windows-and-panes)
- [How to read the examples](#how-to-read-the-examples)
- [Finding the right place to work](#finding-the-right-place-to-work)
- [Reading terminal output](#reading-terminal-output)
- [Checking what agents are doing](#checking-what-agents-are-doing)
- [Waiting for something to happen](#waiting-for-something-to-happen)
- [Starting work and sending input](#starting-work-and-sending-input)
- [Selecting and moving windows](#selecting-and-moving-windows)
- [Following status changes through resources](#following-status-changes-through-resources)
- [Built-in help and workflow prompts](#built-in-help-and-workflow-prompts)
- [Putting the tools together](#putting-the-tools-together)
- [Errors and current limitations](#errors-and-current-limitations)
- [Where the status information comes from](#where-the-status-information-comes-from)

## What can I ask my agent to do?

These are example requests you can give an agent connected to this tmux
server. The wording is yours to choose; the tool names show how the agent
can carry out the request.

| What you want | Example request | Tools or features involved |
| --- | --- | --- |
| Check where the agent will work | "Which tmux session are you connected to?" | `get_context` |
| See the other topics on this server | "List the project sessions and their windows." | `list_sessions`, `list_windows` |
| Inspect a split window | "Show me the panes in my test window." | `list_panes` |
| See what is on a terminal screen | "Read the test pane, including the last 100 history lines." | `capture_pane` |
| Follow output without rereading the screen | "Keep track of new output from the build." | `read_output` and a cursor |
| Check agent activity | "Which agents are working, blocked, or finished?" | `get_program_status` |
| Wait for output | "Wait up to 30 seconds for the service's ready message." | `wait_for_output` |
| Wait for an agent's state to change | "Tell me when the reviewer stops working or needs input." | `wait_for_status_change` |
| Start a separate job | "Open a test window in this project without switching me to it." | `create_window` |
| Split an existing window | "Add a shell beside the test pane." | `create_pane` |
| Type into a program | "Send this command to the shell and press Enter." | `send_input` |
| Interrupt a program | "Send Ctrl+C to the test pane." | `send_input` with `C-c` |
| Bring a result into view | "Switch this topic to the test window." | `select_window`, `select_pane` |
| Move work between topics | "Move this window to the documentation session." | `move_window` with an explicit destination |
| Follow status changes | "Watch this topic's agent status while I do something else." | Status resources and subscriptions |
| Find out how the tools work | "Read the built-in help and list the workflow prompts." | Help resource, tool schemas, prompts |

The interface has 16 tools. The sections below cover all of them, along
with resources, notifications, and workflow prompts.

## Starting an agent

After installing this branch, start from the directory you want to work in:

```sh
cd /home/demerphq/git_tree/perldev
tmux-agent codex resume
```

Outside tmux, the launcher creates a topic session in that directory and
sets up the agent's MCP connection. Inside tmux, it uses the verified current
session. The initial window and terminal tab use a name such as
`codex-perldev`. When Codex publishes a task title, the tmux window and
terminal tab follow it: `⠧ Dumper | perldev` in the pane gives the window
name `Dumper`. Spinner changes are ignored. The launcher also supports
`claude` and `gemini`; those clients retain their initial launcher names.

A new topic's main pane ends when its agent exits. Other windows you created
in that topic can keep running. Use `tmux-agent --keep-shell codex resume`
if you want a shell to remain in the main pane too.

The [setup reference](MCP.md#launch-an-agent-from-any-directory) covers
other clients and the current Codex resume limitation.

## Sessions, windows, and panes

In this workflow, one terminal tab corresponds to one **tmux session**.
A session contains windows, and each window contains one or more panes.
A pane is the individual terminal in which a shell or program runs.

```text
tmux server: /tmp/tmux-1000/tmux-agent
  session $0: perldev
    window @0: codex-perldev
      pane %0: the agent
    window @2: tests
      pane %7: a test shell
  session $1: docs
    window @3: notes
      pane %8: another shell
```

The socket path identifies the server. It does not identify a topic. The
IDs identify objects within that server:

| ID | Identifies | How it differs from a name or position |
| --- | --- | --- |
| `$0` | A session | Renaming the session does not change its ID |
| `@2` | A window | Window number 1 in a session is an index, not this ID |
| `%7` | A pane | Moving focus to a different pane does not change this ID |

The MCP connection has a fixed **home session**. Switching terminal tabs
or selecting another window does not move that home. This is what keeps
"open a test window" tied to the topic you started the agent in.

Working in another session is supported. The agent must explicitly choose
that session and set `allow_cross_session: true`. Moving a window also
requires a destination session. These checks prevent an accidental change
of topic; they do not stop a deliberately executed shell command from doing
whatever the user's normal shell permissions allow.

## How to read the examples

The examples use the imaginary server and IDs above. Paths, timestamps,
revisions, and cursors are illustrative. A real agent must use the IDs and
opaque tokens returned by its own connection.

A tool-call example shows the tool name and its arguments:

```json
{"name": "get_context", "arguments": {}}
```

This is what an MCP client puts in a `tools/call` request. You normally ask
your agent in plain language rather than typing this JSON. For someone
writing a client, the complete request looks like this:

```json
{
  "jsonrpc": "2.0",
  "id": 1,
  "method": "tools/call",
  "params": {"name": "get_context", "arguments": {}}
}
```

Successful tool data is in `result.structuredContent`. The result also has
`isError: false` and a text content item containing the same data as JSON.
The guide shows the structured data once, without repeating that text copy.

Two shared objects help explain where a result came from:

| Object | Meaning |
| --- | --- |
| `context` | The connection's fixed home and the current selection there |
| `target` | The session, window, and pane actually used by this operation |

Every successful tool result includes `context`. Most operations also
include `target`; `list_sessions` has no single target, and a status wait
can report a vanished pane without one. Later result examples omit these
shared objects unless they are needed to explain the operation. The JSON
blocks remain valid JSON, but these shortened results are not complete
wire responses.

### The connection context

`get_context` returns fields like these:

```json
{
  "server_pid": 12345,
  "server_socket": "/tmp/tmux-1000/tmux-agent",
  "bound": true,
  "scope_source": "explicit startup target",
  "writable": true,
  "home_session_id": "$0",
  "session_exists": true,
  "launch_directory": "/home/demerphq/git_tree/perldev",
  "session_name": "perldev",
  "session_directory": "/home/demerphq/git_tree/perldev",
  "topic": "perldev",
  "selected_window_id": "@0",
  "selected_window_name": "codex-perldev",
  "selected_pane_id": "%0"
}
```

`get_context` also includes a `context` copy of these fields, as other tools
do. That repeated object is omitted above.

| Fields | What to look for |
| --- | --- |
| `server_pid`, `server_socket` | Which running server this connection uses |
| `bound`, `home_session_id` | Whether a home has been chosen, and its stable ID |
| `scope_source` | How the home was chosen; `origin_pane` is also present when inferred from the launching pane |
| `session_exists` | Whether home still exists; a deleted home is not replaced by another session |
| `writable` | Whether this client can use action tools |
| `launch_directory` | Where the MCP client was launched, when known |
| `session_name`, `session_directory`, `topic` | Home's current name, directory, and optional `@topic` label |
| `selected_window_id`, `selected_window_name`, `selected_pane_id` | What is currently selected in home |

An unbound connection has `bound: false` and no home ID. A connection whose
home was deleted retains that ID but reports `session_exists: false`.
Optional fields can be absent; absence is not an empty string or a new ID.
An invalid startup target can also produce a `scope_error` explanation.

### The actual target

An operation on the test pane might include:

```json
{
  "session_id": "$0",
  "session_name": "perldev",
  "window_id": "@2",
  "window_name": "tests",
  "window_index": 1,
  "pane_id": "%7"
}
```

A session-only target has just the session fields. A window target adds the
window fields. A pane target adds `pane_id`. This lets a person or client
check the result without guessing from the agent's current screen.

## Finding the right place to work

### List sessions: `list_sessions`

```json
{"name": "list_sessions", "arguments": {}}
```

Result fields:

```json
{
  "sessions": [
    {
      "id": "$0",
      "name": "perldev",
      "directory": "/home/demerphq/git_tree/perldev",
      "topic": "perldev",
      "attached": 1,
      "windows": 2,
      "selected_window": "@0"
    },
    {
      "id": "$1",
      "name": "docs",
      "directory": "/home/demerphq/git_tree/docs",
      "topic": "Documentation",
      "attached": 1,
      "windows": 1,
      "selected_window": "@3"
    }
  ]
}
```

`attached` counts terminal clients attached to the session. `windows` counts
its window links. `topic` uses the session's `@topic` option when set,
otherwise its name. `selected_window` can be absent if no window is selected.
This tool discovers sessions on this server, not on every tmux server on
the machine.

### Bind an unbound connection: `bind_session`

```json
{"name": "bind_session", "arguments": {"session_id": "$0"}}
```

The result has the same shape as `get_context`, with `bound: true` and the
chosen home ID. The launcher normally does this setup for you. Binding can
choose the initial home; it cannot redirect a connection to a different
home afterward.

### List windows: `list_windows`

```json
{"name": "list_windows", "arguments": {}}
```

Result fields:

```json
{
  "windows": [
    {"id": "@0", "name": "codex-perldev", "index": 0, "selected": true},
    {"id": "@2", "name": "tests", "index": 1, "selected": false}
  ]
}
```

The default is home. Use `id` to address a window later; `index` is its
position within this session.

### List panes: `list_panes`

```json
{"name": "list_panes", "arguments": {"window_id": "@2"}}
```

Result fields:

```json
{
  "panes": [
    {"id": "%7", "title": "test shell", "active": true, "width": 100, "height": 30}
  ]
}
```

The title belongs to the pane and can differ from the window name. `active`
means selected within that window, not necessarily visible in the terminal
tab you are looking at. Width and height are in terminal cells.

## Reading terminal output

There are two ways to read a pane, for different jobs:

| Tool | Best for | What it returns |
| --- | --- | --- |
| `capture_pane` | "What does this screen say?" | Rendered text from the screen and optional retained history |
| `read_output` | "What new bytes arrived since last time?" | A chunk of the output stream and a cursor for the next read |

### Read the screen: `capture_pane`

```json
{"name": "capture_pane", "arguments": {"pane_id": "%7", "history_lines": 100}}
```

Result fields:

```json
{"pane_id": "%7", "text": "All tests successful.\nResult: PASS\n$\n"}
```

`history_lines` is the number of history lines before the visible screen
to include, from 0 to 1000. The visible screen is included too. This is
rendered terminal text; it is not a replay of the original control sequences
or a record of everything a program has ever printed.

### Start following output: `read_output`

First obtain a cursor:

```json
{"name": "read_output", "arguments": {"pane_id": "%7"}}
```

Result fields:

```json
{
  "cursor": "12345:%7:0",
  "end_cursor": "12345:%7:0",
  "data_base64": "",
  "text": "",
  "bytes": 0,
  "more": false,
  "gap": false,
  "lost_bytes": "0"
}
```

This starts observation at the current end. It does not replay output that
was printed before observation began. Use `capture_pane` for what is already
on the screen.

After the program prints `ready` followed by a carriage return and newline:

```json
{
  "name": "read_output",
  "arguments": {"pane_id": "%7", "cursor": "12345:%7:0", "max_bytes": 4096}
}
```

Result fields:

```json
{
  "cursor": "12345:%7:7",
  "end_cursor": "12345:%7:7",
  "data_base64": "cmVhZHkNCg==",
  "text": "ready\\r\\n",
  "bytes": 7,
  "more": false,
  "gap": false,
  "lost_bytes": "0"
}
```

| Field | Meaning |
| --- | --- |
| `cursor` | Where the next read should start; pass this returned value back unchanged |
| `end_cursor` | The current end of the observed stream |
| `data_base64` | The exact terminal bytes, encoded as base64 |
| `text` | An escaped display of those bytes, helpful for people reading a result |
| `bytes` | How many raw bytes this chunk contains |
| `more` | Whether more data remains after this chunk |
| `gap`, `lost_bytes` | Whether requested bytes were already evicted, and how many |

The `text` field above contains visible backslash escapes; decode
`data_base64` when exact bytes matter. Binary output and escape sequences
can be present. `lost_bytes` is a decimal **string**, so large byte counts
can be represented exactly.

Keep reading with each returned cursor while `more` is true. If `gap` is
true, some output was lost; do not describe the stream as complete. The
journal holds the most recent 256 KiB per observed pane, with reads of up
to 64 KiB. Cursors belong to a particular server process and pane. Their
spelling is an implementation detail, even though these examples look
readable.

## Checking what agents are doing

### Read reported state: `get_program_status`

```json
{"name": "get_program_status", "arguments": {"pane_id": "%7"}}
```

Result fields:

```json
{
  "exists": true,
  "pane_id": "%7",
  "statuses": [
    {
      "id": "",
      "state": "working",
      "app": "codex",
      "message": "Running the test suite",
      "title": "Test run",
      "progress": "25",
      "time": 1795953600,
      "stale": false
    },
    {
      "id": "reviewer",
      "state": "blocked",
      "app": "codex",
      "message": "May I run the integration tests?",
      "kind": "permission",
      "time": 1795953601,
      "stale": false
    }
  ],
  "revision": "8a12bcd034ef5678"
}
```

Each entry is one OSC 7501 report. An empty `id` identifies the primary
agent in the pane; a nonempty ID identifies a subagent. Optional fields are
included only when reported. `progress` is a string, not a JSON number.

| State | What the program reports |
| --- | --- |
| `idle` | It is idle |
| `working` | It is doing work |
| `blocked` | It needs something before it can continue |
| `done` | It has finished its reported work |
| `error` | It encountered an error |

For a blocked report, `kind` can explain whether it needs permission, an
answer, or authentication. `time` is the last report time in Unix seconds.
`stale: true` means a **working** record has gone longer than the configured
freshness interval without another report; it does not prove the process
has hung. The interval is normally 60 seconds, set by `@ps-stale-after`.

The `revision` identifies this snapshot. Save it if you want to wait for a
change. A cleared record disappears from `statuses`; `clear` is not a
state entry returned to the client.

A shell or program that sends no status reports can have an empty
`statuses` array while still running. The MCP server does not infer progress
from the amount of terminal output. Likewise, `done` is a program's report,
not an exit status measured by a command-running tool.

## Waiting for something to happen

A wait leaves tmux and other MCP requests free to run. It returns when its
condition is met or its timeout expires. Both wait tools default to 30
seconds and accept a maximum of five minutes.

### Wait for a literal message: `wait_for_output`

```json
{
  "name": "wait_for_output",
  "arguments": {
    "pane_id": "%7",
    "cursor": "12345:%7:0",
    "text": "ready",
    "timeout_ms": 30000
  }
}
```

Result fields:

```json
{"matched": true, "timed_out": false, "cursor": "12345:%7:7"}
```

A timeout instead has `matched: false` and `timed_out: true`. With a cursor,
the search covers raw output since that position. Without one, the current
rendered screen can also satisfy the wait. The text is a literal substring,
not a regular expression. If required output is evicted while waiting, the
tool reports a gap error rather than claiming the text never appeared.

A match proves that the text was found. It does not prove a process exited,
and a marker written in a shell command can match the terminal's echo of
that command before it runs. Choose the condition with that in mind.

The returned cursor points to the current output end. Keep the cursor from
**before** the wait if you also want to read the bytes that arrived while
waiting. Otherwise you could skip past output you have not read yet.

### Wait for reported state to change: `wait_for_status_change`

```json
{
  "name": "wait_for_status_change",
  "arguments": {"pane_id": "%7", "after": "8a12bcd034ef5678", "timeout_ms": 30000}
}
```

The result is a fresh status snapshot, with two extra fields:

```json
{
  "exists": true,
  "pane_id": "%7",
  "statuses": [],
  "revision": "62c091aef114c028",
  "changed": true,
  "timed_out": false
}
```

Here the records were cleared. A new report, changed freshness, or pane
removal can also cause a change. If `after` is omitted, the current snapshot
becomes the starting point. A timeout returns `changed: false`,
`timed_out: true`, and the latest snapshot.

When the pane disappears or leaves the operation session, the result
instead looks like this, without a `target` object:

```json
{
  "exists": false,
  "session_id": "$0",
  "pane_id": "%7",
  "statuses": [],
  "revision": "61c091aef114c017",
  "changed": true,
  "timed_out": false
}
```

### Cancel a wait

A client can cancel an outstanding wait using its request ID:

```json
{
  "jsonrpc": "2.0",
  "method": "notifications/cancelled",
  "params": {"requestId": 17}
}
```

This cancels request 17, not pane 17. Cancellation has no response. Closing
the MCP connection also releases its waits, without closing the panes.

## Starting work and sending input

### Open a detached window: `create_window`

```json
{
  "name": "create_window",
  "arguments": {
    "cwd": "/home/demerphq/git_tree/perldev",
    "name": "tests",
    "command": "/bin/sh"
  }
}
```

Result fields:

```json
{
  "created": true,
  "target": {
    "session_id": "$0",
    "session_name": "perldev",
    "window_id": "@2",
    "window_name": "tests",
    "window_index": 1,
    "pane_id": "%7"
  }
}
```

Creation happens in home unless another session is explicitly chosen.
It does not switch the selected window. The returned IDs are how the agent
finds the new terminal again.

`cwd` must be an accessible absolute directory. `command` is intentionally
run as a shell command. Omit it to use tmux's configured default command or
shell. An empty `command` creates an empty pane; it does not start a shell.
An optional `name` sets the window name.

### Split a pane: `create_pane`

```json
{
  "name": "create_pane",
  "arguments": {
    "pane_id": "%7",
    "cwd": "/home/demerphq/git_tree/perldev",
    "direction": "horizontal",
    "command": "/bin/sh"
  }
}
```

Result fields:

```json
{
  "created": true,
  "target": {
    "session_id": "$0",
    "session_name": "perldev",
    "window_id": "@2",
    "window_name": "tests",
    "window_index": 1,
    "pane_id": "%9"
  }
}
```

The target names the **new** pane, `%9`, rather than the pane you split.
A horizontal split puts panes side by side; a vertical split stacks them.
The existing selection is retained. The split needs enough space in the
window to succeed.

### Send text or keys: `send_input`

```json
{
  "name": "send_input",
  "arguments": {"pane_id": "%7", "text": "make test", "keys": ["Enter"]}
}
```

Result fields:

```json
{"sent": true}
```

The text is queued literally, then the named keys are queued in order.
Without `Enter`, the text need not submit a shell command. The MCP tool
does not interpret shell syntax itself; the receiving shell or program
interprets what you type into it.

To interrupt the program:

```json
{"name": "send_input", "arguments": {"pane_id": "%7", "keys": ["C-c"]}}
```

Other examples include `Tab`, `Escape`, and `Up`. Every named key is
validated before any input is sent. `sent: true` means input was queued;
it does not prove the application read it or that a command succeeded.

## Selecting and moving windows

### Select a window or pane: `select_window`, `select_pane`

```json
{"name": "select_window", "arguments": {"window_id": "@2"}}
```

```json
{"name": "select_pane", "arguments": {"pane_id": "%7"}}
```

For example, selecting the pane returns these fields:

```json
{
  "selected": true,
  "target": {
    "session_id": "$0",
    "session_name": "perldev",
    "window_id": "@2",
    "window_name": "tests",
    "window_index": 1,
    "pane_id": "%7"
  }
}
```

Both tools return `selected: true` and a `target`. Selecting a pane also selects
its window in the operation session. These actions change the session's
selection, so people attached to that session can see the change. They do
not bring a GNOME Terminal tab to the front or move the MCP connection's
home.

### Move a window to another topic: `move_window`

```json
{
  "name": "move_window",
  "arguments": {
    "window_id": "@2",
    "destination_session_id": "$1",
    "allow_cross_session": true
  }
}
```

Result fields:

```json
{
  "moved": true,
  "source_session_id": "$0",
  "target": {
    "session_id": "$1",
    "session_name": "docs",
    "window_id": "@2",
    "window_name": "tests",
    "window_index": 1
  }
}
```

The returned `context.home_session_id` is still `$0`; `target.session_id`
is now `$1`. Moving the window does not move the MCP connection. Its panes
and programs continue in the destination.

No destination window is overwritten. Moving a session's last window
removes the source session, just as ordinary tmux does. If that was home,
subsequent default operations fail instead of choosing another home.

To operate on the moved pane later, name its new session as well:

```json
{
  "name": "capture_pane",
  "arguments": {"pane_id": "%7", "session_id": "$1", "allow_cross_session": true}
}
```

The same two fields allow intentional reads, input, or creation in another
topic. If the source of a move is itself outside home, include its
`session_id` along with `destination_session_id` and the flag. Linked
windows and grouped sessions need the explicit fields too when a mutation
would affect other sessions.

## Following status changes through resources

Resources provide readable snapshots that clients can subscribe to. They
are useful for a status display or an agent that wants to watch a topic.
They do not stream terminal output; use `read_output` for that.

A `resources/list` result includes entries like these:

```json
{
  "resources": [
    {"uri": "tmux://server-12345/context", "name": "Topic context", "mimeType": "application/json"},
    {"uri": "tmux://server-12345/help", "name": "Native MCP help", "mimeType": "text/markdown"},
    {"uri": "tmux://server-12345/sessions/0/status", "name": "Topic agent status", "mimeType": "application/json"},
    {"uri": "tmux://server-12345/sessions/0/panes/7/status", "name": "Pane agent status", "mimeType": "application/json"}
  ]
}
```

This list is shortened: the example session's other pane also has an entry.
Discover the URIs from the server rather than constructing them from a
session name. Server PID and numeric session/pane IDs appear in the URI;
the `$` and `%` prefixes used in tool arguments do not.

### Read a resource

This example is an MCP method and its parameters, rather than a tool call:

```json
{
  "method": "resources/read",
  "params": {"uri": "tmux://server-12345/sessions/0/status"}
}
```

If the session disappeared before the read, the method's result wraps
that snapshot like this:

```json
{
  "contents": [
    {
      "uri": "tmux://server-12345/sessions/0/status",
      "mimeType": "application/json",
      "text": "{\"exists\":false,\"session_id\":\"$0\",\"panes\":[]}"
    }
  ]
}
```

Here `text` is a string containing JSON. When the session exists, an
aggregate has this shape after parsing that string:

```json
{
  "exists": true,
  "session_id": "$0",
  "session_name": "perldev",
  "selected_window_id": "@0",
  "panes": [
    {
      "exists": true,
      "target": {
        "session_id": "$0",
        "session_name": "perldev",
        "window_id": "@2",
        "window_name": "tests",
        "window_index": 1,
        "pane_id": "%7"
      },
      "pane_id": "%7",
      "statuses": [],
      "revision": "62c091aef114c028"
    }
  ]
}
```

That snapshot is shortened to one pane. A real aggregate includes each
pane in the session. Each entry has the same status shape as
`get_program_status`, without a tool-result `context` wrapper. A pane
resource returns just that pane's snapshot. A context resource returns
connection context directly. The help resource returns Markdown text.

### Subscribe to changes

```json
{
  "method": "resources/subscribe",
  "params": {"uri": "tmux://server-12345/sessions/0/status"}
}
```

The subscription request returns an empty result object. When the resource
changes, the server sends a notification:

```json
{
  "jsonrpc": "2.0",
  "method": "notifications/resources/updated",
  "params": {"uri": "tmux://server-12345/sessions/0/status"}
}
```

The notification says **which resource changed**, not its new contents.
Read that resource again to get the current snapshot. Stop watching with
`resources/unsubscribe` and the same `uri`. A
`notifications/resources/list_changed` notification instead means the
resource catalog changed, for example when a pane was added.

These are current-state updates, not a record of every transition. Updates
are coalesced at 100 ms intervals. A session that disappears reports
`exists: false`, its `session_id`, and an empty `panes` array. A vanished
pane reports `exists: false`, its session/pane IDs, and empty `statuses`.
Cross-session resource requests need `session_id` and
`allow_cross_session`, just like tools.

## Built-in help and workflow prompts

`tools/list` describes the parameters and successful result schema for each
tool. For example, this is a shortened entry for `get_context`:

```json
{
  "name": "get_context",
  "description": "Identify the server, home topic session, origin pane and current window; call this first",
  "inputSchema": {
    "type": "object",
    "additionalProperties": false,
    "properties": {},
    "required": []
  },
  "annotations": {
    "readOnlyHint": true,
    "destructiveHint": false,
    "openWorldHint": false
  }
}
```

Here the empty `properties` and `required` values mean the tool takes no
arguments. Other tools describe their arguments there. The full entry also
has an `outputSchema` describing the successful result, including the shared
context and target structures. It is omitted above to keep the example
readable. The annotations help clients distinguish inspection from actions;
the server still checks the actual operation and target.

The help resource contains the [usage reference](MCP.md) compiled into the
binary, so the agent can read it without a source checkout.

`prompts/list` describes three argument-free workflow templates:

| Prompt | What it guides the agent through |
| --- | --- |
| `inspect_topic` | Check home, list windows and panes, and summarize status |
| `run_in_topic` | Create detached work in the right directory and follow its output |
| `move_between_topics` | Identify source and destination IDs before moving a window |

A prompt descriptor has this shape:

```json
{
  "name": "inspect_topic",
  "description": "Inspect the bound topic without changing it",
  "arguments": []
}
```

Retrieve the template with:

```json
{"method": "prompts/get", "params": {"name": "inspect_topic"}}
```

The response contains a message the client can give to the agent:

```json
{
  "description": "Inspect the bound topic without changing it",
  "messages": [
    {
      "role": "user",
      "content": {
        "type": "text",
        "text": "Call get_context first. Report the fixed home session and whether it exists. If unbound, list_sessions and ask which stable session ID to bind. Otherwise list_windows, list_panes and get_program_status for home. Summarize windows, panes and agent states without changing selection or sending input."
      }
    }
  ]
}
```

The `text` is the workflow's instructions. Retrieving it does not execute
those instructions, start a command, or select a window. The client and
agent decide how to use it.

## Putting the tools together

### Start a test run and keep its output

You might ask: "Run the tests in a separate window, keep my current window
selected, and show me new output."

1. Read `get_context` and check home.
2. Use `create_window` in the project directory with `command: "/bin/sh"`.
3. Save the returned pane ID, then call `read_output` without a cursor.
4. Send `make test` and `Enter` with `send_input`.
5. Read chunks using the saved cursor, passing each new cursor to the next
   read. Use `wait_for_output` for a suitable test-run message if needed.
6. Use `capture_pane` when you want a screen view, or `select_window` when
   you want to see the terminal yourself.

Starting observation before typing the command avoids losing an early
burst of output. Starting a command directly in `create_window` is also
supported, but it can print output before the first reader starts observing.
The API does not yet return a command's exit code; the agent must not turn
an output match or `sent: true` into an unsupported claim of success.

### Watch for an agent that needs input

You might ask: "Watch the reviewer and tell me when it needs an answer."

Read its pane's status, save the revision, and wait for a change. Check the
returned state and message each time. A changed snapshot might mean a
report was cleared or became stale, rather than a request for input. After
a timeout, use the latest revision for the next wait if you want to keep
watching. A subscription is another option if the client supports it.

### Move a test window to another topic

You might ask: "Move the test window to docs, then leave this agent working
in the original project."

Find the two sessions with `list_sessions`, identify the source window,
and call `move_window` with the explicit destination and cross-session
flag. Check `target` for where the window went and `context` for the agent's
unchanged home. Future calls on the moved pane must name its new session.

## Errors and current limitations

There are two kinds of failure to distinguish.

A valid tool call can fail because its target is missing, belongs to another
session, or cannot be used by this client. The tool result contains text
and `isError: true`, without successful `structuredContent`:

```json
{
  "content": [
    {"type": "text", "text": "Target belongs to another session; specify its session_id and allow_cross_session=true"}
  ],
  "isError": true
}
```

Malformed arguments instead produce a JSON-RPC error. For example, passing
a session name where a stable `$ID` is required produces a response like:

```json
{
  "jsonrpc": "2.0",
  "id": 17,
  "error": {"code": -32602, "message": "Invalid tool or arguments"}
}
```

Neither case is a reason to silently choose another pane or session.
Rediscover IDs or correct the request. A read-only MCP client can inspect
and wait, but action tools fail.

Some useful features are still outside the current API:

| Not yet provided | What is available today |
| --- | --- |
| Create, rename, or close sessions through MCP | Discover and bind existing sessions; ordinary tmux commands still exist |
| Run a command and return its exit status | Create a pane/window, send input, read output, and observe reported status |
| Search arbitrary retained history or request line ranges | Capture up to 1000 history lines and read observed raw bytes |
| Resize or close panes/windows through dedicated tools | Create, select, and move supported objects |
| Control the terminal application's tabs | Set tmux selection and launcher titles; no GNOME tab-management API is exposed |
| Recover output from before observation began | Read whatever is still visible or retained in screen history |
| A socket or HTTP MCP endpoint | MCP uses stdio; its tmux client uses the ordinary tmux server socket |

The [reference](MCP.md) lists size limits, pending-wait and subscription
limits, client configuration, and the known Codex resume issue. The API is
self-describing through MCP discovery, but not every MCP client presents
resources, subscriptions, or prompts in the same way.

## Where the status information comes from

This work builds on [upstream tmux](https://github.com/tmux/tmux) and
[Matt Koscica's (atomicstack) OSC 7501 program-status branch](https://github.com/atomicstack/tmux/tree/feat/osc-7501-program-status).
Matt's work supplies the status reports used by the MCP status tools.

The native MCP interface, fixed home-session behavior, output tools,
workflow prompts, and agent launcher were added in
[`yves/integral_mcp`](https://github.com/atomicstack/tmux/tree/yves/integral_mcp).
See [MCP.md](MCP.md#credits-and-starting-point) for the starting point and
[MCP-PLAN.md](MCP-PLAN.md) for implementation and validation notes.
