/* @req PLG-58
 * @req SEC-23
 * real_cap_https.c (libcurl) against a loopback responder this file forks: 65536 bytes reach the sink in several calls,
 * byte-exact; a sink that stops early gets ESP_OK; cap_https_get() refuses that body, writing nothing; a conditional GET
 * reports 200, 304 and 404; a pinned address gets the link's name as Host; cap_https_get() of a body with no length,
 * chunked, cut short or too large is whole or refused, never cut (#3327). ESP-IDF's cap_https.c is not compiled here. */
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

/* A response strictly larger than UPNP_AV_DESC_CAP (14336) - see this
 * file's header. */
#define LARGE_LEN 65536
#define RESPONDER_PORT 41904
/* STR() turns RESPONDER_PORT into "41904" so the URL and the port the
 * responder actually binds can never drift apart into two hand-typed
 * numbers. */
#define STR2(x) #x
#define STR(x) STR2(x)
#define RESPONDER_URL "http://127.0.0.1:" STR(RESPONDER_PORT) "/"

/* A byte-for-byte reproducible, checksummable pattern - not all zero, not a
 * short repeating string, so a bug that dropped, reordered or corrupted
 * bytes anywhere in either curl's chunking or this file's reassembly shows
 * up as a mismatch at a specific offset rather than a coincidentally
 * matching length. */
static void make_pattern(unsigned char *buf, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        buf[i] = (unsigned char) (i & 0xFF);
    }
}

/* Every byte is derivable from its own index, so checking what arrived
 * needs no second LARGE_LEN buffer built and filled just to memcmp() against
 * - this compares directly against the formula make_pattern() uses. */
static bool pattern_matches(const unsigned char *got, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (got[i] != (unsigned char) (i & 0xFF)) {
            return false;
        }
    }
    return true;
}

/* -------------------------------------------------------- the responder */

static int listen_socket(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons((uint16_t) port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    if (fd < 0
        || setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) < 0
        || bind(fd, (struct sockaddr *) &addr, sizeof(addr)) < 0
        || listen(fd, 1) < 0) {
        fprintf(stderr,
                "test_cap_https_stream_wire: listen on 127.0.0.1:%d failed: %s\n",
                port, strerror(errno));
        exit(1);
    }
    return fd;
}

/* send() may write fewer bytes than asked; a caller that ignored that could
 * ship a truncated response and have the size checks below pass for the
 * wrong reason. Gives up hard on a real error (including EPIPE from
 * case_stream_sink_stops_early(), where the client stops reading on
 * purpose) - this is test plumbing, not the thing under test. */
static void send_all(int fd, const char *buf, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n <= 0) {
            _exit(0);   /* the client closing early is expected in one case */
        }
        sent += (size_t) n;
    }
}

/* Drains the request up to the blank line and discards it - every case here
 * is a GET with no body, so nothing past the headers is needed. */
static void drain_request(int fd)
{
    char buf[4096];
    size_t total = 0;
    while (total < sizeof(buf) - 1) {
        ssize_t n = recv(fd, buf + total, sizeof(buf) - 1 - total, 0);
        if (n <= 0) {
            return;
        }
        total += (size_t) n;
        buf[total] = '\0';
        if (strstr(buf, "\r\n\r\n")) {
            return;
        }
    }
}

/* Accepts one connection and serves LARGE_LEN pattern bytes. Runs in a
 * forked child. */
static void serve_large(int listen_fd)
{
    int c = accept(listen_fd, NULL, NULL);
    if (c < 0) {
        _exit(1);
    }
    drain_request(c);

    unsigned char *body = malloc(LARGE_LEN);
    if (!body) {
        _exit(1);
    }
    make_pattern(body, LARGE_LEN);

    char head[160];
    int head_len = snprintf(head, sizeof(head),
                            "HTTP/1.1 200 OK\r\n"
                            "Content-Type: application/octet-stream\r\n"
                            "Content-Length: %d\r\n"
                            "Connection: close\r\n\r\n",
                            LARGE_LEN);
    send_all(c, head, (size_t) head_len);
    send_all(c, (const char *) body, LARGE_LEN);

    free(body);
    close(c);
    _exit(0);
}

/* PLG-58's conditional GET: "hello" under ETag "\"v1\"", a 304 to a
 * request naming it, or a 404 with a body when `s_missing` or when the
 * request lacks the `s_host` line. */
