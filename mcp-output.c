/* Bounded, lazily enabled raw pane output for MCP cursors. */
#include <sys/types.h>
#include <stdlib.h>
#include "tmux.h"

#define MCP_OUTPUT_LIMIT (256 * 1024)

struct mcp_output {
	struct evbuffer *buffer;
	uint64_t end;
};

void
mcp_output_enable(struct window_pane *wp)
{
	if (wp->mcp_output != NULL)
		return;
	wp->mcp_output = xcalloc(1, sizeof *wp->mcp_output);
	wp->mcp_output->buffer = evbuffer_new();
	if (wp->mcp_output->buffer == NULL)
		fatalx("out of memory");
}

void
mcp_output_record(struct window_pane *wp, const void *bytes, size_t length)
{
	struct mcp_output *output = wp->mcp_output;
	const u_char *data = bytes;
	size_t size;

	if (output == NULL || length == 0)
		return;
	output->end += length;
	if (length > MCP_OUTPUT_LIMIT) {
		data += length - MCP_OUTPUT_LIMIT;
		length = MCP_OUTPUT_LIMIT;
	}
	size = EVBUFFER_LENGTH(output->buffer);
	if (size + length > MCP_OUTPUT_LIMIT)
		evbuffer_drain(output->buffer, size + length - MCP_OUTPUT_LIMIT);
	evbuffer_add(output->buffer, data, length);
}

uint64_t
mcp_output_end(struct window_pane *wp)
{
	mcp_output_enable(wp);
	return (wp->mcp_output->end);
}

const u_char *
mcp_output_data(struct window_pane *wp, size_t *length)
{
	mcp_output_enable(wp);
	*length = EVBUFFER_LENGTH(wp->mcp_output->buffer);
	return (EVBUFFER_DATA(wp->mcp_output->buffer));
}

void
mcp_output_free(struct window_pane *wp)
{
	if (wp->mcp_output == NULL)
		return;
	evbuffer_free(wp->mcp_output->buffer);
	free(wp->mcp_output);
	wp->mcp_output = NULL;
}
