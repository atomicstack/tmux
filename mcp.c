/*
 * Native MCP access to a running tmux server.
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted.
 * THE SOFTWARE IS PROVIDED "AS IS" WITHOUT WARRANTY OF ANY KIND.
 */

#include <sys/types.h>
#include <sys/stat.h>

#include <errno.h>
#include <math.h>
#include <limits.h>
#include <resolv.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

#include "tmux.h"
#include "mcp-docs.h"
#include "vendor/cJSON/cJSON.h"

#define MCP_VERSION "2025-11-25"
#define MCP_MAX_REQUEST (1024 * 1024)
#define MCP_MAX_REPLY (4 * 1024 * 1024)
#define MCP_HIGH_WATER (1024 * 1024)
#define MCP_MAX_LINES 1000

struct mcp_wait;
struct mcp_subscription;

struct mcp_state {
	struct client *client;
	int bound;
	u_int session_id;
	char *scope_source;
	char *scope_error;
	char *origin_pane;
	struct event tick;
	struct mcp_wait *waits;
	struct mcp_subscription *subscriptions;
	int deferred;
	char *catalog;
	struct bufferevent *read_event;
	struct bufferevent *write_event;
	struct event dispatch;
	int phase;
	int eof;
};

static void mcp_read(struct bufferevent *, void *);
static void mcp_dispatch(int, short, void *);

/* JSON permits nonprinting Unicode and CR whitespace; utf8_isvalid() is
 * intended for terminal text and rejects some of those valid characters. */
static int
mcp_utf8(const char *text, size_t length)
{
	const u_char *s = (const u_char *)text;
	size_t i = 0;
	u_int n, j;
	u_char c, low, high;

	while (i < length) {
		c = s[i++];
		if (c < 0x80)
			continue;
		low = 0x80;
		high = 0xbf;
		if (c >= 0xc2 && c <= 0xdf)
			n = 1;
		else if (c >= 0xe0 && c <= 0xef) {
			n = 2;
			if (c == 0xe0)
				low = 0xa0;
			if (c == 0xed)
				high = 0x9f;
		} else if (c >= 0xf0 && c <= 0xf4) {
			n = 3;
			if (c == 0xf0)
				low = 0x90;
			if (c == 0xf4)
				high = 0x8f;
		} else
			return (0);
		if (length - i < n || s[i] < low || s[i] > high)
			return (0);
		for (j = 1; j < n; j++) {
			if (s[i + j] < 0x80 || s[i + j] > 0xbf)
				return (0);
		}
		i += n;
	}
	return (1);
}

static cJSON *
mcp_field(const cJSON *object, const char *key)
{
	return (cJSON_GetObjectItemCaseSensitive(object, key));
}

static const char *
mcp_string(const cJSON *object, const char *key)
{
	return (cJSON_GetStringValue(mcp_field(object, key)));
}

/* Check the JSON lexemes cJSON deliberately accepts more loosely. Also keep
 * numeric request IDs verbatim: cJSON's double cannot represent every ID. */
static int
mcp_lex(const char *s, char **number_id, char **cancel_id)
{
	const char *p = s, *start, *end, *q;
	cJSON *key;
	char *copy;
	int depth = 0, is_id = 0;

	while (*p != '\0') {
		if ((u_char)*p < 0x20 && *p != '\t' && *p != '\r')
			return (0);
		if (*p == '"') {
			start = p++;
			while (*p != '\0' && *p != '"') {
				if ((u_char)*p < 0x20)
					return (0);
				if (*p++ != '\\')
					continue;
				if (*p == '\0')
					return (0);
				/* Embedded NULs cannot be represented by cJSON strings. */
				if (*p == 'u' && strncmp(p, "u0000", 5) == 0)
					return (0);
				p++;
			}
			if (*p != '"')
				return (0);
			p++;
			q = p;
			while (*q == ' ' || *q == '\t' || *q == '\r')
				q++;
			if ((depth == 1 || depth == 2) && *q == ':') {
				copy = xstrndup(start, p - start);
				key = cJSON_Parse(copy);
				is_id = 0;
				if (cJSON_IsString(key)) {
					if (depth == 1 && strcmp(key->valuestring, "id") == 0)
						is_id = 1;
					if (depth == 2 && strcmp(key->valuestring, "requestId") == 0)
						is_id = 2;
				}
				cJSON_Delete(key);
				free(copy);
			} else
				is_id = 0;
			continue;
		}
		if (*p == '-' || (*p >= '0' && *p <= '9')) {
			start = p;
			if (*p == '-')
				p++;
			if (*p == '0')
				p++;
			else {
				if (*p < '1' || *p > '9')
					return (0);
				while (*p >= '0' && *p <= '9')
					p++;
			}
			if (*p >= '0' && *p <= '9')
				return (0);
			if (*p == '.') {
				p++;
				if (*p < '0' || *p > '9')
					return (0);
				while (*p >= '0' && *p <= '9')
					p++;
			}
			if (*p == 'e' || *p == 'E') {
				p++;
				if (*p == '+' || *p == '-')
					p++;
				if (*p < '0' || *p > '9')
					return (0);
				while (*p >= '0' && *p <= '9')
					p++;
			}
			end = p;
			if (depth == 1 && is_id == 1) {
				free(*number_id);
				*number_id = xstrndup(start, end - start);
			} else if (depth == 2 && is_id == 2) {
				free(*cancel_id);
				*cancel_id = xstrndup(start, end - start);
			}
			is_id = 0;
			continue;
		}
		if (*p == '{' || *p == '[') {
			if (++depth > 64)
				return (0);
			is_id = 0;
		} else if (*p == '}' || *p == ']')
			depth--;
		else if (*p != ':' && *p != ' ' && *p != '\t' && *p != '\r')
			is_id = 0;
		p++;
	}
	return (1);
}

/* Duplicate members would make argument and method interpretation ambiguous. */
static int
mcp_tree_valid(const cJSON *node, u_int *budget)
{
	const cJSON *a, *b;
	u_int members = 0;

	if (*budget == 0)
		return (0);
	(*budget)--;
	if (cJSON_IsNumber(node) && !isfinite(node->valuedouble))
		return (0);
	for (a = node->child; a != NULL; a = a->next) {
		if (cJSON_IsObject(node)) {
			if (++members > 256)
				return (0);
			for (b = a->next; b != NULL; b = b->next) {
				if (strcmp(a->string, b->string) == 0)
					return (0);
			}
		}
		if (!mcp_tree_valid(a, budget))
			return (0);
	}
	return (1);
}

static cJSON *
mcp_error(int code, const char *message)
{
	cJSON *error = cJSON_CreateObject();

	cJSON_AddNumberToObject(error, "code", code);
	cJSON_AddStringToObject(error, "message", message);
	return (error);
}

static cJSON *mcp_context(struct mcp_state *);

static cJSON *
mcp_tool_result(struct mcp_state *ms, cJSON *data, const char *error)
{
	cJSON *result = cJSON_CreateObject(), *content = cJSON_CreateArray();
	cJSON *text = cJSON_CreateObject();
	char *serialized = NULL;

	if (data != NULL)
		cJSON_AddItemToObject(data, "context", mcp_context(ms));
	if (error == NULL) {
		serialized = cJSON_PrintUnformatted(data);
		if (serialized == NULL)
			fatalx("out of memory");
		if (strlen(serialized) > MCP_MAX_REPLY / 2)
			error = "Result too large; request a smaller capture";
	}
	cJSON_AddStringToObject(text, "type", "text");
	cJSON_AddStringToObject(text, "text", error != NULL ? error : serialized);
	cJSON_AddItemToArray(content, text);
	cJSON_AddItemToObject(result, "content", content);
	cJSON_AddBoolToObject(result, "isError", error != NULL);
	if (error == NULL)
		cJSON_AddItemToObject(result, "structuredContent", data);
	else
		cJSON_Delete(data);
	free(serialized);
	return (result);
}

static void
mcp_add_id(cJSON *object, const char *key, char prefix, u_int id)
{
	char value[32];

	xsnprintf(value, sizeof value, "%c%u", prefix, id);
	cJSON_AddStringToObject(object, key, value);
}

static struct session *
mcp_home(struct mcp_state *ms)
{
	return (ms->bound ? session_find_by_id(ms->session_id) : NULL);
}

static int
mcp_valid_id(const char *id, char prefix)
{
	const char *p;

	if (id == NULL || id[0] != prefix || id[1] == '\0')
		return (0);
	for (p = id + 1; *p != '\0'; p++) {
		if (*p < '0' || *p > '9')
			return (0);
	}
	return (1);
}