static bool s_conditional, s_missing;
static const char *s_host;

static void serve_conditional(int listen_fd)
{
    int c = accept(listen_fd, NULL, NULL);
    if (c < 0) {
        _exit(1);
    }
    char req[4096];
    ssize_t n = recv(c, req, sizeof(req) - 1, 0);
    req[n > 0 ? n : 0] = '\0';
    const char *reply =
        s_missing || (s_host && !strstr(req, s_host)) ? "HTTP/1.1 404 Not Found\r\nContent-Length: 4\r\nConnection: close\r\n\r\nnope"
        : strstr(req, "If-None-Match: \"v1\"")
            ? "HTTP/1.1 304 Not Modified\r\nETag: \"v1\"\r\nRetry-After: 3\r\nConnection: close\r\n\r\n"
            : "HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: 5\r\nConnection: close\r\n\r\nhello";
    send_all(c, reply, strlen(reply));
    close(c);
    _exit(0);
}

/* #3327: a body framed every way a peer frames one, and cut short. */
typedef enum { SHAPE_NONE, SHAPE_CHUNKED, SHAPE_CLOSE, SHAPE_DECLARED_CUT, SHAPE_CHUNKED_CUT } shape_t;
static shape_t s_shape;
static size_t s_shape_length;

static void serve_shape(int listen_fd)
{
    int connection = accept(listen_fd, NULL, NULL);
    if (connection < 0) {
        _exit(1);
    }
    drain_request(connection);
    unsigned char *body = malloc(s_shape_length);
    make_pattern(body, s_shape_length);
    char head[160];
    if (s_shape == SHAPE_CHUNKED || s_shape == SHAPE_CHUNKED_CUT) {
        static const char CHUNKED[] = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
        send_all(connection, CHUNKED, sizeof(CHUNKED) - 1);
        for (size_t at = 0; at < s_shape_length; at += 256) {
            size_t piece = s_shape_length - at < 256 ? s_shape_length - at : 256;
            int size_line = snprintf(head, sizeof(head), "%zx\r\n", piece);
            send_all(connection, head, (size_t) size_line);
            send_all(connection, (const char *) body + at, piece);
            send_all(connection, "\r\n", 2);
        }
        if (s_shape == SHAPE_CHUNKED) {
            send_all(connection, "0\r\n\r\n", 5);
        }
    } else {
        int head_length = s_shape == SHAPE_CLOSE
            ? snprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n")
            : snprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                       s_shape_length * 2);
        send_all(connection, head, (size_t) head_length);
        send_all(connection, (const char *) body, s_shape_length);
    }
    free(body);
    close(connection);
    _exit(0);
}

static pid_t spawn_responder(int port)
{
    int fd = listen_socket(port);   /* bound and listening before fork() */
    pid_t pid = fork();
    if (pid == 0) {
        if (s_conditional) serve_conditional(fd);
        if (s_shape) serve_shape(fd);
        serve_large(fd);
    }
    close(fd);
    return pid;
}

static bool spawned(pid_t pid)
{
    ok(pid > 0, "the loopback responder forked");
    return pid > 0;
}

static void reap(pid_t pid)
{
    if (pid <= 0) {
        return;
    }
    kill(pid, SIGTERM);
    int status;
    waitpid(pid, &status, 0);
}

/* ------------------------------------------------------------- the cases */

typedef struct {
    unsigned char *buf;   /* LARGE_LEN bytes, test-side accumulation only -
                           * cap_https_get_stream() itself takes no buffer or
                           * cap argument at all (cap_https.h); this exists so
                           * the test can compare what arrived against the
                           * known pattern afterward. Always LARGE_LEN bytes,
                           * so there is no separate `cap` field to keep in
                           * sync with it. */
    size_t          len;
    int             calls;
    bool            stop_early;
    size_t          stop_at;
} stream_ctx_t;

static bool sink_collect(const void *data, size_t len, void *user)
{
    stream_ctx_t *c = user;
    c->calls++;
    size_t room = LARGE_LEN - c->len;
    size_t take = len < room ? len : room;
    if (take) {
        memcpy(c->buf + c->len, data, take);
    }
    c->len += take;
    if (c->stop_early && c->len >= c->stop_at) {
        return false;
    }
    return true;
}

