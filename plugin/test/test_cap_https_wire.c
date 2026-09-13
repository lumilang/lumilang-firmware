/* @req PLG-54
 *
 * cap_https_get()/cap_https_post() against a real HTTP/1.1 responder on
 * loopback - the same shape test_ssdp_wire.c uses for cap_ssdp_search(),
 * adapted from a UDP responder to a minimal TCP/HTTP one. Compiles
 * plugin/host/real/real_cap_https.c unchanged - the same libcurl-backed file
 * a `--https=real` host build links in place of the fake - against a
 * responder this file forks on the far end of 127.0.0.1, plus
 * fake_cap_tcp.c for the cap_tcp_up() gate real_cap_https.c checks first.
 * No board, no QEMU, no external network:
 *
 *     cd plugin/test
 *     cc -std=gnu17 -Wall -Wextra -Werror -g \
 *        -o test_cap_https_wire test_cap_https_wire.c \
 *        ../host/real/real_cap_https.c ../host/fakes/fake_cap_tcp.c \
 *        -I../caps/cap_https/include -I../caps/cap_tcp/include \
 *        -I../host/shim -I../host/fakes \
 *        -lcurl
 *     ./test_cap_https_wire
 *
 * Plain HTTP, not HTTPS, and deliberately so: standing up a locally-trusted
 * TLS server is a separate, heavier problem than this test needs to solve,
 * and the certificate-validation half of PLG-54's accepts already has real,
 * separate evidence - research/cap-https-verification.md's badssl.com
 * self-signed/expired cases, both refused by this same real_cap_https.c
 * against a real (if not local) TLS peer. What was missing, and what this
 * file adds, is what that report says outright: no automated, repeatable,
 * no-external-network round trip existed - only a hand-run, uncommitted
 * smoke test against live internet endpoints. build_easy()/on_write()/
 * classify()/run() do not branch on the URL's scheme at all; the TLS layer
 * curl negotiates underneath is the only part http vs https differs by,
 * and this test never reaches into that layer either way.
 *
 * What this proves: a real GET's real body comes back byte for byte; a real
 * POST's body is what the responder actually received, not merely what
 * cap_https_post() was asked to send - the responder echoes the exact bytes
 * it read off the socket back in its response, so a bug that mangled the
 * request on its way out would show up as a mismatched echo, not just a
 * happy ESP_OK; and an undersized caller buffer against a real response
 * larger than it is refused with ESP_ERR_INVALID_SIZE and writes nothing -
 * the same boundary on_write() already enforces, now proven against a real
 * socket instead of a link check.
 */
#define _GNU_SOURCE   /* strcasestr() */
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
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

/* A test case's own setup failing (the responder never forked) is not the
 * same thing as the capability under test failing, and reporting it as a
 * plain `ok()` would let a broken fork() read as "cap_https_get() answered
 * wrong" instead of "this test's own scaffolding didn't start" - and, worse,
 * a case that pressed on regardless would hand a negative pid to reap()
 * below, which would call kill(-1, SIGTERM): a broadcast to every process
 * this binary's user can signal, not a no-op. */
static bool spawned(pid_t pid)
{
    ok(pid > 0, "the loopback responder forked");
    return pid > 0;
}

/* -------------------------------------------------------- the responder */

typedef enum { MODE_GET_SMALL, MODE_GET_LARGE, MODE_POST_ECHO } resp_mode_t;

#define SMALL_BODY "cap_https_get() sees this over a real loopback socket.\n"
#define LARGE_BODY_LEN 4096   /* well past any cap this file tests against */

/* One port, reused by every case: each spawns its responder, makes its one
 * request, and reaps the responder before the next case spawns its own -
 * never two live at once, so there is nothing for a second port to avoid
 * colliding with. */
