/*
 * Self-description for the native MCP interface.
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted.
 * THE SOFTWARE IS PROVIDED "AS IS" WITHOUT WARRANTY OF ANY KIND.
 */
#include <sys/types.h>
#include <stdlib.h>
#include <string.h>

#include "tmux.h"
#include "mcp-docs.h"
#include <mcp-help.h>

const char *
mcp_help_text(void)
{
	return (mcp_help);
}

struct mcp_argument_doc {
	const char *name;
	const char *description;
	const char *examples;
};

static const struct mcp_argument_doc argument_docs[] = {
	{ "session_id", "Stable $session ID. Omit to use this connection's fixed home; another session also requires allow_cross_session=true.", "[\"$0\"]" },
	{ "allow_cross_session", "Explicit intent for another topic. Does not change home. Linked-window and grouped-session mutations also require this and an explicit session_id.", "[false,true]" },
	{ "window_id", "Stable @window ID from list_windows. It must belong to the operation session; this is not a window index or name.", "[\"@2\"]" },
	{ "pane_id", "Stable %pane ID from list_panes or a creation result. It must belong to the operation session; this is not a pane index.", "[\"%7\"]" },
	{ "history_lines", "Number of retained history lines before the visible screen to include. Default 0; maximum 1000. Output is rendered text, not raw terminal bytes.", "[0,100]" },
	{ "cursor", "Opaque raw-output cursor previously returned for this exact server process and pane. Never construct one or reuse another pane's cursor.", NULL },
	{ "max_bytes", "Maximum raw bytes to return in this chunk, default 65536. Pass the returned cursor again while more=true; check gap and lost_bytes.", "[4096,65536]" },
	{ "timeout_ms", "Maximum wait in milliseconds, default 30000. Zero checks immediately; maximum 300000. A timeout does not imply process failure or completion.", "[0,30000]" },
	{ "after", "Opaque revision returned by get_program_status. Wait for a different revision; omit to establish the current state as baseline.", NULL },
	{ "text", "Literal UTF-8 text, without shell or tmux-format expansion.", "[\"ready\"]" },
	{ "keys", "Named keys sent after text, in order. Every key is validated before anything is queued. Enter submits a shell line; C-c interrupts the pane's program.", "[[\"Enter\"],[\"C-c\"]]" },
	{ "cwd", "Accessible absolute directory for the new process. Relative or inaccessible paths are rejected instead of choosing a fallback.", "[\"/absolute/project\"]" },
	{ "command", "Shell command to start, intentionally executed by tmux. Omit for the configured default command/shell; an empty string creates an empty pane.", "[\"make test\",\"\"]" },
	{ "name", "Literal name for the new window. Omit for tmux's default naming. Creation stays detached and does not select the window.", "[\"tests\"]" },
	{ "direction", "Split orientation: horizontal places panes side by side; vertical stacks them. Defaults to horizontal.", "[\"horizontal\",\"vertical\"]" },
	{ "destination_session_id", "Explicit $session ID to receive the moved window; requires allow_cross_session=true. Moving the last window destroys the source session, not its processes.", "[\"$1\"]" }
};

