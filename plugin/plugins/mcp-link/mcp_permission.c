/* @req SEC-29 */
#include "mcp_permission.h"

#include <string.h>

static const struct {
    const char *name, *tools, *verbs;
} PERMISSIONS[MCP_PERMISSIONS] = {
    [MCP_SCREENS] = {"screens", "", "ALIVE INFO HEALTH MEM WAKE"},
    [MCP_LOGS] = {"logs", "panel_log", "DEBUG"},
    [MCP_NETWORK_DISCOVERY] = {"network-discovery",
                               "panel_net_scope panel_net_discover panel_net_ping panel_net_portscan panel_net_mdns panel_net_ssdp",
                               "SCOPE DISCOVER PING PORTSCAN SSDPSCAN MDNSSCAN"},
    [MCP_NETWORK_REQUESTS] = {"network-requests", "panel_http", ""},
    [MCP_BLUETOOTH] = {"bluetooth", "panel_ble_scan", "BLESCAN"},
    [MCP_SCRIPTS] = {"scripts", "panel_py_arm panel_py_run panel_py_console", "PLUGSTART PLUGSTOP"},
};
static const char SCREEN_VERBS[] = "TREE TAP DOWN MOVE UP SWIPE SCROLL SCROLLTO";
static const char FREE_TOOLS[] = "panel_py_stop panel_ctrl";

static bool listed(const char *words, const char *word, size_t length)
{
    while (length && *words) {
        size_t span = strcspn(words, " ");
        if (span == length && !memcmp(words, word, length)) {
            return true;
        }
        words += span;
        words += *words == ' ';
    }
    return false;
}

const char *mcp_permission_name(mcp_permission_t permission)
{
    return permission < MCP_PERMISSIONS ? PERMISSIONS[permission].name : "";
}

mcp_permission_t mcp_tool_needs(const char *tool)
{
    size_t length = strlen(tool);
    for (int permission = 0; permission < MCP_PERMISSIONS; permission++) {
        if (listed(PERMISSIONS[permission].tools, tool, length)) {
            return (mcp_permission_t) permission;
        }
    }
    return listed(FREE_TOOLS, tool, length) ? MCP_FREE : MCP_UNKNOWN;
}

mcp_permission_t mcp_verb_needs(const char *line, bool *on_screen)
{
    size_t length = strcspn(line, " ");
    *on_screen = listed(SCREEN_VERBS, line, length);
    if (*on_screen) {
        return MCP_SCREENS;
    }
    for (int permission = 0; permission < MCP_PERMISSIONS; permission++) {
        if (listed(PERMISSIONS[permission].verbs, line, length)) {
            return (mcp_permission_t) permission;
        }
    }
    return MCP_UNKNOWN;
}