#define RESPONDER_PORT 41902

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
        /* This runs in the test binary's own process, before fork() - not
         * in a forked child, unlike every other failure exit in this file.
         * A silent _exit() here would make a stale port (a prior run's
         * responder, this test's one port still in TIME_WAIT) look
         * like the whole test binary vanished rather than say why. */
        fprintf(stderr,
                "test_cap_https_wire: listen on 127.0.0.1:%d failed: %s\n",
                port, strerror(errno));
        exit(1);
    }
    return fd;
}

/* Reads until the header terminator is in `buf`, NUL-terminated throughout.
 * `*header_len` is the header block's length including the blank line;
 * whatever arrived past it (a POST's body, if it fit in one read) stays in
 * `buf` too, and the caller reads its length as `return value - *header_len`. */
static size_t read_until_headers(int fd, char *buf, size_t cap, size_t *header_len)
{
    size_t total = 0;
    while (total < cap - 1) {
        ssize_t n = recv(fd, buf + total, cap - 1 - total, 0);
        if (n <= 0) {
            break;
        }
        total += (size_t) n;
        buf[total] = '\0';
        char *end = strstr(buf, "\r\n\r\n");
        if (end) {
            *header_len = (size_t) (end - buf) + 4;
            return total;
        }
    }
    *header_len = total;
    return total;
}

/* Content-Length, case-insensitively (a real client can spell it either
 * way), out of `req` - already NUL-terminated by read_until_headers(), so
 * strcasestr() can search it directly rather than this file hand-rolling a
 * line-by-line scan. -1 if absent. Safe to search past the header block
 * into whatever body bytes happened to arrive in the same read: none of
 * this test's own request bodies contain the string "Content-Length:". */
static long content_length_of(const char *req)
{
    const char *p = strcasestr(req, "Content-Length:");
    return p ? strtol(p + strlen("Content-Length:"), NULL, 10) : -1;
}

static void make_large_body(char *buf, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        buf[i] = (char) ('0' + (i % 10));
    }
}

/* send() may write fewer bytes than asked, same as any stream socket; a
 * caller that ignored that could silently ship a truncated response and
 * have the oversized-body case pass for the wrong reason - a short response
 * refused because it really was short, not because it was large. Loops
 * until every byte is placed, and gives up hard on a real error - this is
 * the test's own plumbing, not the thing under test, so there is nothing
 * useful to report except that it broke. */
static void send_all(int fd, const char *buf, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n <= 0) {
            _exit(1);
        }
        sent += (size_t) n;
    }
}

/* Accepts exactly one connection, answers it per `mode`, and exits. Runs in
 * a forked child; the parent only ever calls cap_https_get()/post() against
 * it. */
static void serve_one(int listen_fd, resp_mode_t mode)
{
    int c = accept(listen_fd, NULL, NULL);
    if (c < 0) {
        _exit(1);
    }

    char req[8192];
    size_t header_len = 0;
    size_t total = read_until_headers(c, req, sizeof(req), &header_len);

    /* MODE_GET_LARGE's body and MODE_POST_ECHO's echoed-back body are never
     * both needed in the same responder - a union holds whichever this
     * `mode` wants instead of two full-size arrays sitting on the stack
     * unused every time. */
    union {
        char large[LARGE_BODY_LEN];
        char post_body[8192];
    } scratch;
    const char *body = SMALL_BODY;
    size_t body_len = strlen(SMALL_BODY);

    if (mode == MODE_GET_LARGE) {
        make_large_body(scratch.large, sizeof(scratch.large));
        body = scratch.large;
        body_len = sizeof(scratch.large);
    } else if (mode == MODE_POST_ECHO) {
        long want = content_length_of(req);
        size_t have = total > header_len ? total - header_len : 0;
        size_t need = want > 0 ? (size_t) want : 0;
        if (need > sizeof(scratch.post_body)) {
            need = sizeof(scratch.post_body);
        }
        if (have > need) {
            have = need;
        }
        memcpy(scratch.post_body, req + header_len, have);
        while (have < need) {
            ssize_t n = recv(c, scratch.post_body + have, need - have, 0);
            if (n <= 0) {
                break;
            }
            have += (size_t) n;
        }
        body = scratch.post_body;
        body_len = have;
    }

    char head[256];
    int head_len = snprintf(head, sizeof(head),
                            "HTTP/1.1 200 OK\r\n"
                            "Content-Type: text/plain\r\n"
                            "Content-Length: %zu\r\n"
                            "Connection: close\r\n\r\n",
                            body_len);
    send_all(c, head, (size_t) head_len);
    if (body_len) {
        send_all(c, body, body_len);
    }
    close(c);
    _exit(0);
}

