/* What the capability's two halves (ESP-IDF, and libcurl on a host) share; no plugin includes it. */
#pragma once

#include <string.h>

#include "cap_https.h"

static inline void https_answer_none(const cap_https_request_t *request)
{
    if (request && request->answer_headers) request->answer_headers[0] = '\0';
}

/* One header of the answer into `answer_headers`: for the capability's two halves. @req PLG-187 */
static inline void https_answer_line(const cap_https_request_t *request, const char *name, size_t name_length,
                                     const char *value, size_t value_length)
{
    if (!request || !request->answer_headers) return;
    size_t used = strlen(request->answer_headers);
    if (used + name_length + value_length + 4 > request->answer_room) return;
    char *at = request->answer_headers + used;
    memcpy(at, name, name_length);
    memcpy(at + name_length, ": ", 2);
    memcpy(at + name_length + 2, value, value_length);
    memcpy(at + name_length + 2 + value_length, "\n", 2);
}
