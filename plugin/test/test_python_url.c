/* python_url.h beside ESP-IDF's http_parser.c (test_python_url.py): whatever a script writes, the host and port the client
 * will connect to are the ones the secret was asked for. Written forms, then random ones over the bytes that split a URL. @req SEC-67 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "http_parser.h"
#include "python_url.h"

static unsigned s_fails, s_read, s_same;

/* `origin` as the client's parser takes `url` apart; "" when it refuses it, and nothing is sent. */
static void client_reads(const char *url, char *origin, size_t room)
{
    struct http_parser_url parts;
    http_parser_url_init(&parts);
    origin[0] = '\0';
    if (http_parser_parse_url(url, strlen(url), 0, &parts) || !parts.field_data[UF_HOST].len) return;
    const char *host = url + parts.field_data[UF_HOST].off;
    bool six = host[-1] == '[', port = parts.field_set & (1 << UF_PORT);
    snprintf(origin, room, "%.*s://%s%.*s%s%s%.*s", parts.field_data[UF_SCHEMA].len, url, six ? "[" : "", parts.field_data[UF_HOST].len, host, six ? "]" : "",
             port ? ":" : "", port ? parts.field_data[UF_PORT].len : 0, url + parts.field_data[UF_PORT].off);
}

static void hold(const char *url, size_t length)
{
    char out[PYTHON_URL_BYTES], ours[PYTHON_URL_BYTES], theirs[PYTHON_URL_BYTES];
    const char *user;
    if (python_url_read(url, length, out, ours, sizeof ours, &user) < 0) return;
    s_read++;
    client_reads(out, theirs, sizeof theirs);
    if (!theirs[0]) return;
    s_same++;
    if (strcmp(ours, theirs)) {
        s_fails++;
        printf("FAIL %s: asked for %s, the client goes to %s\n", out, ours, theirs);
    }
}

int main(void)
{
    static const struct { const char *url, *origin; } WRITTEN[] = {
        {"https://api.example.com/x?y=@evil.example", "https://api.example.com"}, {"https://api.example.com?@evil.example/", "https://api.example.com"},
        {"https://api.example.com#@evil.example/", "https://api.example.com"}, {"https://api.example.com@evil.example/", "https://evil.example"},
        {"https://api.example.com\\@evil.example/", "https://evil.example"}, {"https://api.example.com%2f@evil.example/", "https://evil.example"},
        {"https://api.example.com:443@evil.example:8/", "https://evil.example:8"}, {"https://a@b@evil.example", "https://evil.example"},
        {"https://api.example.com\\evil.example/", "https://api.example.com\\evil.example"}, {"https://[fe80::1]:81/", "https://[fe80::1]:81"},
    };
    for (size_t at = 0; at < sizeof WRITTEN / sizeof WRITTEN[0]; at++) {
        char out[PYTHON_URL_BYTES], origin[PYTHON_URL_BYTES];
        const char *user;
        if (python_url_read(WRITTEN[at].url, strlen(WRITTEN[at].url), out, origin, sizeof origin, &user) < 0 || strcmp(origin, WRITTEN[at].origin)) {
            s_fails++;
            printf("FAIL %s reads as %s\n", WRITTEN[at].url, origin);
        }
        hold(WRITTEN[at].url, strlen(WRITTEN[at].url));
    }
    static const char CUT[] = "https://a\0@b/";
    char out[PYTHON_URL_BYTES], origin[PYTHON_URL_BYTES];
    const char *user;
    if (python_url_read(CUT, sizeof CUT - 1, out, origin, sizeof origin, &user) >= 0) {
        s_fails++;
        printf("FAIL a NUL inside an address is read past\n");
    }
    static const char *const PIECES[] = {"https://", "http://", "a.b", "evil", "@", ":", "/", "?", "#", "\\", "%2f", "%40", "%", "[", "]", ":80", "::1", "\xc3\xa9", ";", "&", "=", ".", "-", "_", "//", "\t", " "};
    srand(67);
    for (unsigned round = 0; round < 400000; round++) {
        char url[160] = "https://a.b";
        for (int piece = rand() % 8; piece; piece--) strcat(url, PIECES[(size_t) rand() % (sizeof PIECES / sizeof PIECES[0])]);
        hold(url, strlen(url));
    }
    printf("test_python_url: %u addresses read, %u the client's parser takes too, %u of them to another place\n", s_read, s_same, s_fails);
    return s_fails || s_same < 10000;
}