static cJSON *
mcp_context(struct mcp_state *ms)
{
	struct session *s = mcp_home(ms);
	cJSON *data = cJSON_CreateObject();
	const char *topic;

	cJSON_AddNumberToObject(data, "server_pid", getpid());
	cJSON_AddStringToObject(data, "server_socket", socket_path);
	cJSON_AddBoolToObject(data, "bound", ms->bound);
	cJSON_AddStringToObject(data, "scope_source", ms->scope_source);
	cJSON_AddBoolToObject(data, "writable", !(ms->client->flags & CLIENT_READONLY));
	if (ms->client->cwd != NULL)
		cJSON_AddStringToObject(data, "launch_directory", ms->client->cwd);
	if (ms->origin_pane != NULL)
		cJSON_AddStringToObject(data, "origin_pane", ms->origin_pane);
	if (ms->scope_error != NULL)
		cJSON_AddStringToObject(data, "scope_error", ms->scope_error);
	if (ms->bound)
		mcp_add_id(data, "home_session_id", '$', ms->session_id);
	cJSON_AddBoolToObject(data, "session_exists", s != NULL);
	if (s != NULL) {
		cJSON_AddStringToObject(data, "session_name", s->name);
		cJSON_AddStringToObject(data, "session_directory", s->cwd);
		topic = options_get(s->options, "@topic") != NULL ?
		    options_get_string(s->options, "@topic") : "";
		cJSON_AddStringToObject(data, "topic", *topic != '\0' ? topic : s->name);
		if (s->curw != NULL) {
			mcp_add_id(data, "selected_window_id", '@', s->curw->window->id);
			cJSON_AddStringToObject(data, "selected_window_name", s->curw->window->name);
			if (s->curw->window->active != NULL)
				mcp_add_id(data, "selected_pane_id", '%', s->curw->window->active->id);
		}
	}
	return (data);
}

static void
mcp_bind(struct mcp_state *ms, struct session *s, const char *source)
{
	ms->bound = 1;
	free(ms->scope_error);
	ms->scope_error = NULL;
	ms->session_id = s->id;
	free(ms->scope_source);
	ms->scope_source = xstrdup(source);
}

static int mcp_shared_window(struct session *, struct window *);

static void
mcp_infer_scope(struct mcp_state *ms)
{
	struct client *c = ms->client;
	struct environ_entry *entry;
	struct session *s = NULL;
	struct window_pane *wp;
	const char *last;
	char id[32];
	char *server_prefix;
	int matches_server;

	ms->scope_source = xstrdup("unbound");
	if (c->mcp_target != NULL) {
		if (mcp_valid_id(c->mcp_target, '$'))
			s = session_find_by_id_str(c->mcp_target);
		else
			s = session_find(c->mcp_target);
		if (s != NULL)
			mcp_bind(ms, s, "explicit startup target");
		else
			ms->scope_error = xstrdup("Explicit session target does not exist");
		return;
	}
	if (c->environ == NULL)
		return;
	entry = environ_find(c->environ, "TMUX_PANE");
	if (entry == NULL || !mcp_valid_id(entry->value, '%'))
		return;
	wp = window_pane_find_by_id_str(entry->value);
	if (wp == NULL)
		return;
	entry = environ_find(c->environ, "TMUX");
	if (entry == NULL || (last = strrchr(entry->value, ',')) == NULL)
		return;
	xasprintf(&server_prefix, "%s,%ld,", socket_path, (long)getpid());
	matches_server = strncmp(entry->value, server_prefix, strlen(server_prefix)) == 0;
	free(server_prefix);
	if (!matches_server)
		return;
	if (strlen(last + 1) > 20)
		return;
	xsnprintf(id, sizeof id, "$%s", last + 1);
	if (!mcp_valid_id(id, '$'))
		return;
	s = session_find_by_id_str(id);
	if (s != NULL && session_has(s, wp->window) && !mcp_shared_window(s, wp->window)) {
		ms->origin_pane = xstrdup(environ_find(c->environ, "TMUX_PANE")->value);
		mcp_bind(ms, s, "launching terminal session");
	}
}

static struct session *
mcp_operation_session(struct mcp_state *ms, const cJSON *args, const char **why)
{
	const char *id = mcp_string(args, "session_id");
	struct session *s;

	if (id == NULL) {
		s = mcp_home(ms);
		if (s == NULL)
			*why = ms->bound ? "Home session no longer exists; no fallback was selected" :
			    "Bind a topic session first with bind_session or launch with -M -t session";
		return (s);
	}
	if (!mcp_valid_id(id, '$')) {
		*why = "session_id must be a stable $ID";
		return (NULL);
	}
	s = session_find_by_id_str(id);
	if (s == NULL) {
		*why = "Session no longer exists";
		return (NULL);
	}
	if ((!ms->bound || s->id != ms->session_id) &&
	    !cJSON_IsTrue(mcp_field(args, "allow_cross_session"))) {
		*why = "Different topic: specify session_id and allow_cross_session=true explicitly";
		return (NULL);
	}
	return (s);
}

static cJSON *
mcp_target_data(struct session *s, struct winlink *wl, struct window_pane *wp)
{
	cJSON *data = cJSON_CreateObject();

	mcp_add_id(data, "session_id", '$', s->id);
	cJSON_AddStringToObject(data, "session_name", s->name);
	if (wl != NULL) {
		mcp_add_id(data, "window_id", '@', wl->window->id);
		cJSON_AddStringToObject(data, "window_name", wl->window->name);
		cJSON_AddNumberToObject(data, "window_index", wl->idx);
	}
	if (wp != NULL)
		mcp_add_id(data, "pane_id", '%', wp->id);
	return (data);
}

static cJSON *
mcp_sessions(void)
{
	struct session *s;
	const char *topic;
	cJSON *data = cJSON_CreateObject(), *array = cJSON_CreateArray(), *item;

	RB_FOREACH(s, sessions, &sessions) {
		item = cJSON_CreateObject();
		mcp_add_id(item, "id", '$', s->id);
		cJSON_AddStringToObject(item, "name", s->name);
		cJSON_AddStringToObject(item, "directory", s->cwd);
		topic = options_get(s->options, "@topic") != NULL ?
		    options_get_string(s->options, "@topic") : "";
		cJSON_AddStringToObject(item, "topic", *topic != '\0' ? topic : s->name);
		cJSON_AddNumberToObject(item, "attached", s->attached);
		cJSON_AddNumberToObject(item, "windows", winlink_count(&s->windows));
		if (s->curw != NULL)
			mcp_add_id(item, "selected_window", '@', s->curw->window->id);
		cJSON_AddItemToArray(array, item);
	}
	cJSON_AddItemToObject(data, "sessions", array);
	return (data);
}

static cJSON *
mcp_windows(struct session *s)
{
	struct winlink *wl;
	cJSON *data = cJSON_CreateObject(), *array = cJSON_CreateArray(), *item;

	RB_FOREACH(wl, winlinks, &s->windows) {
		item = cJSON_CreateObject();
		mcp_add_id(item, "id", '@', wl->window->id);
		cJSON_AddStringToObject(item, "name", wl->window->name);
		cJSON_AddNumberToObject(item, "index", wl->idx);
		cJSON_AddBoolToObject(item, "selected", s->curw == wl);
		cJSON_AddItemToArray(array, item);
	}
	cJSON_AddItemToObject(data, "windows", array);
	return (data);
}

static cJSON *
mcp_panes(struct window *w)
{
	struct window_pane *wp;
	cJSON *data = cJSON_CreateObject(), *array = cJSON_CreateArray(), *item;

	TAILQ_FOREACH(wp, &w->panes, entry) {
		item = cJSON_CreateObject();
		mcp_add_id(item, "id", '%', wp->id);
		cJSON_AddStringToObject(item, "title", wp->base.title);
		cJSON_AddBoolToObject(item, "active", w->active == wp);
		cJSON_AddNumberToObject(item, "width", wp->sx);
		cJSON_AddNumberToObject(item, "height", wp->sy);
		cJSON_AddItemToArray(array, item);
	}
	cJSON_AddItemToObject(data, "panes", array);
	return (data);
}

static void
mcp_add_status(cJSON *array, const char *id, const char *state,
    const char *name, const char *message, const char *title,
    const char *kind, const char *progress, time_t reported, int stale_after)
{
	cJSON *item;

	if (state == NULL)
		return;
	item = cJSON_CreateObject();
	cJSON_AddStringToObject(item, "id", id);
	cJSON_AddStringToObject(item, "state", state);
	if (name != NULL)
		cJSON_AddStringToObject(item, "app", name);
	if (message != NULL)
		cJSON_AddStringToObject(item, "message", message);
	if (title != NULL)
		cJSON_AddStringToObject(item, "title", title);
	if (kind != NULL)
		cJSON_AddStringToObject(item, "kind", kind);
	if (progress != NULL)
		cJSON_AddStringToObject(item, "progress", progress);
	cJSON_AddNumberToObject(item, "time", reported);
	cJSON_AddBoolToObject(item, "stale", strcmp(state, "working") == 0 &&
	    difftime(time(NULL), reported) > stale_after);
	cJSON_AddItemToArray(array, item);
}

static char *mcp_revision(cJSON *);

static cJSON *
mcp_status(struct session *s, struct window_pane *wp)
{
	struct program_status *ps;
	const char *value;
	const char *cause;
	int stale_after = 60;
	char *revision;
	cJSON *data = cJSON_CreateObject(), *array = cJSON_CreateArray();

	if (options_get(s->options, "@ps-stale-after") != NULL) {
		value = options_get_string(s->options, "@ps-stale-after");
		stale_after = strtonum(value, 0, 86400, &cause);
		if (cause != NULL)
			stale_after = 60;
	}
	cJSON_AddBoolToObject(data, "exists", 1);
	cJSON_AddItemToObject(data, "target", mcp_target_data(s,
	    winlink_find_by_window(&s->windows, wp->window), wp));
	mcp_add_id(data, "pane_id", '%', wp->id);
	mcp_add_status(array, "", wp->program_state, wp->program_name,
	    wp->program_message, wp->program_title, wp->program_kind,
	    wp->program_progress, wp->program_time, stale_after);
	TAILQ_FOREACH(ps, &wp->program_statuses, entry) {
		mcp_add_status(array, ps->id, ps->state, ps->name, ps->message,
		    ps->title, ps->kind, ps->progress, ps->time, stale_after);
	}
	cJSON_AddItemToObject(data, "statuses", array);
	revision = mcp_revision(data);
	cJSON_AddStringToObject(data, "revision", revision);
	free(revision);
	return (data);
}

