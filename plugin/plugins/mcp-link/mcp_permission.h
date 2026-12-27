#pragma once
/* @req SEC-29. Which permission a tool or control verb needs, as values.json lists it; one in no list is refused. */
#include <stdbool.h>
#include <stddef.h>

typedef enum {
    MCP_SCREENS, MCP_LOGS, MCP_NETWORK_DISCOVERY, MCP_NETWORK_REQUESTS, MCP_BLUETOOTH, MCP_SCRIPTS, MCP_PERMISSIONS,
    MCP_FREE,        /* a tool that needs none */
    MCP_UNKNOWN,
} mcp_permission_t;

const char *mcp_permission_name(mcp_permission_t permission);
/* `panel_ctrl` itself is MCP_FREE: its verb decides. */
mcp_permission_t mcp_tool_needs(const char *tool);
/* By the line's first word alone; `*on_screen` when it works only while an agent screen is shown. */
mcp_permission_t mcp_verb_needs(const char *line, bool *on_screen);
