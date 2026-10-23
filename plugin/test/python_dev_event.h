/* A dev session event's fields, read the way the MCP side reads them: by key, no JSON parser. Both dev session host
 * tests (test_cap_python_dev.c, test_cap_python_dev_render.c) share it. @req DEV-49 */
#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* "key":<integer>; -1 when the event has no such key. */
static inline long event_number(const char *event, const char *key)
{
    char probe[32];
    snprintf(probe, sizeof probe, "\"%s\":", key);
    const char *at = strstr(event, probe);
    return at ? strtol(at + strlen(probe), NULL, 10) : -1;
}

/* "key":"<text>" into out (cut to room); "" when the event has no such key. */
static inline const char *event_text(const char *event, const char *key, char *out, size_t room)
{
    char probe[32];
    snprintf(probe, sizeof probe, "\"%s\":\"", key);
    const char *at = strstr(event, probe);
    out[0] = '\0';
    if (!at) return out;
    at += strlen(probe);
    const char *end = strchr(at, '"');
    size_t length = end ? (size_t) (end - at) : 0;
    if (length >= room) length = room - 1;
    memcpy(out, at, length);
    out[length] = '\0';
    return out;
}
