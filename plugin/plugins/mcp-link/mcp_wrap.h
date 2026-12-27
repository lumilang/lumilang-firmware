#pragma once
/* @req SEC-29. An agent's document with the panel's own mark over it: the one way from the agent's screen to the MCP app that the agent does
 * not draw. The text is passed on as it is, but for its `root`, which goes into a box with the mark on top. */
#include <stdbool.h>
#include <stddef.h>

/* False when `json` has no top-level `root` object, two of them, or a top-level name with an escape in it, which could hide one. */
bool mcp_wrap(const char *json, size_t length, bool (*sink)(void *context, const char *bytes, size_t count), void *context);
