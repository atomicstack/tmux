/* Exercise the production MCP transport over pipes with real tmux state.
 * Reuse tmux.c's globals and helpers, but provide a socket-free test main. */
int tmux_program_main(int, char **);
#define main tmux_program_main
#include "../tmux.c"
#undef main


static struct window_pane *fixture_pane;
static struct session *fixture_session;
static struct event fixture_event;
static int fixture_step;
static const char *fixture_mode;

static void
fixture_change(__unused int fd, __unused short what, __unused void *data)
{
	struct timeval later = { 0, 150000 };
	const char *chunk;

	if (strcmp(fixture_mode, "deleted") == 0) {
		session_destroy(fixture_session, 1, __func__);
		return;
	}
	if (strcmp(fixture_mode, "removed") == 0) {
		window_remove_pane(fixture_pane->window, fixture_pane);
		return;
	}
	if (strcmp(fixture_mode, "binary") == 0) {
		const u_char binary[] = { 'A', 0, 0xff, 0x1b, '\n' };
		mcp_output_record(fixture_pane, binary, sizeof binary);
		return;
	}
	if (strcmp(fixture_mode, "input") == 0) {
		struct evbuffer *buffer = fixture_pane->event->output;
		mcp_output_record(fixture_pane, EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
		evbuffer_drain(buffer, EVBUFFER_LENGTH(buffer));
		return;
	}
	if (strcmp(fixture_mode, "overflow") == 0) {
		char *large = xmalloc(300000);
		memset(large, 'x', 300000);
		mcp_output_record(fixture_pane, large, 300000);
		free(large);
		return;
	}
	chunk = fixture_step++ == 0 ? "rea" :
	    "dy\r\n\033]7501;state=done:app=codex\007\033]7501;state=clear:id=sub1\007";
	input_parse_buffer(fixture_pane, (const u_char *)chunk, strlen(chunk));
	if (fixture_step == 1)
		evtimer_add(&fixture_event, &later);
}

int
main(int argc, char **argv)
{
	const struct options_table_entry *oe;
	struct event_base *base;
	struct client client;
	struct session *session;
	struct window *window;
	struct window_pane *pane;
	struct winlink *wl;
	struct screen_write_ctx ctx;
	struct program_status ps;
	char *cause = NULL;

	fixture_mode = argc > 1 ? argv[1] : "default";
	setlocale(LC_CTYPE, "C.UTF-8");
	signal(SIGPIPE, SIG_IGN);
	base = osdep_event_init();
	global_environ = environ_create();
	global_options = options_create(NULL);
	global_s_options = options_create(NULL);
	global_w_options = options_create(NULL);
	for (oe = options_table; oe->name != NULL; oe++) {
		if (oe->scope & OPTIONS_TABLE_SERVER)
			options_default(global_options, oe);
		if (oe->scope & OPTIONS_TABLE_SESSION)
			options_default(global_s_options, oe);
		if (oe->scope & OPTIONS_TABLE_WINDOW)
			options_default(global_w_options, oe);
	}
	socket_path = "/tmp/tmux-mcp-test-unused";
	if (strcmp(fixture_mode, "empty") != 0) {
		session = session_create("test", "test \"quoted\" λ", "/tmp",
		    environ_create(), options_create(global_s_options), NULL);
		window = window_create(80, 4, 0, 0);
		window->name = xstrdup("editor");
		pane = window_add_pane(window, NULL, 20, 0);
		pane->ictx = input_init(pane, &pane->palette);
		window_set_active_pane(window, pane, 0);
		layout_init(window, pane);
		wl = session_attach(session, window, -1, &cause);
		if (wl == NULL)
			errx(1, "session_attach: %s", cause);
		session_set_current(session, wl);
		screen_write_start(&ctx, &pane->base);
		screen_write_puts(&ctx, &grid_default_cell, "hello \"MCP\" λ");
		screen_write_stop(&ctx);
		pane->program_state = xstrdup("working");
		pane->program_name = xstrdup("codex");
		pane->program_time = 1234567891;
		memset(&ps, 0, sizeof ps);
		ps.id = xstrdup("sub1");
		ps.state = xstrdup("blocked");
		ps.kind = xstrdup("question");
		ps.time = 1234567890;
		window_pane_set_program_status(pane, &ps);
		free(ps.id);
		free(ps.state);
		free(ps.kind);
		fixture_pane = pane;
		fixture_session = session;
		if (strcmp(fixture_mode, "stale") == 0) {
			pane->program_time = time(NULL);
			options_set_string(session->options, "@ps-stale-after", 0, "%s", "1");
		}
		if (strcmp(fixture_mode, "multi") == 0 || strcmp(fixture_mode, "deleted") == 0 ||
		    strcmp(fixture_mode, "explicit") == 0) {
			session = session_create("other", "other topic", "/tmp",
			    environ_create(), options_create(global_s_options), NULL);
			window = window_create(80, 4, 0, 0);
			window->name = xstrdup("other editor");
			pane = window_add_pane(window, NULL, 20, 0);
			window_set_active_pane(window, pane, 0);
			layout_init(window, pane);
			wl = session_attach(session, window, -1, &cause);
			session_set_current(session, wl);
		}
	}
	memset(&client, 0, sizeof client);
	client.environ = environ_create();
	if (strcmp(fixture_mode, "empty") != 0 && strcmp(fixture_mode, "unbound") != 0) {
		environ_set(client.environ, "TMUX_PANE", 0, "%%0");
		environ_set(client.environ, "TMUX", 0, "%s,%ld,0", socket_path, (long)getpid());
	}
	if (strcmp(fixture_mode, "explicit") == 0)
		client.mcp_target = xstrdup("$1");
	if (strcmp(fixture_mode, "missing") == 0)
		client.mcp_target = xstrdup("$999");
	if (strcmp(fixture_mode, "readonly") == 0)
		client.flags |= CLIENT_READONLY;
	if (strcmp(fixture_mode, "other-server") == 0)
		environ_set(client.environ, "TMUX", 0, "/tmp/different-server,12345,0");
	if (strcmp(fixture_mode, "input") == 0) {
		fixture_pane->fd = dup(STDERR_FILENO);
		fixture_pane->event = bufferevent_new(-1, NULL, NULL, NULL, NULL);
	}
	client.fd = STDIN_FILENO;
	client.out_fd = STDOUT_FILENO;
	mcp_start(&client);
	if (strcmp(fixture_mode, "stream") == 0 || strcmp(fixture_mode, "overflow") == 0 ||
	    strcmp(fixture_mode, "removed") == 0 || strcmp(fixture_mode, "deleted") == 0 ||
	    strcmp(fixture_mode, "input") == 0 || strcmp(fixture_mode, "binary") == 0) {
		struct timeval later = { 0, 150000 };
		evtimer_set(&fixture_event, fixture_change, NULL);
		evtimer_add(&fixture_event, &later);
	}
	while (!(client.flags & CLIENT_EXIT) || !mcp_all_done(&client)) {
		if (event_base_loop(base, EVLOOP_ONCE) != 0)
			errx(1, "event loop stopped before MCP drained");
	}
	mcp_stop(&client);
	return (0);
}
