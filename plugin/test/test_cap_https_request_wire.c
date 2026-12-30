/* @req NET-5: cap_https_request_stream() through libcurl against a forked loopback responder; ESP-IDF's cap_https.c is not compiled here. */
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <unistd.h>

#include "cap_https.h"

static int checks, fails;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

#define PORT 41917
#define BIG_LENGTH 262144
#define URL(path) "http://127.0.0.1:41917" path

static unsigned char pattern_at(size_t index) { return (unsigned char) ((index * 31 + 7) & 0xFF); }

static void send_all(int fd, const void *data, size_t count)
{
    const char *cursor = data;
    while (count) {
        ssize_t written = send(fd, cursor, count, MSG_NOSIGNAL);
        if (written <= 0) return;
        cursor += written;
        count -= (size_t) written;
    }
}

/* One request: read the head, then Content-Length bytes of body, answer by path. */
static void serve_one(int fd)
{
    static char head[8192];
    size_t have = 0;
    char *end = NULL;
    while (!end && have < sizeof(head) - 1) {
        ssize_t received = recv(fd, head + have, sizeof(head) - 1 - have, 0);
        if (received <= 0) return;
        have += (size_t) received;
        head[have] = '\0';
        end = strstr(head, "\r\n\r\n");
    }
    if (!end) return;
    size_t head_length = (size_t) (end + 4 - head);
    const char *length_header = strcasestr(head, "\r\nContent-Length:");
    size_t body_length = length_header ? (size_t) atol(length_header + 17) : 0;
    static unsigned char body[8192];
    size_t got = have - head_length;
    memcpy(body, head + head_length, got < sizeof(body) ? got : sizeof(body));
    while (got < body_length && got < sizeof(body)) {
        ssize_t received = recv(fd, body + got, sizeof(body) - got, 0);
        if (received <= 0) break;
        got += (size_t) received;
    }
    char method[16], path[64];
    sscanf(head, "%15s %63s", method, path);
    char out[8192 + 1024];
    if (!strcmp(path, "/big")) {
        int count = snprintf(out, sizeof(out), "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %d\r\nConnection: close\r\n\r\n", BIG_LENGTH);
        send_all(fd, out, (size_t) count);
        if (strcmp(method, "HEAD")) {
            static unsigned char chunk[4096];
            for (size_t off = 0; off < BIG_LENGTH; off += sizeof(chunk)) {
                for (size_t index = 0; index < sizeof(chunk); index++) chunk[index] = pattern_at(off + index);
                send_all(fd, chunk, sizeof(chunk));
            }
        }
    } else if (!strcmp(path, "/missing")) {
        send_all(fd, "HTTP/1.1 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: 4\r\nConnection: close\r\n\r\nnope", 94);
    } else if (!strcmp(path, "/moved")) {
        const char *received = "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:41917/big\r\nContent-Length: 5\r\nConnection: close\r\n\r\nmoved";
        send_all(fd, received, strlen(received));
    } else {   /* /echo: "<method>\n<x-test header>\n" then the body bytes */
        const char *x = strcasestr(head, "\r\nX-Test:");
        char x_test_value[64] = "";
        if (x) sscanf(x + 9, " %63[^\r]", x_test_value);
        int count = snprintf(out, sizeof(out), "%s\n%s\n", method, x_test_value);
        memcpy(out + count, body, got);
        char response[8192 + 1024];
        int head_bytes = snprintf(response, sizeof(response), "HTTP/1.1 201 Created\r\nContent-Type: application/x-echo\r\nContent-Length: %d\r\nConnection: close\r\n\r\n", count + (int) got);
        memcpy(response + head_bytes, out, (size_t) count + got);
        send_all(fd, response, (size_t) head_bytes + (size_t) count + got);
    }
}