static cJSON *
mcp_capture(struct mcp_state *ms, struct session *session, struct window_pane *wp, u_int history)
{
	struct screen *s = wp->screen;
	struct grid *gd = s->grid;
	struct grid_cell *gc = NULL;
	struct evbuffer *buffer = evbuffer_new();
	cJSON *data;
	char *line, *text;
	u_int y, start = gd->hsize;
	size_t size;

	if (buffer == NULL)
		fatalx("out of memory");
	if (history > start)
		start = 0;
	else
		start -= history;
	for (y = start; y < gd->hsize + gd->sy; y++) {
		line = grid_string_cells(gd, 0, y, gd->sx, &gc,
		    GRID_STRING_TRIM_SPACES, s);
		size = strlen(line);
		if (EVBUFFER_LENGTH(buffer) + size + 1 > MCP_MAX_REPLY / 4) {
			free(line);
			evbuffer_free(buffer);
			return (mcp_tool_result(ms, NULL, "Capture too large"));
		}
		evbuffer_add(buffer, line, size);
		evbuffer_add(buffer, "\n", 1);
		free(line);
	}
	text = xstrndup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	evbuffer_free(buffer);
	data = cJSON_CreateObject();
	mcp_add_id(data, "pane_id", '%', wp->id);
	cJSON_AddStringToObject(data, "text", text);
	cJSON_AddItemToObject(data, "target", mcp_target_data(session,
	    winlink_find_by_window(&session->windows, wp->window), wp));
	free(text);
	return (mcp_tool_result(ms, data, NULL));
}

struct mcp_tool {
	const char *name;
	const char *description;
	const char *argument;
	char prefix;
	int write;
};

static const struct mcp_tool mcp_tools[] = {
	{ "get_context", "Identify the server, home topic session, origin pane and current window; call this first", NULL, 0, 0 },
	{ "bind_session", "Bind an unbound connection once to an explicit $session ID; does not change an existing home", "session_id", '$', 0 },
	{ "list_sessions", "Discover topic sessions; a terminal tab corresponds to a session, not a server or window", NULL, 0, 0 },
	{ "list_windows", "List windows in the home topic session unless another session is explicitly requested", NULL, 0, 0 },
	{ "list_panes", "List panes in an explicitly identified window", "window_id", '@', 0 },
	{ "capture_pane", "Read visible screen text, optionally including history", "pane_id", '%', 0 },
	{ "get_program_status", "Read agent states, heartbeat times, stale-working flags and a revision token", "pane_id", '%', 0 },
	{ "read_output", "Read new raw output with an opaque cursor; first call starts observation; reports lost bytes", "pane_id", '%', 0 },
	{ "wait_for_output", "Wait without blocking tmux for literal text in existing screen or output since a cursor", "pane_id", '%', 0 },
	{ "wait_for_status_change", "Wait for agent status or freshness to change from an optional revision token", "pane_id", '%', 0 },
	{ "send_input", "Send literal text and/or named keys to an explicitly identified pane", "pane_id", '%', 1 },
	{ "create_window", "Create a detached window in the home topic session, never the most recently active session", NULL, 0, 1 },
	{ "create_pane", "Split the explicitly identified pane, without changing the selected pane", "pane_id", '%', 1 },
	{ "select_window", "Select a window in the operation session", "window_id", '@', 1 },
	{ "select_pane", "Select a pane and its window in the operation session", "pane_id", '%', 1 },
	{ "move_window", "Move an explicitly identified window to destination_session_id; cross-session opt-in is required", "window_id", '@', 1 }
};

static void
mcp_property(cJSON *properties, const char *name, const char *type,
    int minimum, int maximum)
{
	cJSON *property = cJSON_CreateObject();

	cJSON_AddStringToObject(property, "type", type);
	if (strcmp(type, "integer") == 0) {
		cJSON_AddNumberToObject(property, "minimum", minimum);
		cJSON_AddNumberToObject(property, "maximum", maximum);
	} else if (strcmp(type, "string") == 0) {
		cJSON_AddNumberToObject(property, "minLength", minimum);
		cJSON_AddNumberToObject(property, "maxLength", maximum);
	}
	cJSON_AddItemToObject(properties, name, property);
}

static cJSON *
mcp_schema(const struct mcp_tool *tool)
{
	cJSON *schema = cJSON_CreateObject(), *properties = cJSON_CreateObject();
	cJSON *required = cJSON_CreateArray(), *property;
	const char *name = tool->name;

	cJSON_AddStringToObject(schema, "type", "object");
	cJSON_AddBoolToObject(schema, "additionalProperties", 0);
	if (strcmp(name, "get_context") != 0 && strcmp(name, "list_sessions") != 0) {
		mcp_property(properties, "session_id", "string", 2, 32);
		mcp_property(properties, "allow_cross_session", "boolean", 0, 0);
	}
	if (tool->argument != NULL) {
		cJSON_DeleteItemFromObjectCaseSensitive(properties, tool->argument);
		mcp_property(properties, tool->argument, "string", 2, 32);
		cJSON_AddItemToArray(required, cJSON_CreateString(tool->argument));
	}
	if (strcmp(name, "capture_pane") == 0)
		mcp_property(properties, "history_lines", "integer", 0, MCP_MAX_LINES);
	if (strcmp(name, "read_output") == 0 || strcmp(name, "wait_for_output") == 0)
		mcp_property(properties, "cursor", "string", 1, 128);
	if (strcmp(name, "read_output") == 0)
		mcp_property(properties, "max_bytes", "integer", 1, 65536);
	if (strncmp(name, "wait_for_", 9) == 0)
		mcp_property(properties, "timeout_ms", "integer", 0, 300000);
	if (strcmp(name, "wait_for_output") == 0) {
		mcp_property(properties, "text", "string", 1, 4096);
		cJSON_AddItemToArray(required, cJSON_CreateString("text"));
	}
	if (strcmp(name, "wait_for_status_change") == 0)
		mcp_property(properties, "after", "string", 1, 32);
	if (strcmp(name, "send_input") == 0) {
		mcp_property(properties, "text", "string", 0, 65536);
		property = cJSON_CreateObject();
		cJSON_AddStringToObject(property, "type", "array");
		cJSON_AddNumberToObject(property, "maxItems", 32);
		cJSON_AddItemToObject(property, "items", cJSON_Parse("{\"type\":\"string\",\"maxLength\":64}"));
		cJSON_AddItemToObject(properties, "keys", property);
	}
	if (strcmp(name, "create_window") == 0 || strcmp(name, "create_pane") == 0) {
		mcp_property(properties, "cwd", "string", 1, PATH_MAX - 1);
		cJSON_AddItemToArray(required, cJSON_CreateString("cwd"));
		mcp_property(properties, "command", "string", 0, 65536);
		if (strcmp(name, "create_window") == 0)
			mcp_property(properties, "name", "string", 1, 128);
		else
			mcp_property(properties, "direction", "string", 1, 16);
	}
	if (strcmp(name, "move_window") == 0) {
		mcp_property(properties, "destination_session_id", "string", 2, 32);
		cJSON_AddItemToArray(required, cJSON_CreateString("destination_session_id"));
	}
	cJSON_AddItemToObject(schema, "properties", properties);
	cJSON_AddItemToObject(schema, "required", required);
	mcp_describe_input(tool->name, schema);
	return (schema);
}

static int
mcp_arguments_valid(const struct mcp_tool *tool, const cJSON *args)
{
	cJSON *schema = mcp_schema(tool), *properties = mcp_field(schema, "properties");
	const cJSON *field, *property, *entry;
	const char *type;
	int valid = 1;

	cJSON_ArrayForEach(field, args) {
		property = mcp_field(properties, field->string);
		if (property == NULL) {
			valid = 0;
			break;
		}
		type = mcp_string(property, "type");
		if (strcmp(type, "string") == 0) {
			if (!cJSON_IsString(field) ||
			    strlen(field->valuestring) < (size_t)mcp_field(property, "minLength")->valueint ||
			    strlen(field->valuestring) > (size_t)mcp_field(property, "maxLength")->valueint)
				valid = 0;
		} else if (strcmp(type, "integer") == 0) {
			if (!cJSON_IsNumber(field) || field->valuedouble != field->valueint ||
			    field->valueint < mcp_field(property, "minimum")->valueint ||
			    field->valueint > mcp_field(property, "maximum")->valueint)
				valid = 0;
		} else if (strcmp(type, "boolean") == 0) {
			if (!cJSON_IsBool(field))
				valid = 0;
		} else if (strcmp(type, "array") == 0) {
			if (!cJSON_IsArray(field) || cJSON_GetArraySize(field) > 32)
				valid = 0;
			cJSON_ArrayForEach(entry, field) {
				if (!cJSON_IsString(entry) || strlen(entry->valuestring) > 64)
					valid = 0;
			}
		}
	}
	cJSON_ArrayForEach(entry, mcp_field(schema, "required")) {
		if (mcp_field(args, entry->valuestring) == NULL)
			valid = 0;
	}
	cJSON_Delete(schema);
	return (valid);
}