void
mcp_describe_input(const char *tool, cJSON *schema)
{
	cJSON *properties = cJSON_GetObjectItemCaseSensitive(schema, "properties");
	cJSON *property, *items;
	const char *description;
	u_int i;

	cJSON_ArrayForEach(property, properties) {
		for (i = 0; i < nitems(argument_docs); i++) {
			if (strcmp(property->string, argument_docs[i].name) != 0)
				continue;
			description = argument_docs[i].description;
			if (strcmp(property->string, "text") == 0) {
				if (strcmp(tool, "wait_for_output") == 0)
					description = "Literal substring to await, not a regular expression. With cursor, search raw output since that cursor; otherwise also inspect the current rendered screen.";
				else
					description = "Literal bytes to queue to the pane before keys. No shell evaluation by MCP and no automatic Enter; include keys=[Enter] to submit a shell command.";
			}
			if (strcmp(property->string, "cursor") == 0 && strcmp(tool, "read_output") == 0)
				description = "Opaque cursor from an earlier read of this pane. Omit to start observation at the current end without replaying existing bytes. Check gap before treating output as complete.";
			if (strcmp(property->string, "session_id") == 0 && strcmp(tool, "bind_session") == 0)
				description = "Stable $session ID selected from list_sessions. Binds an unbound connection once; cannot redirect an existing home.";
			cJSON_AddStringToObject(property, "description", description);
			if (argument_docs[i].examples != NULL)
				cJSON_AddItemToObject(property, "examples", cJSON_Parse(argument_docs[i].examples));
			break;
		}
		if (strcmp(property->string, "history_lines") == 0)
			cJSON_AddNumberToObject(property, "default", 0);
		else if (strcmp(property->string, "timeout_ms") == 0)
			cJSON_AddNumberToObject(property, "default", 30000);
		else if (strcmp(property->string, "max_bytes") == 0)
			cJSON_AddNumberToObject(property, "default", 65536);
		else if (strcmp(property->string, "allow_cross_session") == 0)
			cJSON_AddBoolToObject(property, "default", 0);
		else if (strcmp(property->string, "direction") == 0) {
			cJSON_AddStringToObject(property, "default", "horizontal");
			cJSON_AddItemToObject(property, "enum", cJSON_Parse("[\"horizontal\",\"vertical\"]"));
		} else if (strcmp(property->string, "keys") == 0) {
			items = cJSON_GetObjectItemCaseSensitive(property, "items");
			cJSON_AddStringToObject(items, "description", "A tmux key name, such as Enter, Tab, Escape, Up or C-c.");
		}
	}
}

static cJSON *
object_schema(const char *description)
{
	cJSON *schema = cJSON_CreateObject();

	cJSON_AddStringToObject(schema, "type", "object");
	cJSON_AddStringToObject(schema, "description", description);
	cJSON_AddBoolToObject(schema, "additionalProperties", 0);
	cJSON_AddItemToObject(schema, "properties", cJSON_CreateObject());
	cJSON_AddItemToObject(schema, "required", cJSON_CreateArray());
	return (schema);
}

static cJSON *
value_schema(const char *type, const char *description)
{
	cJSON *schema = cJSON_CreateObject();

	cJSON_AddStringToObject(schema, "type", type);
	cJSON_AddStringToObject(schema, "description", description);
	return (schema);
}

static cJSON *
reference(const char *name)
{
	cJSON *schema = cJSON_CreateObject();
	char *ref;

	xasprintf(&ref, "#/$defs/%s", name);
	cJSON_AddStringToObject(schema, "$ref", ref);
	free(ref);
	return (schema);
}

static cJSON *
array_schema(const char *name, const char *description)
{
	cJSON *schema = value_schema("array", description);

	cJSON_AddItemToObject(schema, "items", reference(name));
	return (schema);
}

static void
property(cJSON *schema, const char *name, cJSON *value, int required)
{
	cJSON *properties = cJSON_GetObjectItemCaseSensitive(schema, "properties");
	cJSON *keys = cJSON_GetObjectItemCaseSensitive(schema, "required");

	cJSON_AddItemToObject(properties, name, value);
	if (required)
		cJSON_AddItemToArray(keys, cJSON_CreateString(name));
}

static void
scalar(cJSON *schema, const char *name, const char *type,
    const char *description, int required)
{
	property(schema, name, value_schema(type, description), required);
}

static cJSON *
context_schema(void)
{
	cJSON *schema = object_schema("Fixed home topic and current selection; not the target of an explicitly cross-session operation.");

	scalar(schema, "server_pid", "integer", "tmux server process ID.", 1);
	scalar(schema, "server_socket", "string", "Exact server socket, not a topic identifier.", 1);
	scalar(schema, "bound", "boolean", "Whether a stable home session has been bound.", 1);
	scalar(schema, "scope_source", "string", "How the home was selected, or unbound.", 1);
	scalar(schema, "writable", "boolean", "Whether server permissions allow this client to use action tools.", 1);
	scalar(schema, "session_exists", "boolean", "Whether the bound home still exists. A missing home never selects a fallback.", 1);
	scalar(schema, "home_session_id", "string", "Fixed $session ID, present after binding even if the session disappears.", 0);
	scalar(schema, "scope_error", "string", "Startup target error, when present.", 0);
	scalar(schema, "origin_pane", "string", "Verified launching %pane ID, when inferred from the environment.", 0);
	scalar(schema, "launch_directory", "string", "MCP client's launch directory, when known.", 0);
	scalar(schema, "session_name", "string", "Home session's current name, when it exists.", 0);
	scalar(schema, "session_directory", "string", "Home session directory, when it exists.", 0);
	scalar(schema, "topic", "string", "Home's @topic label, or its session name.", 0);
	scalar(schema, "selected_window_id", "string", "Currently selected @window in home, when present.", 0);
	scalar(schema, "selected_window_name", "string", "Current name of home's selected window.", 0);
	scalar(schema, "selected_pane_id", "string", "Selected %pane in home's selected window, when present.", 0);
	return (schema);
}

