/* What the capability's two halves (ESP-IDF, and libcurl on a host) share; no plugin includes it. */
#pragma once

#include <stdio.h>
#include <string.h>

#include "cap_https.h"

/* No answer yet: no header lines, no status, no Content-Type. */
static inline void https_answer_none(const cap_https_request_t *request, cap_https_reply_t *reply)
{
    if (reply) *reply = (cap_https_reply_t) { .status = 0, .length = -1 };
    if (request && request->answer_headers) request->answer_headers[0] = '\0';
}

/* One header of the answer into `answer_headers`: for the capability's two halves. @req PLG-187 */
static inline void https_answer_line(const cap_https_request_t *request, const char *name, size_t name_length,
                                     const char *value, size_t value_length)
{
    if (!request || !request->answer_headers) return;
    size_t used = strlen(request->answer_headers);
    if (used + name_length + value_length + 4 > request->answer_room) return;   /* before a byte is written: a script may be reading */
    snprintf(request->answer_headers + used, request->answer_room - used, "%.*s: %.*s\n", (int) name_length, name, (int) value_length, value);
}