static cJSON *
mcp_list_tools(void)
{
	cJSON *result = cJSON_CreateObject(), *array = cJSON_CreateArray();
	cJSON *item, *annotations;
	u_int i;

	for (i = 0; i < nitems(mcp_tools); i++) {
		item = cJSON_CreateObject();
		cJSON_AddStringToObject(item, "name", mcp_tools[i].name);
		cJSON_AddStringToObject(item, "description", mcp_tools[i].description);
		cJSON_AddItemToObject(item, "inputSchema", mcp_schema(&mcp_tools[i]));
		cJSON_AddItemToObject(item, "outputSchema", mcp_output_schema(mcp_tools[i].name));
		annotations = cJSON_CreateObject();
		cJSON_AddBoolToObject(annotations, "readOnlyHint", !mcp_tools[i].write);
		cJSON_AddBoolToObject(annotations, "destructiveHint", mcp_tools[i].write);
		cJSON_AddBoolToObject(annotations, "openWorldHint",
		    strcmp(mcp_tools[i].name, "send_input") == 0 ||
		    strcmp(mcp_tools[i].name, "create_window") == 0 ||
		    strcmp(mcp_tools[i].name, "create_pane") == 0);
		cJSON_AddItemToObject(item, "annotations", annotations);
		cJSON_AddItemToArray(array, item);
	}
	cJSON_AddItemToObject(result, "tools", array);
	return (result);
}

static int
mcp_shared_window(struct session *s, struct window *w)
{
	struct session *other;

	RB_FOREACH(other, sessions, &sessions) {
		if (other != s && session_has(other, w))
			return (1);
	}
	return (0);
}

static cJSON *mcp_output_result(struct mcp_state *, struct session *, struct window_pane *, const cJSON *);
static cJSON *mcp_wait_start(struct mcp_state *, struct session *, struct window_pane *,
    const char *, const cJSON *, const cJSON *, cJSON **);

static cJSON *
mcp_call_tool(struct mcp_state *ms, const cJSON *params, const cJSON *request_id,
    cJSON **error)
{
	const char *name = mcp_string(params, "name"), *target, *why = NULL;
	const cJSON *args = mcp_field(params, "arguments"), *field, *key;
	const struct mcp_tool *tool = NULL;
	struct session *s, *destination;
	struct window *w = NULL;
	struct window_pane *wp = NULL;
	struct winlink *wl = NULL, *new_wl;
	struct spawn_context sc = { 0 };
	struct session_group *group;
	struct stat directory_stat;
	key_code keys[32];
	char *cause = NULL;
	const char *text, *cwd, *command, *direction;
	cJSON *data;
	u_int i, nkeys = 0, history = 0;

	if (name == NULL || (args != NULL && !cJSON_IsObject(args)))
		goto invalid;
	for (i = 0; i < nitems(mcp_tools); i++) {
		if (strcmp(name, mcp_tools[i].name) == 0) {
			tool = &mcp_tools[i];
			break;
		}
	}
	if (tool == NULL || !mcp_arguments_valid(tool, args))
		goto invalid;
	if (mcp_field(args, "session_id") != NULL &&
	    !mcp_valid_id(mcp_string(args, "session_id"), '$'))
		goto invalid;
	if (strcmp(name, "get_context") == 0)
		return (mcp_tool_result(ms, mcp_context(ms), NULL));
	if (strcmp(name, "list_sessions") == 0)
		return (mcp_tool_result(ms, mcp_sessions(), NULL));
	if (strcmp(name, "bind_session") == 0) {
		target = mcp_string(args, "session_id");
		if (!mcp_valid_id(target, '$'))
			goto invalid;
		s = session_find_by_id_str(target);
		if (s == NULL)
			goto missing;
		if (ms->bound && ms->session_id != s->id) {
			why = "Home session is fixed; use explicit per-operation session_id and allow_cross_session instead";
			goto failure;
		}
		mcp_bind(ms, s, "explicit bind_session");
		return (mcp_tool_result(ms, mcp_context(ms), NULL));
	}
	s = mcp_operation_session(ms, args, &why);
	if (s == NULL)
		goto failure;
	if (tool->argument != NULL) {
		target = mcp_string(args, tool->argument);
		if (!mcp_valid_id(target, tool->prefix))
			goto invalid;
		if (tool->prefix == '@')
			w = window_find_by_id_str(target);
		else {
			wp = window_pane_find_by_id_str(target);
			if (wp != NULL)
				w = wp->window;
		}
		if (w == NULL)
			goto missing;
		wl = winlink_find_by_window(&s->windows, w);
		if (wl == NULL) {
			why = "Target belongs to another session; specify its session_id and allow_cross_session=true";
			goto failure;
		}
	}
	if (tool->write) {
		if (ms->client->flags & CLIENT_READONLY) {
			why = "This client has read-only server access";
			goto failure;
		}
		group = session_group_contains(s);
		if ((w != NULL && mcp_shared_window(s, w)) ||
		    (group != NULL && session_group_count(group) > 1)) {
			if (mcp_string(args, "session_id") == NULL ||
			    !cJSON_IsTrue(mcp_field(args, "allow_cross_session"))) {
				why = "Linked windows or grouped sessions affect other topics; explicitly set session_id and allow_cross_session=true";
				goto failure;
			}
		}
	}
	if (strcmp(name, "list_windows") == 0)
		data = mcp_windows(s);
	else if (strcmp(name, "list_panes") == 0)
		data = mcp_panes(w);
	else if (strcmp(name, "get_program_status") == 0)
		data = mcp_status(s, wp);
	else if (strcmp(name, "capture_pane") == 0) {
		field = mcp_field(args, "history_lines");
		if (field != NULL)
			history = field->valueint;
		return (mcp_capture(ms, s, wp, history));
	} else if (strcmp(name, "read_output") == 0)
		return (mcp_output_result(ms, s, wp, args));
	else if (strncmp(name, "wait_for_", 9) == 0)
		return (mcp_wait_start(ms, s, wp, name, args, request_id, error));
	else if (strcmp(name, "send_input") == 0) {
		text = mcp_string(args, "text");
		field = mcp_field(args, "keys");
		if (text == NULL && field == NULL)
			goto invalid;
		cJSON_ArrayForEach(key, field) {
			keys[nkeys] = key_string_lookup_string(key->valuestring);
			if (keys[nkeys] == KEYC_NONE || keys[nkeys] == KEYC_UNKNOWN ||
			    KEYC_IS_MOUSE(keys[nkeys]))
				goto invalid;
			nkeys++;
		}
		if (wp->event == NULL || wp->fd == -1 || (wp->flags & PANE_INPUTOFF)) {
			why = "Pane does not accept input";
			goto failure;
		}
		if (EVBUFFER_LENGTH(wp->event->output) > MCP_HIGH_WATER) {
			why = "Pane input queue is full";
			goto failure;
		}
		if (text != NULL)
			bufferevent_write(wp->event, text, strlen(text));
		for (i = 0; i < nkeys; i++)
			input_key_pane(wp, keys[i], NULL);
		data = cJSON_CreateObject();
		cJSON_AddBoolToObject(data, "sent", 1);
	} else if (strcmp(name, "select_window") == 0 || strcmp(name, "select_pane") == 0) {
		if (wp != NULL) {
			window_unzoom(w, 1);
			window_set_active_pane(w, wp, 1);
			server_redraw_window(w);
		}
		session_set_current(s, wl);
		server_redraw_session(s);
		data = cJSON_CreateObject();
		cJSON_AddBoolToObject(data, "selected", 1);
	} else if (strcmp(name, "move_window") == 0) {
		target = mcp_string(args, "destination_session_id");
		if (!mcp_valid_id(target, '$'))
			goto invalid;
		destination = session_find_by_id_str(target);
		if (destination == NULL)
			goto missing;
		if (!cJSON_IsTrue(mcp_field(args, "allow_cross_session"))) {
			why = "Moving between topics requires allow_cross_session=true";
			goto failure;
		}
		if (destination == s) {
			why = "Source and destination sessions are identical";
			goto failure;
		}
		if (session_has(destination, w)) {
			why = "Destination already contains this window";
			goto failure;
		}
		if (server_link_window(s, wl, destination, -1, 0, 0, &cause) != 0)
			goto spawn_failed;
		data = cJSON_CreateObject();
		cJSON_AddBoolToObject(data, "moved", 1);
		mcp_add_id(data, "source_session_id", '$', s->id);
		server_unlink_window(s, wl);
		s = destination;
		wl = winlink_find_by_window(&s->windows, w);
		recalculate_sizes();
	} else {
		cwd = mcp_string(args, "cwd");
		if (cwd == NULL || cwd[0] != '/')
			goto invalid;
		if (stat(cwd, &directory_stat) != 0 || !S_ISDIR(directory_stat.st_mode) ||
		    access(cwd, X_OK) != 0) {
			why = "Requested directory is not accessible; no fallback directory was selected";
			goto failure;
		}
		command = mcp_string(args, "command");
		sc.s = s;
		sc.cwd = cwd;
		sc.idx = -1;
		sc.flags = SPAWN_DETACHED;
		sc.environ = environ_create();
		if (command != NULL) {
			sc.argc = 1;
			sc.argv = (char **)&command;
			if (*command == '\0')
				sc.flags |= SPAWN_EMPTY;
		}
		if (strcmp(name, "create_window") == 0) {
			sc.name = mcp_string(args, "name");
			new_wl = spawn_window(&sc, &cause);
			if (new_wl != NULL) {
				wl = new_wl;
				w = wl->window;
				wp = w->active;
			} else
				wp = NULL;
		} else {
			direction = mcp_string(args, "direction");
			if (direction != NULL && strcmp(direction, "horizontal") != 0 &&
			    strcmp(direction, "vertical") != 0) {
				environ_free(sc.environ);
				goto invalid;
			}
			window_unzoom(w, 1);
			sc.flags |= SPAWN_SPLIT;
			if (direction == NULL || strcmp(direction, "horizontal") == 0)
				sc.flags |= SPAWN_HORIZONTAL;
			sc.wl = wl;
			sc.wp0 = wp;
			sc.lc = layout_split_pane(wp,
			    (sc.flags & SPAWN_HORIZONTAL) ? LAYOUT_LEFTRIGHT : LAYOUT_TOPBOTTOM, -1, sc.flags);
			if (sc.lc == NULL) {
				environ_free(sc.environ);
				why = "Pane is too small to split";
				goto failure;
			}
			wp = spawn_pane(&sc, &cause);
		}
		environ_free(sc.environ);
		if (wp == NULL)
			goto spawn_failed;
		server_redraw_session_group(s);
		data = cJSON_CreateObject();
		cJSON_AddBoolToObject(data, "created", 1);
	}
	if (mcp_field(data, "target") == NULL)
		cJSON_AddItemToObject(data, "target", mcp_target_data(s, wl, wp));
	return (mcp_tool_result(ms, data, NULL));

spawn_failed:
	data = mcp_tool_result(ms, NULL, cause != NULL ? cause : "Operation failed");
	free(cause);
	return (data);
invalid:
	*error = mcp_error(-32602, "Invalid tool or arguments");
	return (NULL);
missing:
	why = "Target no longer exists";
failure:
	return (mcp_tool_result(ms, NULL, why));
}