static cJSON *
target_schema(void)
{
	cJSON *schema = object_schema("Actual operation target. It can differ from home only with explicit cross-session intent.");

	scalar(schema, "session_id", "string", "Actual $session ID.", 1);
	scalar(schema, "session_name", "string", "Actual session name at completion.", 1);
	scalar(schema, "window_id", "string", "Actual @window ID, when targeted.", 0);
	scalar(schema, "window_name", "string", "Actual window name, when targeted.", 0);
	scalar(schema, "window_index", "integer", "Window index within the operation session; not a stable ID.", 0);
	scalar(schema, "pane_id", "string", "Actual %pane ID, when targeted.", 0);
	return (schema);
}

static cJSON *
agent_schema(void)
{
	cJSON *schema = object_schema("One live OSC 7501 agent record; a cleared record is absent.");
	cJSON *state = value_schema("string", "Reported state, independently of its derived freshness.");

	cJSON_AddItemToObject(state, "enum", cJSON_Parse("[\"idle\",\"working\",\"blocked\",\"done\",\"error\"]"));
	property(schema, "state", state, 1);
	scalar(schema, "id", "string", "Empty for the primary agent; otherwise the reported subagent ID.", 1);
	scalar(schema, "time", "integer", "Last report time in Unix seconds.", 1);
	scalar(schema, "stale", "boolean", "True only for working records older than @ps-stale-after.", 1);
	scalar(schema, "app", "string", "Optional reporting program name.", 0);
	scalar(schema, "message", "string", "Optional report message.", 0);
	scalar(schema, "title", "string", "Optional report title.", 0);
	scalar(schema, "kind", "string", "Optional blocked kind, such as permission, question or auth.", 0);
	scalar(schema, "progress", "string", "Optional progress value as reported by tmux.", 0);
	return (schema);
}

static cJSON *
list_item_schema(const char *kind)
{
	cJSON *schema = object_schema("A discovered object; use its stable ID in later calls.");

	scalar(schema, "id", "string", "Stable $session, @window or %pane ID, not an index.", 1);
	if (strcmp(kind, "pane") == 0) {
		scalar(schema, "title", "string", "Pane title.", 1);
		scalar(schema, "active", "boolean", "Whether it is the window's active pane.", 1);
		scalar(schema, "width", "integer", "Pane width in terminal cells.", 1);
		scalar(schema, "height", "integer", "Pane height in terminal cells.", 1);
	} else {
		scalar(schema, "name", "string", "Current object name.", 1);
		if (strcmp(kind, "session") == 0) {
			scalar(schema, "directory", "string", "Session directory.", 1);
			scalar(schema, "topic", "string", "@topic label, or the session name.", 1);
			scalar(schema, "attached", "integer", "Number of attached terminal clients.", 1);
			scalar(schema, "windows", "integer", "Number of window links in the session.", 1);
			scalar(schema, "selected_window", "string", "Selected @window, when present.", 0);
		} else {
			scalar(schema, "index", "integer", "Index in the operation session.", 1);
			scalar(schema, "selected", "boolean", "Whether selected in that session.", 1);
		}
	}
	return (schema);
}

