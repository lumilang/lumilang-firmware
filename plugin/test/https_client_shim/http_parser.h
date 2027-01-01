#pragma once
/* ESP-IDF's http_parser, as far as cap_https.c asks it: whether the client could read a link. The test answers. */
#include <stddef.h>

struct http_parser_url { int port; };

int http_parser_parse_url(const char *text, size_t length, int is_connect, struct http_parser_url *parts);