/* Cursor positions count raw bytes and include server and pane identity. */
static char *
mcp_cursor(struct window_pane *wp, uint64_t position)
{
	char *value;

	xasprintf(&value, "%ld:%%%u:%llu", (long)getpid(), wp->id,
	    (unsigned long long)position);
	return (value);
}

static int
mcp_parse_cursor(struct window_pane *wp, const char *value, uint64_t *position)
{
	char prefix[64], *end;
	const char *p;
	unsigned long long n;

	xsnprintf(prefix, sizeof prefix, "%ld:%%%u:", (long)getpid(), wp->id);
	if (strncmp(value, prefix, strlen(prefix)) != 0)
		return (0);
	p = value + strlen(prefix);
	if (*p < '0' || *p > '9')
		return (0);
	errno = 0;
	n = strtoull(p, &end, 10);
	if (errno != 0 || *end != '\0' || n > mcp_output_end(wp))
		return (0);
	*position = n;
	return (1);
}

static cJSON *
mcp_output_result(struct mcp_state *ms, struct session *s, struct window_pane *wp,
    const cJSON *args)
{
	const char *cursor = mcp_string(args, "cursor");
	const cJSON *limit = mcp_field(args, "max_bytes");
	const u_char *bytes;
	uint64_t position, oldest, end, lost = 0;
	size_t length, count, maximum = limit != NULL ? limit->valueint : 65536;
	char *encoded, *text, *next, *last, number[32];
	cJSON *data;

	end = mcp_output_end(wp);
	position = end;
	if (cursor != NULL && !mcp_parse_cursor(wp, cursor, &position))
		return (mcp_tool_result(ms, NULL, "Cursor belongs to another server/pane or is invalid"));
	bytes = mcp_output_data(wp, &length);
	oldest = end - length;
	if (position < oldest) {
		lost = oldest - position;
		position = oldest;
	}
	count = end - position;
	if (count > maximum)
		count = maximum;
	bytes = count != 0 ? bytes + (position - oldest) : (const u_char *)"";
	encoded = xmalloc(4 * ((count + 2) / 3) + 1);
	if (b64_ntop(bytes, count, encoded, 4 * ((count + 2) / 3) + 1) < 0)
		fatalx("base64 encoding failed");
	utf8_stravisx(&text, (const char *)bytes, count, VIS_OCTAL|VIS_CSTYLE);
	next = mcp_cursor(wp, position + count);
	last = mcp_cursor(wp, end);
	data = cJSON_CreateObject();
	cJSON_AddStringToObject(data, "cursor", next);
	cJSON_AddStringToObject(data, "end_cursor", last);
	cJSON_AddStringToObject(data, "data_base64", encoded);
	cJSON_AddStringToObject(data, "text", text);
	cJSON_AddNumberToObject(data, "bytes", count);
	cJSON_AddBoolToObject(data, "more", position + count < end);
	cJSON_AddBoolToObject(data, "gap", lost != 0);
	xsnprintf(number, sizeof number, "%llu", (unsigned long long)lost);
	cJSON_AddStringToObject(data, "lost_bytes", number);
	cJSON_AddItemToObject(data, "target", mcp_target_data(s,
	    winlink_find_by_window(&s->windows, wp->window), wp));
	free(encoded);
	free(text);
	free(next);
	free(last);
	return (mcp_tool_result(ms, data, NULL));
}

struct mcp_wait {
	struct mcp_wait *next;
	cJSON *id;
	u_int session;
	u_int pane;
	char *text;
	char *revision;
	uint64_t cursor;
	uint64_t deadline;
	int status;
	int screen;
};

struct mcp_subscription {
	struct mcp_subscription *next;
	char *uri;
	char *snapshot;
	u_int session;
	int64_t pane;
};

static void mcp_tick(int, short, void *);

static char *
mcp_revision(cJSON *data)
{
	char *json = cJSON_PrintUnformatted(data), *result;
	const u_char *p;
	uint64_t hash = 14695981039346656037ULL;

	for (p = (const u_char *)json; *p != '\0'; p++) {
		hash ^= *p;
		hash *= 1099511628211ULL;
	}
	xasprintf(&result, "%016llx", (unsigned long long)hash);
	free(json);
	return (result);
}

static cJSON *
mcp_status_snapshot(u_int session, u_int pane)
{
	struct session *s = session_find_by_id(session);
	struct window_pane *wp = window_pane_find_by_id(pane);
	cJSON *data;

	if (s != NULL && wp != NULL && session_has(s, wp->window))
		return (mcp_status(s, wp));
	data = cJSON_CreateObject();
	cJSON_AddBoolToObject(data, "exists", 0);
	mcp_add_id(data, "session_id", '$', session);
	mcp_add_id(data, "pane_id", '%', pane);
	cJSON_AddItemToObject(data, "statuses", cJSON_CreateArray());
	return (data);
}

static void
mcp_send(struct mcp_state *ms, cJSON *message)
{
	char *text = cJSON_PrintUnformatted(message);

	bufferevent_write(ms->write_event, text, strlen(text));
	bufferevent_write(ms->write_event, "\n", 1);
	free(text);
	cJSON_Delete(message);
}

static void
mcp_notify(struct mcp_state *ms, const char *method, const char *uri)
{
	cJSON *message = cJSON_CreateObject(), *params;

	cJSON_AddStringToObject(message, "jsonrpc", "2.0");
	cJSON_AddStringToObject(message, "method", method);
	if (uri != NULL) {
		params = cJSON_CreateObject();
		cJSON_AddStringToObject(params, "uri", uri);
		cJSON_AddItemToObject(message, "params", params);
	}
	mcp_send(ms, message);
}

static void
mcp_wait_free(struct mcp_wait *wait)
{
	cJSON_Delete(wait->id);
	free(wait->text);
	free(wait->revision);
	free(wait);
}

/* Linear literal matching, including across output chunks. */
static int
mcp_contains(const u_char *bytes, size_t length, const char *text)
{
	size_t *prefix, n = strlen(text), i, j;
	int found = 0;

	prefix = xcalloc(n, sizeof *prefix);
	for (i = 1, j = 0; i < n; i++) {
		while (j > 0 && text[i] != text[j])
			j = prefix[j - 1];
		if (text[i] == text[j])
			j++;
		prefix[i] = j;
	}
	for (i = 0, j = 0; i < length; i++) {
		while (j > 0 && bytes[i] != (u_char)text[j])
			j = prefix[j - 1];
		if (bytes[i] == (u_char)text[j])
			j++;
		if (j == n) {
			found = 1;
			break;
		}
	}
	free(prefix);
	return (found);
}

static int
mcp_screen_matches(struct mcp_state *ms, struct session *s,
    struct window_pane *wp, const char *needle)
{
	cJSON *captured = mcp_capture(ms, s, wp, 0);
	const char *text = mcp_string(mcp_field(captured, "structuredContent"), "text");
	int matches = text != NULL && strstr(text, needle) != NULL;

	cJSON_Delete(captured);
	return (matches);
}

