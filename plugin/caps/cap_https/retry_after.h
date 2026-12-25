/* @req PLG-95
 * A Retry-After value as cap_https_meta_t.retry_after holds it, parsed alike by both backends (cap_https.c and the
 * host's libcurl one). Not part of the capability: plugins read the field. */
#pragma once

#include <stdint.h>

#define CAP_HTTPS_RETRY_AFTER_MAX 3600

/* Its seconds, at most CAP_HTTPS_RETRY_AFTER_MAX; -1 for an HTTP date or anything else. */
static inline int32_t cap_https_retry_after(const char *value)
{
    int32_t seconds = 0;
    if (*value < '0' || *value > '9') return -1;
    for (; *value >= '0' && *value <= '9'; value++)
        if ((seconds = seconds * 10 + (*value - '0')) > CAP_HTTPS_RETRY_AFTER_MAX) return CAP_HTTPS_RETRY_AFTER_MAX;
    return seconds;
}