/* Spawns the loopback responder, drives a real streamed GET against it with
 * `ctx` as the sink's context, and reaps the responder - the three steps
 * both streaming cases below need, differing only in what `ctx` asks
 * sink_collect() to do. False means the responder itself never came up -
 * spawned() already recorded that failure, nothing else to check; true
 * means it did, with `*rc` set to what cap_https_get_stream() answered. */
static bool run_stream(stream_ctx_t *ctx, esp_err_t *rc)
{
    pid_t pid = spawn_responder(RESPONDER_PORT);
    if (!spawned(pid)) {
        return false;
    }
    *rc = cap_https_get_stream(RESPONDER_URL, sink_collect, ctx);
    reap(pid);
    return true;
}

static void case_stream_delivers_large_response(void)
{
    unsigned char *got = malloc(LARGE_LEN);
    stream_ctx_t ctx = { .buf = got };
    esp_err_t rc;
    if (!run_stream(&ctx, &rc)) {
        free(got);
        return;
    }

    ok(rc == ESP_OK, "a real streamed GET of an oversized body succeeds");
    printf("  info  sink called %d times for a %d-byte response\n",
           ctx.calls, LARGE_LEN);
    ok(ctx.calls > 1,
       "the sink is called more than once - it genuinely streamed, no "
       "internal buffer secretly sized to the whole response");
    ok(ctx.len == LARGE_LEN,
       "every byte of the response is accounted for across all calls");
    ok(pattern_matches(got, LARGE_LEN),
       "the reassembled bytes match the known pattern exactly");
    free(got);
}

static void case_stream_sink_stops_early(void)
{
    unsigned char *got = malloc(LARGE_LEN);
    /* Stop well before the end (LARGE_LEN/4) but past libcurl's default
     * 16384-byte internal buffer, so the stop lands after at least one full
     * chunk has already been delivered and accepted. */
    stream_ctx_t ctx = {
        .buf = got, .stop_early = true, .stop_at = LARGE_LEN / 4,
    };
    esp_err_t rc;
    if (!run_stream(&ctx, &rc)) {
        free(got);
        return;
    }

    ok(rc == ESP_OK,
       "a sink that stops partway is not a transport failure - ESP_OK, per "
       "cap_https.h's contract for a sink-initiated stop");
    ok(ctx.len < LARGE_LEN,
       "...and the transfer genuinely stopped - less than the full body "
       "arrived, not the whole response delivered anyway");
    ok(ctx.len >= ctx.stop_at,
       "...having delivered at least what the sink asked to see before "
       "stopping");
    ok(pattern_matches(got, ctx.len),
       "the partial bytes received are still correct, not garbage from a "
       "callback that stopped mid-copy");
    free(got);
}

#define BUFFER_CAP 4096   /* no larger than this project's other fixed
                           * buffers - matches sonos_remote.c's ART_CAP. */

static void case_whole_buffer_refuses_same_oversized_response(void)
{
    pid_t pid = spawn_responder(RESPONDER_PORT);
    if (!spawned(pid)) {
        return;
    }

    char buf[BUFFER_CAP];
    memset(buf, 0xAA, sizeof(buf));   /* poisoned - any write shows up */
    size_t out_len = 0xdeadbeef;
    esp_err_t rc = cap_https_get(RESPONDER_URL, buf, sizeof(buf), &out_len);
    reap(pid);

    ok(rc == ESP_ERR_INVALID_SIZE,
       "the old whole-buffer path refuses the identical oversized body - "
       "it cannot take this response at all, where the streaming path just "
       "did, in bounded per-chunk memory");
    bool untouched = true;
    for (size_t i = 0; i < sizeof(buf); i++) {
        if ((unsigned char) buf[i] != 0xAA) {
            untouched = false;
            break;
        }
    }
    ok(untouched, "...and nothing is written to the caller's buffer");
    ok(out_len == 0xdeadbeef, "...and out_len is left untouched too");
}

static esp_err_t get_meta_from(const char *url, cap_https_meta_t *meta, stream_ctx_t *collected)
{
    pid_t pid = spawn_responder(RESPONDER_PORT);
    if (!spawned(pid)) {
        return ESP_FAIL;
    }
    esp_err_t result = cap_https_get_stream_meta(url, meta, sink_collect, collected);
    reap(pid);
    return result;
}

static esp_err_t get_meta(cap_https_meta_t *meta, stream_ctx_t *collected)
{
    return get_meta_from(RESPONDER_URL, meta, collected);
}

