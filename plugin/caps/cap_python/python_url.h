#pragma once
/* The one reading of an address a script gives (python_dev_http.c), alone so test_python_url.py can hold it against
 * ESP-IDF's http_parser, which reads the same text again when the client connects. @req SEC-67 */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define PYTHON_URL_BYTES 1024u

/* `out` is the address without its userinfo, what the client is given, and `origin` that text's own `scheme://host[:port]`
 * ("" when longer than any secret's): where a request goes and whether a secret may go along are one answer. A control
 * byte, at which another reader stops, is refused. The userinfo's length, 0 for none, at `*user`; -1: not an address. */
static inline int python_url_read(const char *url, size_t length, char out[PYTHON_URL_BYTES], char *origin, size_t origin_room,
                                  const char **user)
{
    const char *scheme = strstr(url, "://"), *end = url + length;
    if (!scheme || length >= PYTHON_URL_BYTES) return -1;
    for (const char *at = url; at < end; at++)
        if ((unsigned char) *at <= ' ' || *at == 0x7f) return -1;
    const char *host = scheme + 3, *after = host + strcspn(host, "/?#"), *rest = host;
    for (const char *at = host; at < after; at++)
        if (*at == '@') rest = at + 1;
    *user = host;
    int head = snprintf(out, PYTHON_URL_BYTES, "%.*s%.*s", (int) (host - url), url, (int) (after - rest), rest);
    origin[0] = '\0';
    if ((size_t) head < origin_room) memcpy(origin, out, (size_t) head + 1);
    memcpy(out + head, after, (size_t) (end - after) + 1);
    return rest == host ? 0 : (int) (rest - host) - 1;
}