static cJSON *
mcp_wait_evaluate(struct mcp_state *ms, struct mcp_wait *wait)
{
	struct session *s = session_find_by_id(wait->session);
	struct window_pane *wp = window_pane_find_by_id(wait->pane);
	cJSON *data;
	const u_char *bytes;
	char *revision, *cursor;
	size_t length;
	uint64_t end, oldest;
	int changed, matched, timed_out = get_timer() >= wait->deadline;

	if (wait->status) {
		data = mcp_status_snapshot(wait->session, wait->pane);
		cJSON_DeleteItemFromObjectCaseSensitive(data, "revision");
		revision = mcp_revision(data);
		changed = strcmp(revision, wait->revision) != 0;
		if (!changed && !timed_out) {
			free(revision);
			cJSON_Delete(data);
			return (NULL);
		}
		cJSON_AddStringToObject(data, "revision", revision);
		cJSON_AddBoolToObject(data, "changed", changed);
		free(revision);
	} else {
		if (s == NULL || wp == NULL || !session_has(s, wp->window))
			return (mcp_tool_result(ms, NULL, "Pane left the operation session or was destroyed"));
		end = mcp_output_end(wp);
		bytes = mcp_output_data(wp, &length);
		oldest = end - length;
		matched = wait->screen && mcp_screen_matches(ms, s, wp, wait->text);
		if (wait->cursor < oldest && !matched)
			return (mcp_tool_result(ms, NULL, "Output gap while waiting; read_output reports the loss"));
		if (!matched)
			matched = mcp_contains(length != 0 ? bytes + wait->cursor - oldest :
		    (const u_char *)"", end - wait->cursor, wait->text);
		if (!matched && !timed_out)
			return (NULL);
		data = cJSON_CreateObject();
		cJSON_AddBoolToObject(data, "matched", matched);
		cursor = mcp_cursor(wp, end);
		cJSON_AddStringToObject(data, "cursor", cursor);
		free(cursor);
		cJSON_AddItemToObject(data, "target", mcp_target_data(s,
		    winlink_find_by_window(&s->windows, wp->window), wp));
	}
	cJSON_AddBoolToObject(data, "timed_out", timed_out &&
	    !(wait->status ? changed : matched));
	return (mcp_tool_result(ms, data, NULL));
}

static cJSON *
mcp_wait_start(struct mcp_state *ms, struct session *s, struct window_pane *wp,
    const char *name, const cJSON *args, const cJSON *id, cJSON **error)
{
	struct mcp_wait *wait, *existing;
	const cJSON *timeout = mcp_field(args, "timeout_ms");
	const char *value;
	cJSON *result, *data, *captured;
	char *revision;
	u_int count = 0;

	for (existing = ms->waits; existing != NULL; existing = existing->next) {
		if (++count >= 16) {
			*error = mcp_error(-32602, "Too many pending waits");
			return (NULL);
		}
	}
	wait = xcalloc(1, sizeof *wait);
	wait->id = cJSON_Duplicate(id, 1);
	wait->session = s->id;
	wait->pane = wp->id;
	wait->status = strcmp(name, "wait_for_status_change") == 0;
	wait->deadline = get_timer() + (timeout != NULL ? timeout->valueint : 30000);
	if (wait->status) {
		data = mcp_status(s, wp);
		cJSON_DeleteItemFromObjectCaseSensitive(data, "revision");
		revision = mcp_revision(data);
		cJSON_Delete(data);
		value = mcp_string(args, "after");
		wait->revision = value != NULL ? xstrdup(value) : xstrdup(revision);
		free(revision);
	} else {
		wait->text = xstrdup(mcp_string(args, "text"));
		wait->cursor = mcp_output_end(wp);
		value = mcp_string(args, "cursor");
		wait->screen = value == NULL;
		if (value != NULL && !mcp_parse_cursor(wp, value, &wait->cursor)) {
			mcp_wait_free(wait);
			return (mcp_tool_result(ms, NULL, "Invalid output cursor"));
		}
		/* Without a cursor, existing screen text also satisfies the wait. */
		if (value == NULL) {
			captured = mcp_capture(ms, s, wp, 0);
			value = mcp_string(mcp_field(captured, "structuredContent"), "text");
			if (value != NULL && strstr(value, wait->text) != NULL) {
				data = cJSON_CreateObject();
				cJSON_AddBoolToObject(data, "matched", 1);
				cJSON_AddBoolToObject(data, "timed_out", 0);
				revision = mcp_cursor(wp, wait->cursor);
				cJSON_AddStringToObject(data, "cursor", revision);
				free(revision);
				cJSON_AddItemToObject(data, "target", mcp_target_data(s,
				    winlink_find_by_window(&s->windows, wp->window), wp));
				cJSON_Delete(captured);
				mcp_wait_free(wait);
				return (mcp_tool_result(ms, data, NULL));
			}
			cJSON_Delete(captured);
		}
	}
	result = mcp_wait_evaluate(ms, wait);
	if (result != NULL) {
		mcp_wait_free(wait);
		return (result);
	}
	wait->next = ms->waits;
	ms->waits = wait;
	ms->deferred = 1;
	return (NULL);
}

static char *
mcp_uri(u_int session, int64_t pane)
{
	char *uri;

	if (pane == -3)
		xasprintf(&uri, "tmux://server-%ld/help", (long)getpid());
	else if (pane == -2)
		xasprintf(&uri, "tmux://server-%ld/context", (long)getpid());
	else if (pane == -1)
		xasprintf(&uri, "tmux://server-%ld/sessions/%u/status", (long)getpid(), session);
	else
		xasprintf(&uri, "tmux://server-%ld/sessions/%u/panes/%u/status",
		    (long)getpid(), session, (u_int)pane);
	return (uri);
}

static cJSON *
mcp_resource_snapshot(struct mcp_state *ms, u_int session, int64_t pane)
{
	struct session *s;
	struct window_pane *wp;
	cJSON *data, *panes;

	if (pane == -3)
		return (cJSON_CreateString(mcp_help_text()));
	if (pane == -2)
		return (mcp_context(ms));
	if (pane >= 0)
		return (mcp_status_snapshot(session, pane));
	s = session_find_by_id(session);
	data = cJSON_CreateObject();
	cJSON_AddBoolToObject(data, "exists", s != NULL);
	mcp_add_id(data, "session_id", '$', session);
	panes = cJSON_CreateArray();
	if (s != NULL) {
		cJSON_AddStringToObject(data, "session_name", s->name);
		if (s->curw != NULL)
			mcp_add_id(data, "selected_window_id", '@', s->curw->window->id);
		RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
			if (session_has(s, wp->window))
				cJSON_AddItemToArray(panes, mcp_status(s, wp));
		}
	}
	cJSON_AddItemToObject(data, "panes", panes);
	return (data);
}

static void
mcp_add_resource(cJSON *array, u_int session, int64_t pane)
{
	cJSON *item = cJSON_CreateObject();
	char *uri = mcp_uri(session, pane);

	cJSON_AddStringToObject(item, "uri", uri);
	cJSON_AddStringToObject(item, "name", pane == -3 ? "Native MCP help" : pane == -2 ? "Topic context" :
	    pane == -1 ? "Topic agent status" : "Pane agent status");
	cJSON_AddStringToObject(item, "mimeType", pane == -3 ? "text/markdown" : "application/json");
	cJSON_AddItemToArray(array, item);
	free(uri);
}

static cJSON *
mcp_resources_list(struct mcp_state *ms, struct session *s)
{
	cJSON *result = cJSON_CreateObject(), *array = cJSON_CreateArray();
	struct window_pane *wp;

	mcp_add_resource(array, 0, -2);
	mcp_add_resource(array, 0, -3);
	if (s != NULL) {
		mcp_add_resource(array, s->id, -1);
		RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
			if (session_has(s, wp->window))
				mcp_add_resource(array, s->id, wp->id);
		}
	}
	cJSON_AddItemToObject(result, "resources", array);
	(void)ms;
	return (result);
}

/* Resolve only canonical URIs with an explicit operation session. */
static int
mcp_resolve_resource(struct mcp_state *ms, const cJSON *params,
    u_int *session, int64_t *pane)
{
	const char *uri = mcp_string(params, "uri"), *number, *slash;
	struct session *s;
	const char *why = NULL, *cause;
	char *expected, *prefix, *digits;
	u_int sid, pid;
	int valid;

	if (uri == NULL || strlen(uri) > 256)
		return (0);
	expected = mcp_uri(0, -2);
	if (strcmp(uri, expected) == 0) {
		*session = 0;
		*pane = -2;
		free(expected);
		return (1);
	}
	free(expected);
	expected = mcp_uri(0, -3);
	if (strcmp(uri, expected) == 0) {
		*session = 0;
		*pane = -3;
		free(expected);
		return (1);
	}
	free(expected);
	s = mcp_operation_session(ms, params, &why);
	if (s == NULL) {
		if (!ms->bound || mcp_field(params, "session_id") != NULL)
			return (0);
		sid = ms->session_id;
	} else
		sid = s->id;
	*session = sid;
	expected = mcp_uri(sid, -1);
	if (strcmp(uri, expected) == 0) {
		*pane = -1;
		free(expected);
		return (1);
	}
	free(expected);
	xasprintf(&prefix, "tmux://server-%ld/sessions/%u/panes/", (long)getpid(), sid);
	if (strncmp(uri, prefix, strlen(prefix)) != 0) {
		free(prefix);
		return (0);
	}
	number = uri + strlen(prefix);
	free(prefix);
	slash = strchr(number, '/');
	if (slash == NULL || slash == number || slash - number > 10 || strcmp(slash, "/status") != 0)
		return (0);
	digits = xstrndup(number, slash - number);
	pid = strtonum(digits, 0, UINT_MAX, &cause);
	free(digits);
	if (cause != NULL)
		return (0);
	*pane = pid;
	expected = mcp_uri(sid, pid);
	valid = strcmp(uri, expected) == 0;
	free(expected);
	return (valid);
}