cJSON *
mcp_output_schema(const char *tool)
{
	cJSON *schema, *definitions = cJSON_CreateObject();
	int context = strcmp(tool, "get_context") == 0 || strcmp(tool, "bind_session") == 0;

	schema = context ? context_schema() : object_schema("Successful structuredContent. Tool failures instead set isError=true and return a text explanation.");
	cJSON_AddStringToObject(schema, "$schema", "https://json-schema.org/draft/2020-12/schema");
	property(schema, "context", reference("context"), 1);
	cJSON_AddItemToObject(definitions, "context", context_schema());
	cJSON_AddItemToObject(definitions, "target", target_schema());
	cJSON_AddItemToObject(definitions, "agent", agent_schema());
	cJSON_AddItemToObject(definitions, "session", list_item_schema("session"));
	cJSON_AddItemToObject(definitions, "window", list_item_schema("window"));
	cJSON_AddItemToObject(definitions, "pane", list_item_schema("pane"));
	cJSON_AddItemToObject(schema, "$defs", definitions);
	if (context)
		return (schema);
	if (strcmp(tool, "list_sessions") == 0)
		property(schema, "sessions", array_schema("session", "All discoverable topic sessions on this server."), 1);
	else if (strcmp(tool, "list_windows") == 0)
		property(schema, "windows", array_schema("window", "Window links in the operation session."), 1);
	else if (strcmp(tool, "list_panes") == 0)
		property(schema, "panes", array_schema("pane", "Panes in the explicitly targeted window."), 1);
	else if (strcmp(tool, "get_program_status") == 0 || strcmp(tool, "wait_for_status_change") == 0) {
		scalar(schema, "exists", "boolean", "Whether the pane still belongs to the operation session.", 1);
		scalar(schema, "pane_id", "string", "Observed %pane ID.", 1);
		scalar(schema, "revision", "string", "Opaque snapshot revision; compare for equality, never order it.", 1);
		property(schema, "statuses", array_schema("agent", "Current records. Record removal changes the snapshot."), 1);
		if (strcmp(tool, "wait_for_status_change") == 0) {
			scalar(schema, "changed", "boolean", "Whether the snapshot differs from the baseline, including removal or freshness changes.", 1);
			scalar(schema, "timed_out", "boolean", "True when the wait expired without a change.", 1);
			scalar(schema, "session_id", "string", "Operation session ID, included when the pane/session disappears.", 0);
		}
	} else if (strcmp(tool, "capture_pane") == 0) {
		scalar(schema, "pane_id", "string", "Captured %pane ID.", 1);
		scalar(schema, "text", "string", "Rendered pane text with newline-separated rows, without raw control sequences.", 1);
	} else if (strcmp(tool, "read_output") == 0) {
		scalar(schema, "cursor", "string", "Pass to the next read; points after the returned bytes.", 1);
		scalar(schema, "end_cursor", "string", "End of available output at this read.", 1);
		scalar(schema, "data_base64", "string", "Exact returned terminal bytes encoded as base64; authoritative for binary data.", 1);
		scalar(schema, "text", "string", "Escaped human-readable view of the same bytes.", 1);
		scalar(schema, "bytes", "integer", "Number of raw bytes returned in this chunk.", 1);
		scalar(schema, "more", "boolean", "Read again with cursor while true.", 1);
		scalar(schema, "gap", "boolean", "True if requested bytes were evicted. Do not treat the returned stream as complete.", 1);
		scalar(schema, "lost_bytes", "string", "Decimal number of evicted bytes, represented exactly as a string.", 1);
	} else if (strcmp(tool, "wait_for_output") == 0) {
		scalar(schema, "matched", "boolean", "Whether the literal text was found; not a process exit status.", 1);
		scalar(schema, "timed_out", "boolean", "True when the wait expired without a match.", 1);
		scalar(schema, "cursor", "string", "Current observed output end; retain the original cursor to read bytes from before the wait.", 1);
	} else if (strcmp(tool, "send_input") == 0)
		scalar(schema, "sent", "boolean", "Input was queued; does not assert the application consumed or executed it.", 1);
	else if (strcmp(tool, "create_window") == 0 || strcmp(tool, "create_pane") == 0)
		scalar(schema, "created", "boolean", "A detached object was created. Target contains its IDs.", 1);
	else if (strcmp(tool, "select_window") == 0 || strcmp(tool, "select_pane") == 0)
		scalar(schema, "selected", "boolean", "Target was selected in the operation session; home binding remains fixed.", 1);
	else if (strcmp(tool, "move_window") == 0) {
		scalar(schema, "moved", "boolean", "Window moved. Target now identifies the destination.", 1);
		scalar(schema, "source_session_id", "string", "Source session ID, even if its last window was moved and the source disappeared.", 1);
	}
	if (strcmp(tool, "list_sessions") != 0)
		property(schema, "target", reference("target"), strcmp(tool, "wait_for_status_change") != 0);
	return (schema);
}

