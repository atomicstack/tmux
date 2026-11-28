/* Discovery metadata shared by the native MCP protocol handlers. */
#ifndef TMUX_MCP_DOCS_H
#define TMUX_MCP_DOCS_H

#include "vendor/cJSON/cJSON.h"

void mcp_describe_input(const char *, cJSON *);
cJSON *mcp_output_schema(const char *);
const char *mcp_help_text(void);
cJSON *mcp_prompts_list(void);
cJSON *mcp_prompt_get(const cJSON *, const char **);

#endif