/* SEC-23: a caller's checked address replaces DNS; the name stays the Host. */
static void case_pinned_address(void)
{
    unsigned char *got = malloc(LARGE_LEN);
    s_conditional = true;
    s_host = "Host: pinned.invalid:" STR(RESPONDER_PORT) "\r\n";
    stream_ctx_t collected = { .buf = got };
    cap_https_meta_t meta = { .address = "127.0.0.1" };
    ok(get_meta_from("http://pinned.invalid:" STR(RESPONDER_PORT) "/", &meta, &collected) == ESP_OK
       && meta.status == 200 && collected.len == 5,
       "a name that does not resolve is fetched from the pinned address, with its own name as Host");
    s_conditional = false;
    s_host = NULL;
    free(got);
}

static void case_conditional_get(void)
{
    unsigned char *got = malloc(LARGE_LEN);
    s_conditional = true;
    stream_ctx_t ctx = { .buf = got };
    cap_https_meta_t m = { 0 };
    ok(get_meta(&m, &ctx) == ESP_OK && m.status == 200 && m.length == 5
       && !strcmp(m.etag, "\"v1\"") && ctx.len == 5 && !memcmp(got, "hello", 5),
       "a conditional GET reports 200, its ETag and Content-Length, and hands over the body");
    stream_ctx_t again = { .buf = got };
    m = (cap_https_meta_t) { .if_none_match = "\"v1\"" };
    ok(get_meta(&m, &again) == ESP_OK && m.status == 304 && again.calls == 0 && m.retry_after == 3,
       "...the same ETag sent back is a 304 with its Retry-After, and the sink is never called");
    s_missing = true;
    stream_ctx_t missing = { .buf = got };
    m = (cap_https_meta_t) { 0 };
    ok(get_meta(&m, &missing) == ESP_OK && m.status == 404 && missing.calls == 0 && m.retry_after == -1,
       "...a 404's body never reaches the sink, and an answer with no Retry-After reports -1");
    s_conditional = s_missing = false;
    free(got);
}

/* cap_https_get() of `length` bytes framed as `shape` into a 512-byte `body`. */
static esp_err_t get_shape(shape_t shape, size_t length, char *body, size_t *received)
{
    s_shape = shape;
    s_shape_length = length;
    pid_t pid = spawn_responder(RESPONDER_PORT);
    s_shape = SHAPE_NONE;
    if (!spawned(pid)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t result = cap_https_get(RESPONDER_URL, body, 512, received);
    reap(pid);
    return result;
}

/* #3327: no length, chunked, early close and oversize through the whole-buffer call: whole, or refused and said. */
static void case_whole_buffer_shapes(void)
{
    char body[512];
    size_t received = 0;
    ok(get_shape(SHAPE_CHUNKED, 300, body, &received) == ESP_OK && received == 300
       && pattern_matches((unsigned char *) body, 300), "300 bytes chunked fit 512 and arrive whole");
    ok(get_shape(SHAPE_CLOSE, 511, body, &received) == ESP_OK && received == 511,
       "511 bytes ended by a close, no length, fit 512");
    ok(get_shape(SHAPE_CHUNKED, 2048, body, &received) == ESP_ERR_INVALID_SIZE && cap_https_why()[0],
       "2 KB chunked into 512 is refused, why said, never ESP_OK with 511 bytes");
    ok(get_shape(SHAPE_CLOSE, 512, body, &received) == ESP_ERR_INVALID_SIZE,
       "512 bytes ended by a close, no length, into 512 is refused");
    ok(get_shape(SHAPE_DECLARED_CUT, 300, body, &received) == ESP_FAIL && strstr(cap_https_why(), "300 bytes")
       && body[0] == '\0', "a declared 600 bytes closed after 300 is ESP_FAIL, the 300 said, no body left in the buffer");
    ok(get_shape(SHAPE_CHUNKED_CUT, 300, body, &received) == ESP_FAIL && cap_https_why()[0],
       "chunked closed before its last chunk is ESP_FAIL, why said");
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);   /* the sink-stops-early case aborts the
                                 * transfer mid-body; the responder writing
                                 * to a socket the client already closed must
                                 * not kill this process. */

    case_stream_delivers_large_response();
    case_stream_sink_stops_early();
    case_whole_buffer_refuses_same_oversized_response();
    case_conditional_get();
    case_pinned_address();
    case_whole_buffer_shapes();

    printf("cap_https stream wire: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