struct mcp_prompt_doc {
	const char *name;
	const char *description;
	const char *text;
};

static const struct mcp_prompt_doc prompt_docs[] = {
	{ "inspect_topic", "Inspect the bound topic without changing it",
	    "Call get_context first. Report the fixed home session and whether it exists. "
	    "If unbound, list_sessions and ask which stable session ID to bind. "
	    "Otherwise list_windows, list_panes and get_program_status for home. "
	    "Summarize windows, panes and agent states without changing selection or sending input." },
	{ "run_in_topic", "Create and monitor work in the intended topic",
	    "Call get_context and verify the user's intended topic matches home. "
	    "Obtain the command and absolute working directory from the task. "
	    "Use create_window with cwd and command; creation is detached. "
	    "Use the returned target.pane_id for capture_pane and read_output. "
	    "Keep the returned cursor for later reads and waits. Report gaps and timeouts. "
	    "A matching output string is not proof of process completion or a successful exit status. "
	    "Do not choose a session from terminal focus." },
	{ "move_between_topics", "Move a window with explicit source and destination",
	    "Call get_context and list_sessions, then inspect the intended source with "
	    "list_windows(session_id=SOURCE_ID, allow_cross_session=true). "
	    "Resolve the user's source window and destination to stable IDs. "
	    "Only then call move_window with window_id, session_id=SOURCE_ID, "
	    "destination_session_id=DESTINATION_ID and allow_cross_session=true. "
	    "Moving the last window can remove the source session. Home binding remains fixed; "
	    "verify the returned target and get_context afterward." }
};

cJSON *
mcp_prompts_list(void)
{
	cJSON *result = cJSON_CreateObject(), *array = cJSON_CreateArray(), *item;
	u_int i;

	for (i = 0; i < nitems(prompt_docs); i++) {
		item = cJSON_CreateObject();
		cJSON_AddStringToObject(item, "name", prompt_docs[i].name);
		cJSON_AddStringToObject(item, "description", prompt_docs[i].description);
		cJSON_AddItemToObject(item, "arguments", cJSON_CreateArray());
		cJSON_AddItemToArray(array, item);
	}
	cJSON_AddItemToObject(result, "prompts", array);
	return (result);
}

cJSON *
mcp_prompt_get(const cJSON *params, const char **cause)
{
	const cJSON *name = cJSON_GetObjectItemCaseSensitive(params, "name");
	const cJSON *args = cJSON_GetObjectItemCaseSensitive(params, "arguments");
	cJSON *result, *messages, *message, *content;
	u_int i;

	*cause = "Unknown prompt or invalid arguments";
	if (!cJSON_IsString(name) || (args != NULL &&
	    (!cJSON_IsObject(args) || cJSON_GetArraySize(args) != 0)))
		return (NULL);
	for (i = 0; i < nitems(prompt_docs); i++) {
		if (strcmp(name->valuestring, prompt_docs[i].name) == 0)
			break;
	}
	if (i == nitems(prompt_docs))
		return (NULL);
	result = cJSON_CreateObject();
	cJSON_AddStringToObject(result, "description", prompt_docs[i].description);
	messages = cJSON_CreateArray();
	message = cJSON_CreateObject();
	cJSON_AddStringToObject(message, "role", "user");
	content = cJSON_CreateObject();
	cJSON_AddStringToObject(content, "type", "text");
	cJSON_AddStringToObject(content, "text", prompt_docs[i].text);
	cJSON_AddItemToObject(message, "content", content);
	cJSON_AddItemToArray(messages, message);
	cJSON_AddItemToObject(result, "messages", messages);
	return (result);
}