static pid_t start_responder(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in address = { .sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    if (bind(fd, (struct sockaddr *) &address, sizeof(address)) || listen(fd, 8)) {
        printf("test_cap_https_request_wire: cannot listen on %d: %s\n", PORT, strerror(errno));
        exit(1);
    }
    pid_t pid = fork();
    if (pid == 0) {
        for (;;) {
            int client = accept(fd, NULL, NULL);
            if (client < 0) continue;
            serve_one(client);
            close(client);
        }
    }
    close(fd);
    return pid;
}

typedef struct { unsigned char *data; size_t length, cap; int calls; size_t stop_after; } collect_t;

static bool collect(const void *data, size_t count, void *context)
{
    collect_t *client = context;
    client->calls++;
    if (client->length + count <= client->cap) memcpy(client->data + client->length, data, count);
    client->length += count;
    return !client->stop_after || client->length < client->stop_after;
}

/* The answer's headers, whole lines only. @req PLG-187 */
static void answer_headers(cap_https_reply_t *reply, unsigned char *buffer)
{
    collect_t got;
    char headers[256] = "what was there before", small[24] = "before";
    cap_https_request_t request = { "GET", URL("/missing"), NULL, 0, NULL, 0, headers, sizeof(headers) };
    memset(&got, 0, sizeof(got)); got.data = buffer; got.cap = BIG_LENGTH;
    ok(cap_https_request_stream(&request, reply, collect, &got) == ESP_OK && strstr(headers, "Content-Type: text/plain\n") && !strstr(headers, "before"), "a header of the answer comes back as sent");
    request.answer_headers = small; request.answer_room = sizeof(small);
    memset(&got, 0, sizeof(got)); got.data = buffer; got.cap = BIG_LENGTH;
    ok(cap_https_request_stream(&request, reply, collect, &got) == ESP_OK && strlen(small) < sizeof(small) && (!small[0] || small[strlen(small) - 1] == '\n'), "with little room no header is cut");
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    pid_t responder = start_responder();
    static unsigned char buffer[BIG_LENGTH + 64];
    collect_t got = { .data = buffer, .cap = sizeof(buffer) };
    cap_https_reply_t reply;

    /* Every method with a body or none, headers and NULs. */
    static const char *const METHODS[] = { "POST", "PUT", "DELETE" };
    for (size_t method_index = 0; method_index < 3; method_index++) {
        const unsigned char body[] = { 0x00, 'a', 0xFF, 0x00, 'z' };
        cap_https_header_t headers[] = { { "X-Test", "hello world" }, { "Content-Type", "application/octet-stream" } };
        cap_https_request_t request = { METHODS[method_index], URL("/echo"), headers, 2, body, sizeof(body), NULL, 0 };
        memset(&got, 0, sizeof(got)); got.data = buffer; got.cap = sizeof(buffer);
        esp_err_t result = cap_https_request_stream(&request, &reply, collect, &got);
        char want[64];
        int count = snprintf(want, sizeof(want), "%s\nhello world\n", METHODS[method_index]);
        ok(result == ESP_OK, "a request with a body succeeds");
        ok(reply.status == 201 && !strcmp(reply.content_type, "application/x-echo"), "status and content type come back");
        ok(got.length == (size_t) count + sizeof(body) && !memcmp(buffer, want, (size_t) count) && !memcmp(buffer + count, body, sizeof(body)), "method, header and binary body reach the server as sent");
    }
    {
        cap_https_request_t request = { "GET", URL("/echo"), NULL, 0, NULL, 0, NULL, 0 };
        memset(&got, 0, sizeof(got)); got.data = buffer; got.cap = sizeof(buffer);
        ok(cap_https_request_stream(&request, &reply, collect, &got) == ESP_OK && !strncmp((char *) buffer, "GET\n", 4), "a GET with no headers");
    }
    {   /* any status streams its body */
        cap_https_request_t request = { "GET", URL("/missing"), NULL, 0, NULL, 0, NULL, 0 };
        memset(&got, 0, sizeof(got)); got.data = buffer; got.cap = sizeof(buffer);
        ok(cap_https_request_stream(&request, &reply, collect, &got) == ESP_OK && reply.status == 404 && got.length == 4 && !memcmp(buffer, "nope", 4) && !strcmp(reply.content_type, "text/plain"), "a 404 is ESP_OK with its body streamed");
    }
    answer_headers(&reply, buffer);
    {   /* a redirect is returned */
        cap_https_request_t request = { "GET", URL("/moved"), NULL, 0, NULL, 0, NULL, 0 };
        memset(&got, 0, sizeof(got)); got.data = buffer; got.cap = sizeof(buffer);
        esp_err_t result = cap_https_request_stream(&request, &reply, collect, &got);
        ok(result == ESP_OK && reply.status == 302 && got.length == 5, "a 302 is returned, not followed");
    }
    {   /* a body larger than any buffer, in pieces, byte-exact */
        cap_https_request_t request = { "GET", URL("/big"), NULL, 0, NULL, 0, NULL, 0 };
        memset(&got, 0, sizeof(got)); got.data = buffer; got.cap = sizeof(buffer);
        esp_err_t result = cap_https_request_stream(&request, &reply, collect, &got);
        bool same = got.length == BIG_LENGTH;
        for (size_t index = 0; same && index < BIG_LENGTH; index++) same = buffer[index] == pattern_at(index);
        ok(result == ESP_OK && reply.status == 200 && reply.length == BIG_LENGTH, "a 256 KB answer is ESP_OK with its length");
        ok(same && got.calls > 4, "and arrives byte-exact in several pieces");
    }
    {   /* the sink stops it */
        cap_https_request_t request = { "GET", URL("/big"), NULL, 0, NULL, 0, NULL, 0 };
        memset(&got, 0, sizeof(got)); got.data = buffer; got.cap = sizeof(buffer); got.stop_after = 10000;
        esp_err_t result = cap_https_request_stream(&request, &reply, collect, &got);
        ok(result == ESP_OK && got.length >= 10000 && got.length < BIG_LENGTH, "a sink that stops early ends the call with ESP_OK");
    }
    {   /* HEAD streams nothing but reports the headers */
        cap_https_request_t request = { "HEAD", URL("/big"), NULL, 0, NULL, 0, NULL, 0 };
        memset(&got, 0, sizeof(got)); got.data = buffer; got.cap = sizeof(buffer);
        esp_err_t result = cap_https_request_stream(&request, &reply, collect, &got);
        ok(result == ESP_OK && reply.status == 200 && reply.length == BIG_LENGTH && got.calls == 0, "HEAD reports status and length and streams nothing");
    }
    {   /* the next request works after all of that */
        cap_https_request_t request = { "GET", URL("/missing"), NULL, 0, NULL, 0, NULL, 0 };
        memset(&got, 0, sizeof(got)); got.data = buffer; got.cap = sizeof(buffer);
        ok(cap_https_request_stream(&request, &reply, collect, &got) == ESP_OK && got.length == 4, "a request after a stopped one works");
    }
    /* Refusals, before anything is sent. */
    {
        const unsigned char body[] = "x";
        cap_https_header_t nine[9];
        for (int index = 0; index < 9; index++) { nine[index].name = "X-A"; nine[index].value = "v"; }
        cap_https_header_t host[] = { { "host", "evil" } }, line[] = { { "X-A", "a\r\nB: c" } }, bad[] = { { "X A", "v" } }, length[] = { { "Content-Length", "1" } };
        struct { cap_https_request_t received; const char *what; } bad_requests[] = {
            { { "PATCH", URL("/echo"), NULL, 0, NULL, 0, NULL, 0 }, "a method outside the five" },
            { { "get", URL("/echo"), NULL, 0, NULL, 0, NULL, 0 }, "a lower case method" },
            { { "GET", URL("/echo"), NULL, 0, body, 1, NULL, 0 }, "a body on GET" },
            { { "HEAD", URL("/echo"), NULL, 0, body, 1, NULL, 0 }, "a body on HEAD" },
            { { "GET", URL("/echo"), nine, 9, NULL, 0, NULL, 0 }, "nine headers" },
            { { "GET", URL("/echo"), host, 1, NULL, 0, NULL, 0 }, "a Host header" },
            { { "GET", URL("/echo"), length, 1, NULL, 0, NULL, 0 }, "a Content-Length header" },
            { { "GET", URL("/echo"), line, 1, NULL, 0, NULL, 0 }, "a line break in a value" },
            { { "GET", URL("/echo"), bad, 1, NULL, 0, NULL, 0 }, "a name that is not a token" },
            { { NULL, URL("/echo"), NULL, 0, NULL, 0, NULL, 0 }, "no method" },
        };
        for (size_t index = 0; index < sizeof(bad_requests) / sizeof(bad_requests[0]); index++) {
            memset(&got, 0, sizeof(got)); got.data = buffer; got.cap = sizeof(buffer);
            reply.status = 99;
            esp_err_t result = cap_https_request_stream(&bad_requests[index].received, &reply, collect, &got);
            char what[96];
            snprintf(what, sizeof(what), "%s is refused with ESP_ERR_INVALID_ARG and nothing sent", bad_requests[index].what);
            ok(result == ESP_ERR_INVALID_ARG && got.calls == 0 && reply.status == 0 && cap_https_why()[0], what);
        }
    }
    kill(responder, SIGKILL);
    waitpid(responder, NULL, 0);
    printf("test_cap_https_request_wire: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