static cJSON *
mcp_resource_request(struct mcp_state *ms, const char *method,
    const cJSON *params, cJSON **error)
{
	struct mcp_subscription *subscription, **previous;
	struct session *s;
	const char *uri = mcp_string(params, "uri"), *why = NULL;
	u_int session, count = 0;
	int64_t pane;
	cJSON *result, *contents, *entry, *data;
	char *text;

	if ((mcp_field(params, "session_id") != NULL &&
	    !mcp_valid_id(mcp_string(params, "session_id"), '$')) ||
	    (mcp_field(params, "allow_cross_session") != NULL &&
	    !cJSON_IsBool(mcp_field(params, "allow_cross_session"))))
		goto invalid;
	if (strcmp(method, "resources/templates/list") == 0) {
		result = cJSON_CreateObject();
		cJSON_AddItemToObject(result, "resourceTemplates", cJSON_CreateArray());
		return (result);
	}
	if (strcmp(method, "resources/list") == 0) {
		if (mcp_field(params, "cursor") != NULL)
			goto invalid;
		s = mcp_home(ms);
		if (mcp_field(params, "session_id") != NULL) {
			s = mcp_operation_session(ms, params, &why);
			if (s == NULL)
				goto invalid;
		}
		return (mcp_resources_list(ms, s));
	}
	if (!mcp_resolve_resource(ms, params, &session, &pane))
		goto invalid;
	if (strcmp(method, "resources/read") == 0) {
		data = mcp_resource_snapshot(ms, session, pane);
		text = pane == -3 ? xstrdup(mcp_help_text()) : cJSON_PrintUnformatted(data);
		cJSON_Delete(data);
		if (strlen(text) > MCP_MAX_REPLY / 2) {
			free(text);
			*error = mcp_error(-32002, "Resource too large; read individual panes");
			return (NULL);
		}
		result = cJSON_CreateObject();
		contents = cJSON_CreateArray();
		entry = cJSON_CreateObject();
		cJSON_AddStringToObject(entry, "uri", uri);
		cJSON_AddStringToObject(entry, "mimeType", pane == -3 ? "text/markdown" : "application/json");
		cJSON_AddStringToObject(entry, "text", text);
		free(text);
		cJSON_AddItemToArray(contents, entry);
		cJSON_AddItemToObject(result, "contents", contents);
		return (result);
	}
	previous = &ms->subscriptions;
	while ((subscription = *previous) != NULL) {
		count++;
		if (strcmp(subscription->uri, uri) == 0)
			break;
		previous = &subscription->next;
	}
	if (strcmp(method, "resources/unsubscribe") == 0) {
		if (subscription != NULL) {
			*previous = subscription->next;
			free(subscription->uri);
			free(subscription->snapshot);
			free(subscription);
		}
	} else if (strcmp(method, "resources/subscribe") == 0) {
		if (subscription == NULL) {
			if (count >= 32)
				goto invalid;
			subscription = xcalloc(1, sizeof *subscription);
			subscription->uri = xstrdup(uri);
			subscription->session = session;
			subscription->pane = pane;
			data = mcp_resource_snapshot(ms, session, pane);
			subscription->snapshot = mcp_revision(data);
			cJSON_Delete(data);
			*previous = subscription;
		}
	} else {
		*error = mcp_error(-32601, "Method not found");
		return (NULL);
	}
	return (cJSON_CreateObject());
invalid:
	*error = mcp_error(-32602, "Invalid resource URI, scope or parameters");
	return (NULL);
}

static void
mcp_tick(__unused int fd, __unused short events, void *data)
{
	struct mcp_state *ms = data;
	struct mcp_wait *wait, **previous = &ms->waits;
	struct mcp_subscription *subscription;
	cJSON *result, *reply, *snapshot;
	char *revision;
	struct timeval interval = { 0, 100000 };

	if (ms->client->flags & (CLIENT_EXIT|CLIENT_DEAD))
		return;
	if (EVBUFFER_LENGTH(ms->write_event->output) >= MCP_HIGH_WATER)
		goto again;
	while ((wait = *previous) != NULL) {
		result = mcp_wait_evaluate(ms, wait);
		if (result == NULL) {
			previous = &wait->next;
			continue;
		}
		reply = cJSON_CreateObject();
		cJSON_AddStringToObject(reply, "jsonrpc", "2.0");
		cJSON_AddItemToObject(reply, "id", cJSON_Duplicate(wait->id, 1));
		cJSON_AddItemToObject(reply, "result", result);
		mcp_send(ms, reply);
		*previous = wait->next;
		mcp_wait_free(wait);
		if (EVBUFFER_LENGTH(ms->write_event->output) >= MCP_HIGH_WATER)
			goto again;
	}
	for (subscription = ms->subscriptions; subscription != NULL; subscription = subscription->next) {
		snapshot = mcp_resource_snapshot(ms, subscription->session, subscription->pane);
		revision = mcp_revision(snapshot);
		cJSON_Delete(snapshot);
		if (strcmp(revision, subscription->snapshot) != 0) {
			mcp_notify(ms, "notifications/resources/updated", subscription->uri);
			free(subscription->snapshot);
			subscription->snapshot = revision;
		} else
			free(revision);
	}
	snapshot = mcp_resources_list(ms, mcp_home(ms));
	revision = mcp_revision(snapshot);
	cJSON_Delete(snapshot);
	if (ms->catalog != NULL && strcmp(ms->catalog, revision) != 0)
		mcp_notify(ms, "notifications/resources/list_changed", NULL);
	free(ms->catalog);
	ms->catalog = revision;
again:
	evtimer_add(&ms->tick, &interval);
}

static void
mcp_cancel(struct mcp_state *ms, const cJSON *id)
{
	struct mcp_wait *wait, **previous = &ms->waits;
	char *value = cJSON_PrintUnformatted(id), *candidate;

	while ((wait = *previous) != NULL) {
		candidate = cJSON_PrintUnformatted(wait->id);
		if (strcmp(value, candidate) == 0) {
			free(candidate);
			*previous = wait->next;
			mcp_wait_free(wait);
			break;
		}
		free(candidate);
		previous = &wait->next;
	}
	free(value);
}