static pid_t spawn_responder(int port, resp_mode_t mode)
{
    int fd = listen_socket(port);   /* bound and listening before fork():
                                      * no accept-before-listen race to hide
                                      * behind a sleep. */
    pid_t pid = fork();
    if (pid == 0) {
        serve_one(fd, mode);
    }
    close(fd);
    return pid;   /* -1 on a failed fork() - spawned() below is what turns
                   * that into a reported failure instead of a case that
                   * presses on against a port nothing is listening on. */
}

static void reap(pid_t pid)
{
    if (pid <= 0) {
        return;   /* nothing forked (spawned() already reported it) - not
                   * kill(-1, SIGTERM), which would signal far more than
                   * this test's own child. */
    }
    kill(pid, SIGTERM);
    int status;
    waitpid(pid, &status, 0);
}

/* ------------------------------------------------------------- the cases */

static void case_get_real_body(void)
{
    pid_t pid = spawn_responder(RESPONDER_PORT, MODE_GET_SMALL);
    if (!spawned(pid)) {
        return;
    }
    char buf[512];
    size_t out_len = 0;
    esp_err_t rc = cap_https_get("http://127.0.0.1:41902/", buf, sizeof(buf),
                                 &out_len);
    reap(pid);

    ok(rc == ESP_OK, "a real GET against a real loopback server succeeds");
    ok(out_len == strlen(SMALL_BODY), "the real body's length is reported");
    ok(memcmp(buf, SMALL_BODY, strlen(SMALL_BODY)) == 0,
       "the real body arrives byte for byte");
}

static void case_post_body_round_trips(void)
{
    static const char post_body[] = "{\"question\":\"does this round-trip?\"}";
    pid_t pid = spawn_responder(RESPONDER_PORT, MODE_POST_ECHO);
    if (!spawned(pid)) {
        return;
    }
    char buf[512];
    size_t out_len = 0;
    esp_err_t rc = cap_https_post("http://127.0.0.1:41902/", "application/json",
                                  NULL, post_body, buf, sizeof(buf), &out_len);
    reap(pid);

    ok(rc == ESP_OK, "a real POST against a real loopback server succeeds");
    ok(out_len == strlen(post_body),
       "the server received exactly as many bytes as were posted");
    ok(memcmp(buf, post_body, strlen(post_body)) == 0,
       "the server's echo proves the posted body left the process intact");
}

static void case_oversized_body_refused(void)
{
    pid_t pid = spawn_responder(RESPONDER_PORT, MODE_GET_LARGE);
    if (!spawned(pid)) {
        return;
    }
    char buf[32];
    memset(buf, 0xAA, sizeof(buf));   /* poisoned - a write anywhere in here
                                       * shows up against this pattern. */
    size_t out_len = 0xdeadbeef;
    esp_err_t rc = cap_https_get("http://127.0.0.1:41902/", buf, sizeof(buf),
                                 &out_len);
    reap(pid);

    ok(rc == ESP_ERR_INVALID_SIZE,
       "a real body larger than the caller's buffer is refused");
    bool untouched = true;
    for (size_t i = 0; i < sizeof(buf); i++) {
        if ((unsigned char) buf[i] != 0xAA) {
            untouched = false;
            break;
        }
    }
    ok(untouched, "...and nothing is written to the caller's buffer");
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);   /* a client that aborts mid-transfer (the
                                 * oversized case) must not kill the
                                 * responder for writing to a closed
                                 * socket. */

    case_get_real_body();
    case_post_body_round_trips();
    case_oversized_body_refused();

    printf("cap_https wire: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