static char *
mcp_request(struct mcp_state *ms, const char *line, size_t length)
{
	cJSON *request = NULL, *id = NULL, *result = NULL, *error = NULL;
	cJSON *reply, *caps, *info, *wire_id = NULL, *cancel;
	struct mcp_wait *waiting;
	struct timeval interval = { 0, 100000 };
	const cJSON *params;
	const char *method, *version, *end, *cause;
	char *number_id = NULL, *cancel_id = NULL, *serialized, *a, *b;
	u_int budget = 16384;

	if (memchr(line, '\0', length) != NULL || !mcp_utf8(line, length) ||
	    !mcp_lex(line, &number_id, &cancel_id))
		goto parse_error;
	request = cJSON_ParseWithLengthOpts(line, length + 1, &end, 1);
	if (request == NULL || !mcp_tree_valid(request, &budget))
		goto parse_error;
	id = mcp_field(request, "id");
	version = mcp_string(request, "jsonrpc");
	method = mcp_string(request, "method");
	params = mcp_field(request, "params");
	if (!cJSON_IsObject(request) || version == NULL ||
	    strcmp(version, "2.0") != 0 || method == NULL ||
	    (id != NULL && !cJSON_IsString(id) && !cJSON_IsNumber(id))) {
		id = NULL;
		error = mcp_error(-32600, "Invalid Request");
		goto respond;
	}
	if (id == NULL) {
		if (strcmp(method, "notifications/initialized") == 0 && ms->phase == 1) {
			ms->phase = 2;
			info = mcp_resources_list(ms, mcp_home(ms));
			ms->catalog = mcp_revision(info);
			cJSON_Delete(info);
			evtimer_add(&ms->tick, &interval);
		} else if (strcmp(method, "notifications/cancelled") == 0) {
			cancel = mcp_field(params, "requestId");
			if (cJSON_IsString(cancel))
				mcp_cancel(ms, cancel);
			else if (cJSON_IsNumber(cancel) && cancel_id != NULL) {
				cancel = cJSON_CreateRaw(cancel_id);
				mcp_cancel(ms, cancel);
				cJSON_Delete(cancel);
			}
		}
		goto done;
	}
	wire_id = cJSON_IsNumber(id) && number_id != NULL ?
	    cJSON_CreateRaw(number_id) : cJSON_Duplicate(id, 1);
	a = cJSON_PrintUnformatted(wire_id);
	for (waiting = ms->waits; waiting != NULL; waiting = waiting->next) {
		b = cJSON_PrintUnformatted(waiting->id);
		if (strcmp(a, b) == 0) {
			free(b);
			free(a);
			error = mcp_error(-32600, "Request ID is already pending");
			goto respond;
		}
		free(b);
	}
	free(a);
	if (params != NULL && !cJSON_IsObject(params)) {
		error = mcp_error(-32602, "Invalid params");
		goto respond;
	}
	if (strcmp(method, "ping") == 0)
		result = cJSON_CreateObject();
	else if (strcmp(method, "initialize") == 0) {
		version = mcp_string(params, "protocolVersion");
		info = mcp_field(params, "clientInfo");
		if (ms->phase != 0 || version == NULL ||
		    !cJSON_IsObject(mcp_field(params, "capabilities")) ||
		    mcp_string(info, "name") == NULL || mcp_string(info, "version") == NULL) {
			error = mcp_error(-32602, "Invalid initialization");
			goto respond;
		}
		if (strcmp(version, "2024-11-05") != 0 &&
		    strcmp(version, "2025-03-26") != 0 &&
		    strcmp(version, "2025-06-18") != 0)
			version = MCP_VERSION;
		result = cJSON_CreateObject();
		cJSON_AddStringToObject(result, "protocolVersion", version);
		caps = cJSON_CreateObject();
		cJSON_AddItemToObject(caps, "tools", cJSON_CreateObject());
		cJSON_AddItemToObject(caps, "prompts", cJSON_CreateObject());
		info = cJSON_CreateObject();
		cJSON_AddBoolToObject(info, "subscribe", 1);
		cJSON_AddBoolToObject(info, "listChanged", 1);
		cJSON_AddItemToObject(caps, "resources", info);
		cJSON_AddItemToObject(result, "capabilities", caps);
		info = cJSON_CreateObject();
		cJSON_AddStringToObject(info, "name", "tmux");
		cJSON_AddStringToObject(info, "version", getversion());
		cJSON_AddItemToObject(result, "serverInfo", info);
		info = mcp_context(ms);
		a = cJSON_PrintUnformatted(info);
		cJSON_Delete(info);
		xasprintf(&b, "One terminal tab/topic is one tmux SESSION. A server holds multiple sessions; windows belong to sessions. Call get_context first. This connection's home session is fixed, independent of terminal focus. Creation defaults to home. For another topic specify session_id AND allow_cross_session=true; move_window also needs destination_session_id. Never guess a session from the most recently active client. Discover the Markdown help with resources/list and workflow templates with prompts/list. Home context: %s", a);
		cJSON_AddStringToObject(result, "instructions", b);
		free(a);
		free(b);
		ms->phase = 1;
	} else if (ms->phase != 2)
		error = mcp_error(-32600, "Client must initialize first");
	else if (strcmp(method, "prompts/list") == 0) {
		if (mcp_field(params, "cursor") != NULL)
			error = mcp_error(-32602, "Invalid cursor");
		else
			result = mcp_prompts_list();
	} else if (strcmp(method, "prompts/get") == 0) {
		result = mcp_prompt_get(params, &cause);
		if (result == NULL)
			error = mcp_error(-32602, cause);
	} else if (strcmp(method, "tools/list") == 0) {
		if (mcp_field(params, "cursor") != NULL)
			error = mcp_error(-32602, "Invalid cursor");
		else
			result = mcp_list_tools();
	} else if (strcmp(method, "tools/call") == 0) {
		ms->deferred = 0;
		result = mcp_call_tool(ms, params, wire_id, &error);
		if (ms->deferred)
			goto done;
	} else if (strncmp(method, "resources/", 10) == 0)
		result = mcp_resource_request(ms, method, params, &error);
	else
		error = mcp_error(-32601, "Method not found");
	goto respond;

parse_error:
	id = NULL;
	error = mcp_error(-32700, "Parse error");
respond:
	reply = cJSON_CreateObject();
	cJSON_AddStringToObject(reply, "jsonrpc", "2.0");
	if (cJSON_IsNumber(id) && number_id != NULL)
		cJSON_AddRawToObject(reply, "id", number_id);
	else if (id != NULL)
		cJSON_AddItemToObject(reply, "id", cJSON_Duplicate(id, 1));
	else
		cJSON_AddNullToObject(reply, "id");
	if (error != NULL)
		cJSON_AddItemToObject(reply, "error", error);
	else
		cJSON_AddItemToObject(reply, "result", result);
	serialized = cJSON_PrintUnformatted(reply);
	cJSON_Delete(reply);
	cJSON_Delete(request);
	cJSON_Delete(wire_id);
	free(cancel_id);
	free(number_id);
	return (serialized);
done:
	cJSON_Delete(request);
	cJSON_Delete(wire_id);
	free(cancel_id);
	free(number_id);
	return (NULL);
}

static void
mcp_error_callback(__unused struct bufferevent *event, short what, void *data)
{
	struct client *c = data;
	struct mcp_state *ms = c->mcp_state;

	if (what & EVBUFFER_READ) {
		ms->eof = 1;
		bufferevent_disable(ms->read_event, EV_READ);
		mcp_read(ms->read_event, c);
	} else {
		bufferevent_disable(ms->write_event, EV_WRITE);
		evbuffer_drain(ms->write_event->output,
		    EVBUFFER_LENGTH(ms->write_event->output));
		c->flags |= CLIENT_EXIT;
	}
}

static void
mcp_write_callback(__unused struct bufferevent *event, void *data)
{
	struct client *c = data;
	struct mcp_state *ms = c->mcp_state;
	struct timeval now = { 0, 0 };

	if (c->flags & CLIENT_EXIT)
		return;
	if (!ms->eof)
		bufferevent_enable(ms->read_event, EV_READ);
	if (EVBUFFER_LENGTH(ms->read_event->input) != 0 || ms->eof)
		evtimer_add(&ms->dispatch, &now);
}

static void
mcp_read(__unused struct bufferevent *event, void *data)
{
	struct client *c = data;
	struct mcp_state *ms = c->mcp_state;
	struct evbuffer *input = ms->read_event->input;
	struct timeval now = { 0, 0 };
	char *line, *reply;
	size_t length;
	u_int count = 0;

	while (~c->flags & CLIENT_EXIT) {
		if (EVBUFFER_LENGTH(ms->write_event->output) >= MCP_HIGH_WATER) {
			bufferevent_disable(ms->read_event, EV_READ);
			return;
		}
		line = evbuffer_readln(input, &length, EVBUFFER_EOL_LF);
		if (line == NULL) {
			if (EVBUFFER_LENGTH(input) > MCP_MAX_REQUEST || ms->eof) {
				if (EVBUFFER_LENGTH(input) != 0) {
					/* Reject incomplete or oversized frames. */
					reply = mcp_request(ms, "{", 1);
					bufferevent_write(ms->write_event, reply, strlen(reply));
					bufferevent_write(ms->write_event, "\n", 1);
					free(reply);
				}
				c->flags |= CLIENT_EXIT;
			}
			return;
		}
		if (length > MCP_MAX_REQUEST) {
			free(line);
			line = xstrdup("{");
			length = 1;
			c->flags |= CLIENT_EXIT;
		}
		reply = mcp_request(ms, line, length);
		free(line);
		if (reply != NULL) {
			bufferevent_write(ms->write_event, reply, strlen(reply));
			bufferevent_write(ms->write_event, "\n", 1);
			free(reply);
		}
		if (++count == 32) {
			evtimer_add(&ms->dispatch, &now);
			return;
		}
	}
}

static void
mcp_dispatch(__unused int fd, __unused short events, void *data)
{
	struct client *c = data;

	mcp_read(c->mcp_state->read_event, c);
}

void
mcp_start(struct client *c)
{
	struct mcp_state *ms;
	cJSON_Hooks hooks = { xmalloc, free };

	if (c->mcp_state != NULL)
		return;
	ms = xcalloc(1, sizeof *ms);
	cJSON_InitHooks(&hooks);
	c->mcp_state = ms;
	ms->client = c;
	mcp_infer_scope(ms);
	setblocking(c->fd, 0);
	setblocking(c->out_fd, 0);
	ms->read_event = bufferevent_new(c->fd, mcp_read, NULL,
	    mcp_error_callback, c);
	ms->write_event = bufferevent_new(c->out_fd, NULL, mcp_write_callback,
	    mcp_error_callback, c);
	if (ms->read_event == NULL || ms->write_event == NULL)
		fatalx("out of memory");
	evtimer_set(&ms->dispatch, mcp_dispatch, c);
	evtimer_set(&ms->tick, mcp_tick, ms);
	/* Leave room above the framing limit so libevent's high watermark
	 * cannot suspend reads before we reject an oversized frame. */
	bufferevent_setwatermark(ms->read_event, EV_READ, 0, 2 * MCP_MAX_REQUEST);
	bufferevent_setwatermark(ms->write_event, EV_WRITE, MCP_HIGH_WATER / 2, 0);
	bufferevent_enable(ms->read_event, EV_READ);
	bufferevent_enable(ms->write_event, EV_WRITE);
}

int
mcp_all_done(struct client *c)
{
	return (EVBUFFER_LENGTH(c->mcp_state->write_event->output) == 0);
}

void
mcp_stop(struct client *c)
{
	struct mcp_state *ms = c->mcp_state;
	struct mcp_wait *wait;
	struct mcp_subscription *subscription;

	if (ms == NULL)
		return;
	evtimer_del(&ms->dispatch);
	evtimer_del(&ms->tick);
	while ((wait = ms->waits) != NULL) {
		ms->waits = wait->next;
		mcp_wait_free(wait);
	}
	while ((subscription = ms->subscriptions) != NULL) {
		ms->subscriptions = subscription->next;
		free(subscription->uri);
		free(subscription->snapshot);
		free(subscription);
	}
	free(ms->catalog);
	bufferevent_free(ms->read_event);
	bufferevent_free(ms->write_event);
	free(ms->scope_source);
	free(ms->scope_error);
	free(ms->origin_pane);
	free(ms);
	c->mcp_state = NULL;
}
