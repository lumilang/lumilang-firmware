/* @req DEV-49 @req PLG-136
 *
 * The dev Python session, real interpreter and all, driven the way the MCP drives it: PY* lines in, `up/py` events
 * out through a fake transport, a consumer that acks (or does not), a mock I2C bus, a fake link, a fake renderer, and
 * real HTTP through real_cap_https.c (libcurl) against test_cap_python_dev.py's loopback server. Built with the bounds
 * scaled down (PYTHON_DEV_TEST_BOUNDS): a stall, a budget and a blocking call end in a second, not a minute.
 *
 *     test_cap_python_dev <port> [case ...]
 */
#include <netdb.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cap_ble.h"
#include "cap_i2c.h"
#include "cap_python.h"
#include "cap_python_dev.h"
#include "cap_secret.h"
#include "cap_ssdp.h"
#include "esp_log.h"
#include "fakes.h"
#include "py/gc.h"
#include "py/runtime.h"
#include "python_dev.h"
#include "python_dev_event.h"

static int fails, checks;
static const char *s_case = "";

static void ok(int condition, const char *format, ...)
{
    checks++;
    if (condition) return;
    fails++;
    va_list arguments;
    va_start(arguments, format);
    printf("  FAIL  [%s] ", s_case);
    vprintf(format, arguments);
    printf("\n");
    va_end(arguments);
    if (!getenv("FIRST_FAILURE_ENDS")) return;   /* a mutant is caught: the rest of a long case says no more */
    fflush(NULL);
    _exit(1);
}

/* ------------------------------------------------------------------------------- the renderer, faked -- */

#include "python_fake_state.h"
static int s_redraws, s_emits;
static char s_last_emit[64];
static bool s_watch_calls;   /* #55: a redraw that finds one set() call's keys apart counts as torn */
static int s_torn;
static void fake_redraw(void)
{
    s_redraws++;
    if (s_watch_calls && strcmp(literal_of("a"), literal_of("d"))) s_torn++;
}
static void fake_emit(const char *verb, const double *value)
{
    s_emits++;
    snprintf(s_last_emit, sizeof s_last_emit, value ? "%s=%g" : "%s", verb, value ? *value : 0.0);
}
static uint32_t host_now(void) { (void) fake_now; return python_dev_now_ms(); }
static const cap_python_host_t HOST = { fake_get, fake_set, fake_redraw, fake_emit, host_now, fake_get_text };

/* A screen: the last document that "passed", as text. A document with no "type" is refused like lumilang_load would. */
static char s_screen[8192];
static int s_loads;
static bool fake_load(const char *document, const char *state, char *why, size_t room)
{
    (void) state;
    if (!strstr(document, "\"type\"")) {
        snprintf(why, room, "lumilang_load refused it (LUMILANG_ERR_INVALID_ARG): a node has no type");
        return false;
    }
    snprintf(s_screen, sizeof s_screen, "%s", document);
    s_loads++;
    return true;
}
static long fake_document(char *out, size_t room)
{
    size_t length = strlen(s_screen);
    if (!length) return 0;
    if (length + 1 > room) return -1;
    memcpy(out, s_screen, length + 1);
    return (long) length;
}
static const cap_python_dev_renderer_t RENDERER = { fake_load, fake_document };

/* ------------------------------------------------------------------------------- the transport -- */

#define EVENTS_MAX 200000
static char **s_events;
static size_t s_event_count, s_seen;
static bool s_offline;

static pthread_mutex_t s_events_lock = PTHREAD_MUTEX_INITIALIZER;

/* The interpreter thread publishes too: the slot is written before the count that shows it (seen NULL under load). */
static bool publish(const char *json, size_t length)
{
    pthread_mutex_lock(&s_events_lock);
    bool room = !s_offline && s_event_count < EVENTS_MAX;
    char *copy = room ? malloc(length + 1) : NULL;
    if (copy) {
        memcpy(copy, json, length);
        copy[length] = '\0';
        s_events[s_event_count] = copy;
        __atomic_store_n(&s_event_count, s_event_count + 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&s_events_lock);
    return copy != NULL;
}

static size_t published(void) { return __atomic_load_n(&s_event_count, __ATOMIC_ACQUIRE); }

static const cap_python_dev_host_t TRANSPORT = { .publish = publish };

static void line(const char *format, ...)
{
    char text[CAP_PYTHON_DEV_LINE_MAX];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(text, sizeof text, format, arguments);
    va_end(arguments);
    ok(cap_python_dev_line(text), "a PY line is the session's: %.20s", text);
}

/* A field of an event: a number, or a string copied into `out`. */
static bool is(const char *event, const char *ev)
{
    char buffer[16];
    return !strcmp(event_text(event, "ev", buffer, sizeof buffer), ev);
}

/* The consumer: what it read, and how it acks. */
static struct {
    char sid[9];
    uint8_t *out;
    size_t out_length, out_room;
    long last_seq;
    bool seq_broken;
    int ack_mode;   /* 0 never, 1 every event, 2 one every 400 ms */
    uint32_t last_ack_ms;
    long src_next, in_next;
    char done[16], done_detail[200];
    int started, errors, stalled, refused, gaps, upload_errors;
    char error_detail[200];
    /* stdin feeding */
    const uint8_t *in;
    size_t in_length, in_sent;
    bool in_eof_sent, feeding;
} c;

static void consumer_reset(const char *sid, int ack_mode)
{
    free(c.out);
    memset(&c, 0, sizeof c);
    snprintf(c.sid, sizeof c.sid, "%s", sid);
    c.out_room = 1 << 16;
    c.out = malloc(c.out_room);
    c.ack_mode = ack_mode;
    c.src_next = c.in_next = 0;
}

static void take_out(const char *event)
{
    static char b64[CAP_PYTHON_DEV_CHUNK_B64 + 8];
    uint8_t bytes[CAP_PYTHON_DEV_CHUNK_BYTES];
    long length = python_dev_base64_decode(event_text(event, "b64", b64, sizeof b64), bytes, sizeof bytes);
    if (length < 0) {
        c.seq_broken = true;
        return;
    }
    while (c.out_length + (size_t) length > c.out_room) c.out = realloc(c.out, c.out_room *= 2);
    memcpy(c.out + c.out_length, bytes, (size_t) length);
    c.out_length += (size_t) length;
}

static void take_ack(const char *event)
{
    char what[8];
    event_text(event, "what", what, sizeof what);
    if (!strcmp(what, "src")) c.src_next = event_number(event, "next");
    else c.in_next = event_number(event, "next");
}

static void take_done(const char *event)
{
    event_text(event, "result", c.done, sizeof c.done);
    event_text(event, "detail", c.done_detail, sizeof c.done_detail);
}

static void take_error(const char *event)
{
    c.errors++;
    char phase[16];
    if (!strcmp(event_text(event, "phase", phase, sizeof phase), "upload")) c.upload_errors++;
    event_text(event, "detail", c.error_detail, sizeof c.error_detail);
}

static void take(const char *event)
{
    char sid[16];
    event_text(event, "sid", sid, sizeof sid);
    long seq = event_number(event, "seq");
    if (seq > 0 && !strcmp(sid, c.sid)) {
        if (seq != c.last_seq + 1) c.seq_broken = true;
        c.last_seq = seq;
    }
    static const struct { const char *ev; void (*read)(const char *event); } READ[] = {
        {"out", take_out}, {"ack", take_ack}, {"done", take_done}, {"error", take_error},
    };
    const struct { const char *ev; int *count; } COUNT[] = {
        {"started", &c.started}, {"stalled", &c.stalled}, {"refused", &c.refused}, {"gap", &c.gaps},
    };
    for (size_t row = 0; row < sizeof READ / sizeof READ[0]; row++)
        if (is(event, READ[row].ev)) READ[row].read(event);
    for (size_t row = 0; row < sizeof COUNT / sizeof COUNT[0]; row++)
        if (is(event, COUNT[row].ev)) (*COUNT[row].count)++;
}

/* Feeds stdin inside the window: never a chunk starting 4 chunks past the panel's last `ack` of stdin. */
static void feed(void)
{
    if (!c.feeding) return;
    while (c.in_sent < c.in_length && c.in_sent < (size_t) c.in_next + CAP_PYTHON_DEV_WINDOW * CAP_PYTHON_DEV_CHUNK_BYTES) {
        size_t take_bytes = c.in_length - c.in_sent < CAP_PYTHON_DEV_CHUNK_BYTES ? c.in_length - c.in_sent : CAP_PYTHON_DEV_CHUNK_BYTES;
        char b64[CAP_PYTHON_DEV_CHUNK_B64 + 4];
        python_dev_base64_encode(c.in + c.in_sent, take_bytes, b64, sizeof b64);
        line("PYIN %s %zu %s", c.sid, c.in_sent, b64);
        c.in_sent += take_bytes;
    }
    if (c.in_sent == c.in_length && !c.in_eof_sent) {
        line("PYEOF %s", c.sid);
        c.in_eof_sent = true;
    }
}

/* One pass of the UI task and the consumer. */
static void step(void)
{
    cap_python_dev_tick();
    for (; s_seen < published(); s_seen++) take(s_events[s_seen]);
    uint32_t now = python_dev_now_ms();
    bool ack = c.last_seq > 0 && (c.ack_mode == 1 || (c.ack_mode == 2 && now - c.last_ack_ms >= 400));
    if (ack) {
        long upto = c.ack_mode == 2 ? c.last_seq : c.last_seq;
        char text[48];
        snprintf(text, sizeof text, "PYACK %s %ld", c.sid, upto);
        cap_python_dev_line(text);
        c.last_ack_ms = now;
    }
    feed();
    python_dev_sleep_ms(1);
}

/* Steps until `until` holds or `ms` pass; whether it held. */
static bool run_until(bool (*until)(void), uint32_t ms)
{
    uint32_t began = python_dev_now_ms();
    while (!until()) {
        if (python_dev_now_ms() - began > ms) return false;
        step();
    }
    return true;
}
static bool finished(void) { return c.done[0] != '\0'; }
static bool any_stall(void) { return c.stalled > 0; }

static void sha_hex(const void *data, size_t length, char out[65])
{
    uint8_t digest[32];
    python_dev_sha256(data, length, digest);
    for (int index = 0; index < 32; index++) sprintf(out + index * 2, "%02x", digest[index]);
}

/* PYRUN and the source through the window; true when every byte was acked. */
static bool upload(const char *sid, const char *source, size_t length, const char *extra)
{
    char sha[65];
    sha_hex(source, length, sha);
    line("PYRUN %s %zu %s%s%s", sid, length, sha, extra ? " " : "", extra ? extra : "");
    size_t sent = 0;
    uint32_t began = python_dev_now_ms();
    while ((size_t) c.src_next < length && python_dev_now_ms() - began < 5000) {
        while (sent < length && sent < (size_t) c.src_next + CAP_PYTHON_DEV_WINDOW * CAP_PYTHON_DEV_CHUNK_BYTES) {
            size_t take_bytes = length - sent < CAP_PYTHON_DEV_CHUNK_BYTES ? length - sent : CAP_PYTHON_DEV_CHUNK_BYTES;
            char b64[CAP_PYTHON_DEV_CHUNK_B64 + 4];
            python_dev_base64_encode((const uint8_t *) source + sent, take_bytes, b64, sizeof b64);
            line("PYSRC %s %zu %s", sid, sent, b64);
            sent += take_bytes;
        }
        step();
    }
    return (size_t) c.src_next == length;
}

/* A script run to its end with the consumer acking every event. */
static void run_script(const char *sid, const char *source, const char *extra, int ack_mode, uint32_t ms)
{
    consumer_reset(sid, ack_mode);
    ok(upload(sid, source, strlen(source), extra), "the source was taken whole");
    line("PYGO %s", sid);
    ok(run_until(finished, ms), "the session ended within %u ms (result '%s')", ms, c.done);
    if (getenv("DEV_DUMP")) printf("--- console of %s ---\n%.*s\n---\n", sid, (int) c.out_length, (const char *) c.out);
}

static bool out_has(const char *text)
{
    c.out = realloc(c.out, c.out_length + 1);
    c.out[c.out_length] = '\0';
    return strstr((const char *) c.out, text) != NULL;
}

static bool any_event_has(const char *text)
{
    for (size_t index = 0; index < published(); index++)
        if (strstr(s_events[index], text)) return true;
    return false;
}

/* ------------------------------------------------------------------------------- the cases -- */

static int s_port;
static int s_searches;   /* cap_ssdp_search() calls, counted by its --wrap */

static void case_unarmed(void)
{
    cap_python_dev_arm(0);
    consumer_reset("u1", 1);
    size_t before = published();
    line("PYRUN u1 10 %064d", 0);
    line("PYSTATE");
    line("PYSRC u1 0 aGk=");
    for (int index = 0; index < 5; index++) step();
    int refused = 0;
    for (size_t index = before; index < published(); index++)
        refused += is(s_events[index], "refused") && strstr(s_events[index], "not armed") != NULL;
    ok(refused == 3, "every PY* line is refused 'not armed' when unarmed (%d of 3)", refused);
    ok(!cap_python_dev_arm(61), "devpy=61 is refused: 1..60 minutes");
    ok(cap_python_dev_arm(5) && cap_python_dev_armed(), "devpy=5 arms it");
}

/* PYARM over dn/ctrl arms as devpy= does (2026-10-22), unarmed or not; it is the one PY* line an unarmed panel takes. */
static void case_remote_arm(void)
{
    cap_python_dev_arm(0);
    size_t before = published();
    cap_python_dev_line("PYARM 61");
    cap_python_dev_line("PYARM x");
    ok(!cap_python_dev_armed(), "PYARM 61 and PYARM x arm nothing");
    cap_python_dev_line("PYARM 7");
    ok(cap_python_dev_armed(), "PYARM 7 arms an unarmed panel");
    int refused = 0, armed = 0;
    for (size_t index = before; index < published(); index++) {
        refused += is(s_events[index], "refused") && strstr(s_events[index], "0..60") != NULL;
        armed += is(s_events[index], "armed") && strstr(s_events[index], "\"minutes\":7") && strstr(s_events[index], "\"seq\":0");
    }
    ok(refused == 2 && armed == 1, "answered on up/py: two refusals, one `armed` (%d, %d)", refused, armed);
    run_script("a1", "print('armed run')\n", NULL, 1, 3000);
    ok(out_has("armed run\n"), "and a PYRUN then runs");
    cap_python_dev_line("PYARM 0");
    ok(!cap_python_dev_armed(), "PYARM 0 disarms");
    cap_python_dev_arm(5);
}

static void case_hello(void)
{
    run_script("h1", "print('hello', 1 + 1)\nimport lumilang\nlumilang.write(b'raw\\n')\n", NULL, 1, 3000);
    ok(c.started == 1 && !strcmp(c.done, "ok"), "started, then done ok (done '%s': %s)", c.done, c.done_detail);
    ok(out_has("hello 2\nraw\n"), "print() and lumilang.write() reach the console in order");
    ok(!c.seq_broken && c.last_seq >= 4, "seq counts up from 1 with no gap (last %ld)", c.last_seq);
}

static void case_traceback(void)
{
    run_script("t1", "def f():\n    raise ValueError('boom')\nprint('before')\nf()\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "error") && c.errors == 1, "a raise ends the session as error (done '%s')", c.done);
    ok(out_has("before\nTraceback") && out_has("ValueError: boom"), "the traceback is on the console");
    ok(strstr(c.error_detail, "boom") != NULL, "the error event names it (%s)", c.error_detail);
    run_script("t2", "print('x'\n", NULL, 1, 3000);
    ok(c.started == 0 && c.errors == 1 && out_has("SyntaxError"), "a compile error is said, never started");
    char deep[2 * 80 + 1] = "";
    memset(deep, '[', 80);
    memset(deep + 80, ']', 80);
    run_script("t3", deep, NULL, 1, 3000);
    ok(c.started == 0 && c.errors == 1 && out_has("line 1 nests more than 48 levels deep"),
       "a source nested past the bound is refused (%s)", c.error_detail);
}

static void case_sha(void)
{
    consumer_reset("s1", 1);
    const char *source = "print(1)\n";
    char sha[65];
    sha_hex("print(2)\n", 9, sha);
    line("PYRUN s1 9 %s", sha);
    char b64[32];
    python_dev_base64_encode((const uint8_t *) source, 9, b64, sizeof b64);
    line("PYSRC s1 0 %s", b64);
    line("PYGO s1");
    for (int index = 0; index < 50; index++) step();
    ok(c.upload_errors == 1 && strstr(c.error_detail, "sha256"), "a wrong sha256 is an upload error (%s)", c.error_detail);
    ok(c.started == 0, "and nothing ran");
}

static void case_order(void)
{
    consumer_reset("o1", 1);
    char source[1001];
    memset(source, '#', 999);
    memcpy(source, "print('ordered')\n", 17);
    source[999] = '\n';
    source[1000] = '\0';
    char sha[65], b64[CAP_PYTHON_DEV_CHUNK_B64 + 4];
    sha_hex(source, 1000, sha);
    line("PYRUN o1 1000 %s", sha);
    for (int index = 0; index < 5; index++) step();
    python_dev_base64_encode((const uint8_t *) source + 450, 450, b64, sizeof b64);
    line("PYSRC o1 450 %s", b64);   /* ahead of what the panel holds */
    for (int index = 0; index < 5; index++) step();
    ok(c.src_next == 0, "a chunk out of order is not taken: next stays 0 (%ld)", c.src_next);
    python_dev_base64_encode((const uint8_t *) source, 450, b64, sizeof b64);
    line("PYSRC o1 0 %s", b64);
    line("PYSRC o1 0 %s", b64);   /* a duplicate */
    for (int index = 0; index < 5; index++) step();
    ok(c.src_next == 450, "the first chunk is taken once, its duplicate adds nothing (%ld)", c.src_next);
    python_dev_base64_encode((const uint8_t *) source + 300, 450, b64, sizeof b64);
    line("PYSRC o1 300 %s", b64);   /* overlapping: only its tail is new */
    python_dev_base64_encode((const uint8_t *) source + 750, 250, b64, sizeof b64);
    line("PYSRC o1 750 %s", b64);
    for (int index = 0; index < 5; index++) step();
    ok(c.src_next == 1000, "an overlapping resend adds its tail, then the rest (%ld)", c.src_next);
    line("PYGO o1");
    ok(run_until(finished, 3000) && !strcmp(c.done, "ok") && out_has("ordered\n"), "the reassembled source runs");
}

static void case_window(void)
{
    consumer_reset("w1", 1);
    const char *source = "import lumilang\nprint(len(lumilang.stdin.read(10)))\n";
    ok(upload("w1", source, strlen(source), NULL), "uploaded");
    char b64[CAP_PYTHON_DEV_CHUNK_B64 + 4];
    uint8_t chunk[CAP_PYTHON_DEV_CHUNK_BYTES];
    memset(chunk, 'a', sizeof chunk);
    python_dev_base64_encode(chunk, sizeof chunk, b64, sizeof b64);
    for (int index = 0; index < 4; index++) line("PYIN w1 %d %s", index * 450, b64);
    for (int index = 0; index < 5; index++) step();
    ok(c.upload_errors == 0, "four chunks before any read fit the window");
    line("PYIN w1 1800 %s", b64);
    for (int index = 0; index < 5; index++) step();
    ok(c.upload_errors == 1 && strstr(c.error_detail, "window"), "a fifth un-acked chunk is refused (%s)", c.error_detail);
    char big[CAP_PYTHON_DEV_CHUNK_B64 + 8];
    memset(big, 'A', CAP_PYTHON_DEV_CHUNK_B64 + 4);
    big[CAP_PYTHON_DEV_CHUNK_B64 + 4] = '\0';
    cap_python_dev_line("PYIN w1 0 AAAA");   /* a repeat: nothing new, nothing refused */
    char overlong[CAP_PYTHON_DEV_LINE_MAX];
    snprintf(overlong, sizeof overlong, "PYIN w1 0 %s", big);
    cap_python_dev_line(overlong);
    for (int index = 0; index < 5; index++) step();
    ok(c.upload_errors == 2, "a chunk over 600 base64 characters is refused (%d)", c.upload_errors);
    line("PYGO w1");
    ok(run_until(finished, 3000) && out_has("10\n"), "the script read its 10 bytes");
}

static char *source_of_size(size_t size)
{
    char *source = malloc(size + 1);
    const char *head = "total = 0\n";
    const char *tail = "print('total', total)\n";
    size_t at = strlen(head);
    memcpy(source, head, at);
    int lines = 0;
    while (at + 40 + strlen(tail) < size) {
        at += (size_t) sprintf(source + at, "total += %d\n", lines % 7);
        lines++;
    }
    while (at + strlen(tail) + 1 < size) source[at++] = '#';
    source[at++] = '\n';
    memcpy(source + at, tail, strlen(tail));
    at += strlen(tail);
    source[at] = '\0';
    int total = 0;
    for (int index = 0; index < lines; index++) total += index % 7;
    (void) total;
    return source;
}

static void case_big_source(void)
{
    char *source = source_of_size(CAP_PYTHON_DEV_SOURCE_MAX);
    ok(strlen(source) == CAP_PYTHON_DEV_SOURCE_MAX, "the source is exactly %u bytes (%zu)", CAP_PYTHON_DEV_SOURCE_MAX, strlen(source));
    run_script("b1", source, NULL, 1, 20000);
    ok(!strcmp(c.done, "ok") && out_has("total "), "a %u-byte source compiles and runs (done '%s': %s)", CAP_PYTHON_DEV_SOURCE_MAX, c.done, c.done_detail);
    free(source);
    size_t before = published();
    line("PYRUN b2 %u %064d", CAP_PYTHON_DEV_SOURCE_MAX + 1, 0);
    step();
    ok(published() > before && strstr(s_events[before], "over 131072"), "one byte more is refused at PYRUN");
}

/* The pattern a script prints: line n is n + 100000000, 90 'x' and a newline: 100 bytes. */
static const char *PRINTER = "import lumilang\nfor n in range(%d):\n    print(str(n + 100000000) + 'x' * 90)\nprint('END')\n";

static bool pattern_ok(size_t lines)
{
    if (c.out_length != lines * 100 + 4) return false;
    char expected[101];
    for (size_t n = 0; n < lines; n++) {
        snprintf(expected, sizeof expected, "%09zu%90s", n + 100000000u, "");
        memset(expected + 9, 'x', 90);
        expected[99] = '\n';
        if (memcmp(c.out + n * 100, expected, 100)) return false;
    }
    return !memcmp(c.out + lines * 100, "END\n", 4);
}

static void case_blocked_print(void)
{
    char source[200];
    snprintf(source, sizeof source, PRINTER, 3000);   /* 300 KB: more than twice the ring */
    consumer_reset("p1", 0);
    ok(upload("p1", source, strlen(source), NULL), "uploaded");
    line("PYGO p1");
    ok(run_until(any_stall, 3000), "print() blocked on the full ring says `stalled`");
    ok(!finished() && c.out_length <= CAP_PYTHON_DEV_OUT_RING, "nothing past the ring was sent unacked (%zu)", c.out_length);
    c.ack_mode = 1;
    ok(run_until(finished, 10000) && !strcmp(c.done, "ok"), "acks resume it to the end (done '%s')", c.done);
    ok(pattern_ok(3000), "every byte arrived, in order (%zu bytes)", c.out_length);
    ok(c.stalled == 1, "one `stalled` for the one block (%d)", c.stalled);
}

static void case_stall_end(void)
{
    char source[200];
    snprintf(source, sizeof source, PRINTER, 3000);
    consumer_reset("p2", 0);
    ok(upload("p2", source, strlen(source), NULL), "uploaded");
    uint32_t began = python_dev_now_ms();   /* before PYGO: the script runs on its own thread, and a loaded runner may pause this one right after it */
    line("PYGO p2");
    ok(run_until(finished, 5000), "a consumer that never acks ends the session");
    uint32_t took = python_dev_now_ms() - began;
    ok(!strcmp(c.done, "stalled") && strstr(c.done_detail, "no PYACK"), "as `stalled` (%s: %s)", c.done, c.done_detail);
    ok(took >= PYTHON_DEV_STALL_END_MS, "after the stall bound (%u ms)", took);
}

static void case_stop_unblocks(void)
{
    char source[200];
    snprintf(source, sizeof source, PRINTER, 3000);
    consumer_reset("p3", 0);
    ok(upload("p3", source, strlen(source), NULL), "uploaded");
    line("PYGO p3");
    ok(run_until(any_stall, 3000), "blocked");
    uint32_t began = python_dev_now_ms();
    line("PYSTOP p3");
    ok(run_until(finished, 1000) && !strcmp(c.done, "stopped"), "PYSTOP ends a blocked print() (%s)", c.done);
    ok(python_dev_now_ms() - began < 500, "promptly");
}

static void case_megabytes(void)
{
    char source[200];
    snprintf(source, sizeof source, PRINTER, 30000);   /* 3 MB */
    python_dev_cpu_limit = 60000u;   /* ~130 ms of 1.5 s here; a loaded runner once ran it out at 2.7 MB */
    run_script("m1", source, NULL, 1, 60000);
    python_dev_cpu_limit = PYTHON_DEV_CPU_MS;
    ok(!strcmp(c.done, "ok") && pattern_ok(30000), "3 MB printed, not a byte lost (%zu bytes, %s)", c.out_length, c.done);
    ok(!c.seq_broken, "seq unbroken across %ld events", c.last_seq);
}

static void case_budget(void)
{
    run_script("c1", "n = 0\nwhile True:\n    n += 1\n", NULL, 1, PYTHON_DEV_CPU_MS + 3000);
    ok(!strcmp(c.done, "budget") && strstr(c.done_detail, "CPU budget"), "a busy loop ends at the CPU budget (%s: %s)", c.done, c.done_detail);
    run_script("c2", "import lumilang\nlumilang.stdin.read(4)\n", NULL, 1, PYTHON_DEV_CALL_MS + 3000);
    ok(!strcmp(c.done, "budget") && strstr(c.done_detail, "stdin.read"), "a read with no stdin ends at the call bound (%s)", c.done_detail);
    /* Blocked in print() for longer than the CPU budget, acks trickling in: not interpreter time. */
    char source[200];
    snprintf(source, sizeof source, PRINTER, 6000);
    uint32_t began = python_dev_now_ms();
    run_script("c3", source, NULL, 2, 60000);
    uint32_t took = python_dev_now_ms() - began;
    ok(!strcmp(c.done, "ok") && pattern_ok(6000), "a print() held back by slow acks completes (%s: %s)", c.done, c.done_detail);
    ok(took > PYTHON_DEV_CPU_MS, "over more wall time (%u ms) than the CPU budget (%u)", took, PYTHON_DEV_CPU_MS);
}

static void case_stdin(void)
{
    static uint8_t data[20000];
    uint32_t sum = 0;
    for (size_t index = 0; index < sizeof data; index++) sum += data[index] = (uint8_t) (index * 7 + 3);
    consumer_reset("i1", 1);
    const char *source = "import lumilang\ntotal = 0\nsize = 0\nwhile True:\n    b = lumilang.stdin.read(700)\n    if not b:\n"
                         "        break\n    size += len(b)\n    total += sum(b)\nprint(size, total)\nprint(lumilang.stdin.read())\n";
    ok(upload("i1", source, strlen(source), NULL), "uploaded");
    c.in = data;
    c.in_length = sizeof data;
    c.feeding = true;
    line("PYGO i1");
    ok(run_until(finished, 10000) && !strcmp(c.done, "ok"), "the script read stdin to its end (%s: %s)", c.done, c.done_detail);
    char expected[64];
    snprintf(expected, sizeof expected, "%zu %u\nb''\n", sizeof data, sum);
    ok(out_has(expected), "every stdin byte, in order, then b'' at EOF");
    ok(c.upload_errors == 0, "the feeder never overran the window");
}

static void case_http(void)
{
    char source[1200];
    snprintf(source, sizeof source,
             "import lumilang\n"
             "r = lumilang.http.request('GET', 'http://127.0.0.1:%d/big', headers={'X-Probe': 'dev-48'}, auth=('bearer', 'tok-SECRET-1'))\n"
             "print(r.status, r.length, r.content_type)\n"
             "size = 0\ntotal = 0\n"
             "while True:\n    b = r.read(1024)\n    if not b:\n        break\n    size += len(b)\n    total = (total + sum(b)) %% 65521\n"
             "print('header', r.header('CONTENT-type'), r.header('X-None'), r.header('Content'), r.header(''))\nr.close()\nprint('closed', r.header('Content-Type'))\nprint('got', size, total)\n"
             "r = lumilang.http.request('GET', 'http://user:pw-SECRET-2@127.0.0.1:%d/basic')\nprint('basic', r.status, r.read())\n"
             "r = lumilang.http.request('GET', 'http://127.0.0.1:%d/big', headers={'X-Probe': 'dev-48'})\nprint('noauth', r.status)\nr.close()\n"
             "r = lumilang.http.request('GET', 'http://127.0.0.1:%d/latin')\nprint('kind', r.content_type)\nr.close()\n",
             s_port, s_port, s_port, s_port);
    run_script("x1", source, NULL, 1, 60000);
    uint32_t total = 0;
    for (size_t index = 0; index < 5u * 1024u * 1024u; index++) total = (total + (uint8_t) ((index * 31 + 7) & 0xFF)) % 65521u;
    char expected[64];
    snprintf(expected, sizeof expected, "got %u %u\n", 5u * 1024u * 1024u, total);
    ok(!strcmp(c.done, "ok"), "the http script ran (%s: %s)", c.done, c.done_detail);
    ok(out_has("200 5242880 application/octet-stream\n"), "status, length and type of the 5 MB answer");
    ok(out_has("header application/octet-stream None None None\n") && out_has("closed None\n"), "Response.header() finds one by its whole name in any case");
    ok(out_has(expected), "5 MB streamed through Response.read(1024) whole (%s)", expected);
    ok(out_has("basic 200 b'basic ok'"), "a URL's userinfo became Basic credentials");
    ok(out_has("noauth 401"), "without the bearer the server refuses: it checked the header");
    ok(out_has("kind text/plain; name=Z\xef\xbf\xbdne\n"), "a header byte that is not UTF-8 reads as U+FFFD");
    ok(!any_event_has("tok-SECRET-1") && !any_event_has("pw-SECRET-2"), "no event carries a secret");
}

/* Arguments of the panel's modules given values of other types: a TypeError or ValueError. */
static void case_argument_types(void)
{
    static const char SCRIPT[] =
        "import lumilang\nL = lumilang\nclass D(dict):\n    pass\nclass T(tuple):\n    pass\nclass O:\n    pass\n"
        "WRONG = (5, -1, 0x3ffffffe, 1.5, True, 'ab', b'\\x00\\x01', [1], [None] * 3, (1, 2), ('basic', 1, 2), ('bearer', O()), {}, {1: 2}, {'a': 5}, {'a': None}, D(), D(a='b'), T((1, 2)), O(), O, print, L, dict)\n"
        "U = 'http://127.0.0.1:9/'\nask = L.http.request\nstream = L.json.stream(['/a'])\ntold = tries = 0\n"
        "def give(name, call, values=WRONG):\n    global tries\n    for value in values:\n        tries += 1\n        try:\n            call(value)\n"
        "        except (TypeError, ValueError, AttributeError, OSError, RuntimeError):\n            pass\n"
        "for value in WRONG:\n    if type(value) is not dict:\n        try:\n            ask('GET', U, headers=value)\n        except TypeError as error:\n            told += str(error) == 'http: headers is a dict'\n"
        "print('headers', told == sum(type(value) is not dict for value in WRONG))\n"
        "give('method', lambda v: ask(v, U))\ngive('url', lambda v: ask('GET', v))\ngive('headers', lambda v: ask('GET', U, headers=v))\n"
        "give('value', lambda v: ask('GET', U, headers={'X-A': v}))\ngive('body', lambda v: ask('POST', U, body=v))\ngive('auth', lambda v: ask('GET', U, auth=v))\n"
        "give('token', lambda v: ask('GET', U, auth=('bearer', v)))\ngive('password', lambda v: ask('GET', U, auth=('basic', 'a', v)))\ngive('user', lambda v: ask('GET', U, auth=('basic', v, 'a')))\n"
        "give('timeout', lambda v: ask('GET', U, timeout_ms=v))\ngive('secret', L.secret)\ngive('ssdp', lambda v: L.ssdp.search(v, 5))\ngive('ssdp time', lambda v: L.ssdp.search('', v))\n"
        "for kind in (L.json, L.xml):\n    give('paths', lambda v: kind.stream(v).close())\n    give('path', lambda v: kind.stream([v]).close())\n    give('scratch', lambda v: kind.stream(['/a'], scratch=v).close())\n"
        "give('feed', stream.feed)\ngive('get', L.get)\ngive('key', lambda v: L.set(v, 1))\ngive('verb', L.emit)\ngive('value', lambda v: L.emit('a', v))\n"
        "give('on', lambda v: L.on(v, 5))\ngive('handler', lambda v: L.on('a', v), (5, 'a', None, [1]))\ngive('every', lambda v: L.every(v, 5))\n"
        "give('write', L.write, (5, None, [1], O(), {}))\ngive('read', L.stdin.read, ('a', None, [1], O(), {}))\n"
        "give('i2c', lambda v: L.i2c.write(v, v, v))\ngive('i2c read', lambda v: L.i2c.write_read(v, v, v, v))\n"
        "print('tries', tries > 600)\n";
    run_script("t1", SCRIPT, NULL, 1, 60000);
    ok(!strcmp(c.done, "ok") && out_has("tries True\n"), "arguments of other types are refused (%s: %s)", c.done, c.done_detail);
    ok(out_has("headers True\n"), "request() says what its headers are");
}

/* The ```python block of calling-capabilities.md (EXAMPLE_DOC) that opens with `opening`, its closing fence cut off;
 * NULL, said, when it is not there. Each call reloads the one buffer. */
static char *doc_example(const char *opening)
{
    static char doc[128 * 1024];
    const char *path = getenv("EXAMPLE_DOC");
    FILE *file = path ? fopen(path, "r") : NULL;
    size_t length = file ? fread(doc, 1, sizeof doc - 1, file) : 0;
    if (file) fclose(file);
    doc[length] = '\0';
    char fenced[96];
    snprintf(fenced, sizeof fenced, "```python\n%s", opening);
    char *begin = strstr(doc, fenced);
    char *end = begin ? strstr(begin, "\n```") : NULL;
    ok(end && length < sizeof doc - 1, "the example opening '%.24s' is in %s, read whole", opening, path ? path : "(EXAMPLE_DOC unset)");
    if (!end) return NULL;
    end[1] = '\0';
    return begin + strlen("```python\n");
}

/* The sum test_cap_python_dev.py's /api/states bytes 0..count-1 make, as the scripts below fold them. */
static unsigned states_sum(unsigned count)
{
    unsigned total = 0;
    for (unsigned index = 0; index < count; index++) total = (total + ((index * 31 + 7) & 0xFF)) % 65521u;
    return total;
}

/* #3317: a later request() ends an earlier Response's transfer; that Response keeps what it received, then raises. A
 * body the server declared and cut short raises too. */
static void case_http_later(void)
{
    char source[1400];
    snprintf(source, sizeof source,
             "import lumilang\nbase = 'http://127.0.0.1:%d'\n"
             "a = lumilang.http.request('GET', base + '/api/states')\n"
             "b = lumilang.http.request('GET', base + '/api/config')\n"
             "print('b', b.status, b.read())\nb.close()\n"
             "got = 0\ntotal = 0\n"
             "try:\n    while True:\n        piece = a.read(1024)\n        if not piece:\n            break\n"
             "        got += len(piece)\n        total = (total + sum(piece)) %% 65521\n    print('a whole', got)\n"
             "except OSError as error:\n    print('a cut', got, total, error)\n"
             "a.close()\n"
             "s = lumilang.http.request('GET', base + '/short')\n"
             "try:\n    while s.read(1024):\n        pass\n    print('short whole')\n"
             "except OSError as error:\n    print('short raised', error)\n",
             s_port);
    run_script("x2", source, NULL, 1, 20000);
    ok(!strcmp(c.done, "ok"), "the script ran (%s: %s)", c.done, c.done_detail);
    ok(out_has("b 200 b'{\"version\": 1}'\n"), "the later request's answer is whole");
    const char *cut = strstr((const char *) c.out, "a cut ");
    unsigned got = 0, total = 0, said = 0;
    bool parsed = cut && sscanf(cut, "a cut %u %u http: cut short by a later request() after %u bytes", &got, &total, &said) == 3;
    ok(parsed && got == said && got <= 4096u, "the earlier Response raises after the bytes it received, and says how many (%s)",
       cut ? cut : "no 'a cut' line");
    ok(parsed && total == states_sum(got), "...and those bytes are its own, not the later answer's");
    ok(out_has("short raised http: "), "a declared body the server cut short raises instead of ending clean");
}

/* calling-capabilities.md's lumilang.http example, as it stands there, `base` pointed at the loopback server. */
static void case_http_example(void)
{
    char *begin = doc_example("import lumilang\n# Read each answer to its end");
    static const char BASE[] = "'http://192.168.1.10:8123'";
    char *base = begin ? strstr(begin, BASE) : NULL;
    ok(base != NULL, "the example names its base as %s", BASE);
    if (!base) return;
    static char source[4096];
    snprintf(source, sizeof source, "%.*s'http://127.0.0.1:%d'%s", (int) (base - begin), begin, s_port, base + strlen(BASE));
    run_script("x3", source, NULL, 1, 20000);
    const char *cut = strstr((const char *) c.out, "first: http: cut short by a later request() after ");
    unsigned said = 0;
    ok(!strcmp(c.done, "ok") && out_has("states 200 20000 20000\n") && out_has("config 200 14\n"),
       "the documented example reads whole answers (%s: %s)", c.done, c.done_detail);
    ok(cut && sscanf(cut, "first: http: cut short by a later request() after %u bytes", &said) == 1 && said <= 4096u,
       "...and the cut one raises with its byte count, as the text says");
}

/* feed() runs in every step(), so a chunk is sent at once; the script's read of it is what an `ack` of stdin follows. */
static bool first_chunk_read(void)
{
    return c.in_next > 0 || c.done[0];
}

static void case_upload(void)
{
    /* 2 MB through a loaded runner: a 12 s whole-request budget failed once on main (sent 0, acked 0); this case's own wait is 60 s. */
    setenv("CAP_HTTPS_HOST_TIMEOUT_MS", "60000", 1);
    size_t size = 2u * 1024u * 1024u + 123u;
    uint8_t *data = malloc(size);
    for (size_t index = 0; index < size; index++) data[index] = (uint8_t) (index * 13 + 5);
    char sha[65];
    sha_hex(data, size, sha);
    char source[600];
    snprintf(source, sizeof source,
             "import lumilang\nr = lumilang.http.request('PUT', 'http://127.0.0.1:%d/upload', headers={'X-Probe': 'dev-48'},"
             " auth=('basic', 'u', 'p'), body=lumilang.stdin)\nprint(r.status, r.read())\n", s_port);
    consumer_reset("y1", 1);
    ok(upload("y1", source, strlen(source), NULL), "uploaded");
    c.in = data;
    c.in_length = size;
    c.feeding = true;
    line("PYGO y1");
    /* Two failures looked alike once on main ("sent 0, acked 0" after 12 s): the script never asked for its body, or the transfer was slow.
     * This line tells them apart: the script reads its first chunk within 5 s of the start, or the run says so
     * (sent 0: the test's step loop did not feed; sent > 0, acked 0: the script did not read). */
    if (!run_until(first_chunk_read, 5000))
        printf("  upload: no stdin chunk was acked within 5 s of PYGO (sent %zu, acked %ld, done '%s')\n", c.in_sent, c.in_next, c.done);
    ok(run_until(finished, 60000) && !strcmp(c.done, "ok"), "a 2 MB streamed upload ran (%s: %s; sent %zu, acked %ld)",
       c.done, c.done_detail, c.in_sent, c.in_next);
    char expected[128];
    snprintf(expected, sizeof expected, "200 b'%zu %s'", size, sha);
    ok(out_has(expected), "the server read every byte (%s)", expected);
    unsetenv("CAP_HTTPS_HOST_TIMEOUT_MS");
    free(data);
}

static void case_i2c(void)
{
    fake_i2c_reset();
    fake_i2c_add_climate_sensor(0x44, 2341, 4520);
    const char *source = "import lumilang\nh = lumilang.i2c.open()\nprint('open', h > 0)\n"
                         "print('w', lumilang.i2c.write(h, 0x44, b'\\x24\\x00'))\nf = lumilang.i2c.read(h, 0x44, 6)\n"
                         "print('t', -4500 + 17500 * (f[0] << 8 | f[1]) // 65535)\nprint('denied', lumilang.i2c.read(h, 0x45, 1))\n";
    run_script("q1", source, "i2c=0:44", 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("open True\nw 2\nt 2340\n"), "the granted sensor reads 23.40 C (%s)", c.done_detail);
    ok(out_has("denied -3"), "an address outside the grant is DENIED");
    run_script("q3", "import lumilang\nh = lumilang.i2c.open()\nprint('hex', lumilang.i2c.write(h, 0x44, b'\\x24\\x00'))\n", "i2c=0:0x44,0x45", 1, 3000);
    ok(out_has("hex 2\n"), "a grant of 0x-prefixed addresses, as the MCP sends it, opens the sensor (%s)", c.done_detail);
    const char *replaces =
        "import lumilang\nclass Data(bytes):\n    pass\ndata = Data(b'\\x24')\n"
        "class Address:\n    def __int__(self):\n        super(Data, data).__init__(b'\\x24\\x00')\n        return 0x44\n"
        "print('replaced', lumilang.i2c.write(lumilang.i2c.open(), Address(), data))\n";
    run_script("q4", replaces, "i2c=0:44", 1, 3000);
    ok(out_has("replaced 2\n"), "write() takes its data's bytes after its address's __int__ (%s)", c.done_detail);
    run_script("q2", "import lumilang\nprint(lumilang.i2c.open())\n", NULL, 1, 3000);
    ok(out_has("-3\n"), "no grant in PYRUN: open() is DENIED");
    cap_i2c_grant_t again = {"dev-python", 0, 1, {0x44}};
    int32_t handles[CAP_I2C_HANDLES_MAX];
    bool free_slots = true;
    for (size_t slot = 0; slot < CAP_I2C_HANDLES_MAX; slot++) free_slots &= (handles[slot] = cap_i2c_open(&again)) > 0;
    cap_i2c_close_owner("dev-python");
    ok(free_slots, "the session's end closed its handles");
}

/* @req PLG-117 */
static void case_slice(void)
{
    run_script("sl1", "s = 'uuid:RINCON_ABC::urn'\nprint(s[5:15], s[-3:], s[:4], b'abcdef'[1:4], [1, 2, 3, 4][1:-1])\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("RINCON_ABC urn uuid b'bcd' [2, 3]\n"), "str, bytes and list slice (%s)", c.done_detail);
    run_script("sl3", "print('abc'[::-1])\n", NULL, 1, 3000);
    ok(out_has("NotImplementedError"), "a step other than 1 is refused, named (%s)", c.done_detail);
}

/* @req PLG-122 */
static void case_format_string(void)
{
    run_script("fs1", "x = 2.375\nname = 'Muster'\nprint(f'{name}: {x:.1f} {x * 2} {len(name)}-{name[0]}')\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("Muster: 2.4 4.75 6-M\n"), "f-strings format as CPython (%s)", c.done_detail);
    run_script("fs2", "print('%d' % 3)\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("3\n"), "%% formatting prints as CPython (%s)", c.done_detail);
}

/* @req DEV-49 */
static void case_compile_text(void)
{
    run_script("ev1", "for call in (lambda: eval('1'), lambda: exec('x = 1')):\n"
                      "    try:\n"
                      "        call()\n"
                      "    except NameError as error:\n"
                      "        print(error)\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("name 'eval' isn't defined\n") && out_has("name 'exec' isn't defined\n"),
       "a session has no eval() or exec(), as no app has (%s)", c.done_detail);
}

/* @req PLG-121 */
static const char *STREAMS =
    "import lumilang\n"
    "PORT = %d\n"
    "\n"
    "\n"
    "def fetch(path):\n"
    "    return lumilang.http.request('GET', 'http://127.0.0.1:' + str(PORT) + path)\n"
    "\n"
    "\n"
    "def values(stream, path, piece):\n"
    "    response = fetch(path)\n"
    "    found = []\n"
    "    chunk = response.read(piece)\n"
    "    while chunk:\n"
    "        found = found + stream.feed(chunk)\n"
    "        chunk = response.read(piece)\n"
    "    response.close()\n"
    "    stream.end()\n"
    "    return [value for index, value, truncated in found]\n"
    "\n"
    "\n"
    "body = '/Envelope/Body/'\n"
    "print('transport', values(lumilang.xml.stream([body + 'GetTransportInfoResponse/CurrentTransportState']), '/fixture/AVTransport.GetTransportInfo.xml', 1))\n"
    "print('volume', values(lumilang.xml.stream([body + 'GetVolumeResponse/CurrentVolume']), '/fixture/RenderingControl.GetVolume.xml', 7))\n"
    "print('zone', values(lumilang.xml.stream([body + '^/CurrentZoneName']), '/fixture/DeviceProperties.GetZoneAttributes.xml', 13) == ['Z\\xf6ne 1'])\n"
    "print('fault', values(lumilang.xml.stream([body + 'Fault/detail/UPnPError/errorCode']), '/fixture/fault.SetVolume.xml', 64))\n"
    "print('services', len(values(lumilang.xml.stream(['/root/device/serviceList/service/controlURL']), '/fixture/device_description.xml', 64)))\n"
    "didl = values(lumilang.xml.stream([body + 'GetPositionInfoResponse/TrackMetaData'], scratch=4096), '/fixture/AVTransport.GetPositionInfo.xml', 37)[0]\n"
    "inner = lumilang.xml.stream(['/DIDL-Lite/item/title', '/DIDL-Lite/item/creator', '/DIDL-Lite/item/res/@duration'])\n"
    "print('didl', [value for index, value, truncated in inner.feed(didl)])\n"
    "inner.end()\n"
    "stream = lumilang.json.stream('.items[].id')\n"
    "whole = lumilang.json.stream('{count, ok}')\n"
    "response = fetch('/big.json')\n"
    "count = 0\n"
    "last = None\n"
    "tail = []\n"
    "chunk = response.read(509)\n"
    "size = 0\n"
    "while chunk:\n"
    "    size += len(chunk)\n"
    "    for last in stream.feed(chunk):\n"
    "        count += 1\n"
    "    tail += whole.feed(chunk)\n"
    "    chunk = response.read(509)\n"
    "response.close()\n"
    "tail += stream.end() + whole.end()\n"
    "print('big', size > 2000000, count, last, len(tail), tail[0]['count'], tail[0]['ok'])\n"
    "def first(stream, text):\n"
    "    found = stream.feed(text)\n"
    "    stream.close()\n"
    "    return found[0]\n"
    "print('cutoff', first(lumilang.xml.stream(['/a'], scratch=16), '<a>' + 'x' * 15 + '\\u2588\\u2588</a>'))\n"
    "print('latin', first(lumilang.json.stream('.a'), b'{\"a\": \"Z\\xf6ne\\xe9\"}'), first(lumilang.xml.stream(['/a']), b'<a>Z\\xf6ne\\xe9</a>'))\n"
    "for grammar, text in (('json', '{\"a\":1,}'), ('json', '[' * 17), ('xml', '<a></b>'), ('xml', '<a>&nbsp;</a>')):\n"
    "    stream = lumilang.json.stream('.a' if text[0] == '{' else '.') if grammar == 'json' else lumilang.xml.stream(['/a'])\n"
    "    try:\n"
    "        stream.feed(text)\n"
    "        stream.end()\n"
    "    except ValueError as error:\n"
    "        print('refused', error)\n"
    "for module, path in ((lumilang.json, '/items/^/id'), (lumilang.json, 5), (lumilang.json, ['/a', '/items/']), (lumilang.xml, ['/a', 'root'])):\n"
    "    try:\n"
    "        module.stream(path)\n"
    "    except (ValueError, TypeError) as error:\n"
    "        print('unparsed', error)\n"
    "cut = lumilang.json.stream('.a')\n"
    "cut.feed('{\"a\":1')\n"
    "try:\n"
    "    cut.end()\n"
    "except ValueError as error:\n"
    "    print('cut', error)\n"
    "try:\n"
    "    cut.feed('}')\n"
    "except ValueError as error:\n"
    "    print('after', error)\n"
    "held = [lumilang.xml.stream(['/a']) for n in range(4)]\n"
    "try:\n"
    "    lumilang.xml.stream(['/a'])\n"
    "except OSError as error:\n"
    "    print('limit', error)\n"
    "for n in range(6):\n"
    "    lumilang.json.stream('.a')\n"
    "kept = [lumilang.json.stream('.a') for n in range(4)]\n"
    "try:\n"
    "    lumilang.json.stream('.a')\n"
    "except OSError as error:\n"
    "    print('limit', error)\n";

static void case_stream(void)
{
    static char source[6000];
    snprintf(source, sizeof source, STREAMS, s_port);
    run_script("j1", source, NULL, 1, 60000);
    ok(!strcmp(c.done, "ok"), "the stream script ran (%s: %s)", c.done, c.done_detail);
    ok(out_has("transport ['PLAYING']\n") && out_has("volume ['23']\n") && out_has("zone True\n") && out_has("fault ['402']\n"),
       "recorded Sonos replies, read in 1- to 64-byte pieces of a chunked body, give their values");
    ok(out_has("didl ['0:04:26', 'A Test Track', 'Test Artist']\n") && !out_has("services 0\n"),
       "the DIDL-Lite escaped inside a reply parses in a second stream; a repeated element answers per element");
    ok(out_has("big True 60000 59999 1 60000 True\n"), "a 2 MB JSON body, twice the session heap, streams to every value, typed");
    ok(out_has("cutoff (0, 'xxxxxxxxxxxxxxx', True)\n"),
       "a character the scratch cuts in two is left out of the truncated value, not raised");
    ok(out_has("latin Z\xef\xbf\xbdne\xef\xbf\xbd (0, 'Z\xef\xbf\xbdne\xef\xbf\xbd', False)\n"),
       "a device's bytes that are not UTF-8 read as U+FFFD, the last one too");
    ok(out_has("refused json: the document is malformed by byte 8\n") && out_has("refused json: nested deeper than 16\n")
           && out_has("refused xml: the document is malformed by byte 7\n") && out_has("refused xml: the document is malformed by byte 13\n"),
       "a trailing comma, nesting past 16, a wrong end tag and an unknown entity are ValueErrors with the bytes fed");
    ok(out_has("unparsed json: '/items/^/id' is not supported in a filter;") && out_has("unparsed object 'int' isn't a tuple or list\n") && out_has("unparsed json: path 1 does not parse: '/items/'\n") && out_has("unparsed xml: path 1 does not parse: 'root'\n"),
       "a path that does not parse is named with its place in the list");
    ok(out_has("cut json: the document ends unfinished at byte 6\n") && out_has("after json: the stream is closed\n"),
       "a cut document fails at end(), and the stream is closed after");
    ok(out_has("limit xml: 4 streams are open; close one\n") && out_has("limit json: 4 documents are being read; close one\n"),
       "a fifth open stream is refused, and a filter the script dropped is no longer one");
    run_script("j2", "import lumilang\nheld = [lumilang.json.stream('.a') for n in range(4)] + [lumilang.xml.stream(['/a']) for n in range(4)]\nprint('fresh', len(held))\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("fresh 8\n"), "the streams a script left open are freed when it ends (%s)", c.done_detail);
}

/* json.stream(paths), as scripts written before filters call it: what it gave then. @req PLG-193 */
static void case_stream_paths(void)
{
    run_script("p1",
               "import lumilang\nS = lumilang.json.stream\ndef read(paths, text, size, **more):\n    stream = S(paths, **more)\n    found = []\n"
               "    for at in range(0, len(text), size):\n        found += stream.feed(text[at:at + size])\n    print(size, found, stream.end())\n"
               "TEXT = '{\"items\":[{\"id\":1,\"n\":\"a\"},{\"id\":2.5,\"n\":null,\"x\":{\"id\":9}},{\"id\":[3]}],\"o\":{\"k\":{\"id\":4}},\"ok\":true,\"a.b\":\"c\"}'\n"
               "for size in (1, 7, 500):\n    read(['/items/^/id', '/ok', '/items/^/n', '/o/^/id', '/a.b', '/o'], TEXT, size)\n"
               "read(('/a',), '{\"a\":\"' + 'x' * 40 + '\"}', 500, scratch=16)\nread(['/a'], '{\"a\":\"' + 'x' * 15 + '\\u2588\"}', 500, scratch=16)\nread(['/^'], b'[1,\"Z\\xf6\",[2]]', 2)\n"
               "for text in ('{\"a\":1,}', '[' * 17, '{\"a\":1'):\n    stream = S(['/a'])\n    try:\n        stream.feed(text)\n        stream.end()\n    except ValueError as error:\n        print(error)\n"
               "for more in ({'scratch': 15}, {'scratch': 4097}):\n    try:\n        S(['/a'], **more)\n    except ValueError as error:\n        print(error)\n"
               "for paths in ([], ['/a'] * 33, ['a']):\n    try:\n        S(paths)\n    except ValueError as error:\n        print(error)\n"
               "held = [S(['/a']) for n in range(4)]\ntry:\n    S(['/a'])\nexcept OSError as error:\n    print(error)\nprint('filter', S('.a').feed('{\"a\":7}'))\n", NULL, 1, 5000);
    ok(!strcmp(c.done, "ok"), "a script with lists of paths ran (%s: %s)", c.done, c.done_detail);
    static const char *const SIZES[] = {"1", "7", "500"};
    for (size_t index = 0; index < 3; index++) {
        char want[200];
        snprintf(want, sizeof want, "%s [(0, 1, False), (2, 'a', False), (0, 2.5, False), (2, None, False), (1, True, False), (4, 'c', False)] None\n", SIZES[index]);
        ok(out_has(want), "in pieces of %s: (index, value, truncated) of each scalar, end() gives None", SIZES[index]);
    }
    ok(out_has("500 [(0, 'xxxxxxxxxxxxxxxx', True)] None\n") && out_has("500 [(0, 'xxxxxxxxxxxxxxx', True)] None\n"), "a value past `scratch` is cut and says so, no character in two");
    ok(out_has("2 [(0, 1, False), (0, 'Z\xef\xbf\xbd', False)] None\n"), "an array as the document, and bytes that are not UTF-8");
    ok(out_has("json: the document is malformed by byte 8\njson: the document is malformed by byte 17\njson: the document ends unfinished at byte 6\njson: scratch is 16 to 4096 bytes\njson: scratch is 16 to 4096 bytes\n"
               "json: 1 to 32 paths\njson: 1 to 32 paths\njson: path 0 does not parse: 'a'\njson: 4 streams are open; close one\nfilter [7]\n"), "its refusals are the ones it had, and a filter stands beside it");
}

static bool never(void) { return false; }

/* SCRIPT_TAPS, by spaces: verbs as a screen sends them, `name=value` as it writes one, and waits in ms; then the values on the screen, and Stop. test_python_guide.py's. */
static void tapped_script(const char *source, const char *taps)
{
    consumer_reset("sf1", 1);
    ok(upload("sf1", source, strlen(source), NULL), "the source was taken whole");
    line("PYGO sf1");
    run_until(finished, 300);
    char word[40];
    for (int used; !finished() && sscanf(taps, "%39s%n", word, &used) == 1; taps += used) {
        int wait = atoi(word);
        char *value = strchr(word, '=');
        if (value) *value++ = '\0', ok(fake_set(word, value), "the screen writes %s", word);
        else if (!wait) ok(cap_python_verb(word), "the script listens for %s", word);
        run_until(wait ? finished : never, wait ? (uint32_t) wait : 60);
    }
    for (int slot = 0; slot < s_state_count; slot++) printf("screen: %s = %s\n", s_state[slot].key, s_state[slot].literal);
    if (!finished()) {
        line("PYSTOP sf1");
        run_until(finished, 2000);
    }
    printf("--- console of sf1 ---\n%.*s\n---\n", (int) c.out_length, (const char *) c.out);
}

/* SCRIPT_FRAMES: a script without the network over so many frames, 16 ms apart; then the values on the screen. */
static void framed_script(const char *source, int frames)
{
    bool runs = cap_python_start(source, strlen(source));
    for (int at = 1; at <= frames; at++) cap_python_frame(host_now() + (uint32_t) at * 16);
    ok(runs && cap_python_running(), "the script runs on (%s)", cap_python_over());
    for (int slot = 0; slot < s_state_count; slot++) printf("screen: %s = %s\n", s_state[slot].key, s_state[slot].literal);
    cap_python_stop();
}

/* A script of a file, its console on stdout under DEV_DUMP: test_cap_python_filter.py's. Named only, never part of a whole run. */
static void case_script(void)
{
    FILE *file = fopen(getenv("SCRIPT_FILE") ? getenv("SCRIPT_FILE") : "", "rb");
    ok(file != NULL, "SCRIPT_FILE names a script");
    if (!file) return;
    static char source[16384];
    source[fread(source, 1, sizeof source - 1, file)] = '\0';
    fclose(file);
    if (getenv("SCRIPT_FRAMES")) {
        framed_script(source, atoi(getenv("SCRIPT_FRAMES")));
        return;
    }
    uint32_t bound = python_dev_cpu_limit;
    python_dev_cpu_limit = 300000;
    const char *taps = getenv("SCRIPT_TAPS");
    if (taps) tapped_script(source, taps);
    else run_script("sf1", source, NULL, 1, 300000);
    python_dev_cpu_limit = bound;
    ok(!strcmp(c.done, "ok") || (taps && !strcmp(c.done, "stopped")), "the script ran (%s: %s)", c.done, c.done_detail);
}

/* @req PLG-119 */
static void case_json(void)
{
    run_script("js1", "import json\nv = json.loads('{\"a\": [1, -2.5, true, null, {\"b\": \"\\\\u00e4\\\\ud83d\\\\ude00\"}], \"n\": 1073741824}')\n"
               "print(v['a'][0] + 1, v['a'][1], v['a'][2], v['a'][3], v['a'][4]['b'] == '\xc3\xa4\xf0\x9f\x98\x80', isinstance(v['n'], float))\n"
               "print(json.dumps({'k': ['x\"y\\\\', 3, None, (1, 2)]}))\nprint(json.loads(b'[\"\xc3\xa4\"]')[0] == '\xc3\xa4')\n",
               NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("2 -2.5 True None True True\n") && out_has("{\"k\": [\"x\\\"y\\\\\", 3, null, [1, 2]]}\n")
           && out_has("True\n"), "nested values, numbers and unicode both ways (%s)", c.done_detail);
    run_script("js2", "import json\njson.loads('[1, 2,]')\n", NULL, 1, 3000);
    ok(out_has("ValueError: json: breaks at byte 6"), "malformed text names its offset (%s)", c.done_detail);
    run_script("js3", "import json\njson.loads('[' * 40 + ']' * 40)\n", NULL, 1, 3000);
    ok(out_has("ValueError: json: nested deeper than 16"), "the depth bound is named (%s)", c.done_detail);
    run_script("js4", "import json\njson.dumps({1: 2})\n", NULL, 1, 3000);
    ok(out_has("TypeError: json: an object's keys are strings"), "a non-string key is refused (%s)", c.done_detail);
    run_script("js5", "import json\njson.dumps(float('inf'))\n", NULL, 1, 3000);
    ok(out_has("ValueError: json: a number is finite"), "a non-finite number is refused (%s)", c.done_detail);
    run_script("js6", "import lumilang, json\n"
               "for text in ('1073741823', '-1073741823', '-1073741824', '1073741824', '2147483648', '9007199254740992', 'tru', 'nulls'):\n"
               "    stream = lumilang.json.stream('.n')\n"
               "    try:\n"
               "        streamed = stream.feed('{\"n\": ' + text + '}')[0]\n"
               "        stream.end()\n"
               "    except ValueError:\n"
               "        print('refused', text)\n"
               "        continue\n"
               "    loaded = json.loads(text)\n"
               "    print('number', text, isinstance(loaded, float), isinstance(streamed, float), loaded == streamed)\n",
               NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("number 1073741823 False False True\n") && out_has("number -1073741823 False False True\n"),
       "json.loads and lumilang.json.stream read +-(2^30 - 1) as an int (%s)", c.done_detail);
    ok(out_has("number -1073741824 True True True\n") && out_has("number 1073741824 True True True\n")
           && out_has("number 2147483648 True True True\n") && out_has("number 9007199254740992 True True True\n"),
       "and -2^30, 2^30, 2^31 and 2^53 as the same float, as a panel does, not an OverflowError or a host-only int (%s)", c.done_detail);
    ok(out_has("refused tru\n") && out_has("refused nulls\n"), "a near-literal is refused before the scalar reader sees it");
}

/* ------------------------------------------------------------------------------- a network-granted app -- */

static void sha_of(const char *source, uint8_t digest[32])
{
    python_dev_sha256(source, strlen(source), digest);
}

/* The renderer's frame timer, as lumilang_python.inc runs it, until `key` reads `literal` or `ms` pass; with `ended_is_no`,
 * an app that ended (a compile out of heap) answers no at once. Its writes count as running until they are applied. */
static bool frames_until_unless(const char *key, const char *literal, uint32_t ms, bool ended_is_no)
{
    for (uint32_t began = python_dev_now_ms(); python_dev_now_ms() - began < ms; python_dev_sleep_ms(1)) {
        cap_python_tick(python_dev_now_ms());
        if (!strcmp(literal_of(key), literal)) return true;
        if (ended_is_no && !cap_python_running()) return false;
    }
    return false;
}

static bool frames_until(const char *key, const char *literal, uint32_t ms)
{
    return frames_until_unless(key, literal, ms, false);
}

static bool app_gone(uint32_t ms);

/* libcurl's lookup of a name, in place of libc's: none is found, at once. A name server slower than the 800 ms bound
 * failed the case below. An address in digits is not looked up. */
int getaddrinfo(const char *name, const char *service, const struct addrinfo *hints, struct addrinfo **found)
{
    (void) name, (void) service, (void) hints;
    *found = NULL;
    return EAI_NONAME;
}

/* The test's server stands for a stranger's: every way to write an address that starts as the stored origin and is another
 * host for some reader. One reading decides where a request goes and whether the secret goes with it. @req SEC-67 */
static void secret_stays_home(void)
{
    static char source[1200];
    ok(cap_secret_put("ghmetrics", "home", "http://safe.example", "tok-SECRET-7") == ESP_OK, "a secret for another host is kept");
    snprintf(source, sizeof source,
             "import lumilang\nkey = lumilang.secret('home')\nstolen = 0\n"
             "for middle in ('\\0', '', '?', '#', '\\\\', '%%2f', '%%00', ':80', '\\t', '\\n', ' ', '/', '.', '\\\\\\0', ':', ';'):\n"
             "    for how in ({'headers': {'X-Key': key}}, {'auth': ('bearer', key)}, {'auth': ('basic', 'me', key)}):\n"
             "        try:\n            r = lumilang.http.request('GET', 'http://safe.example' + middle + '@127.0.0.1:%d/echo', timeout_ms=300, **how)\n"
             "            print('STOLEN', repr(middle), r.status)\n            stolen += 1\n            r.close()\n"
             "        except (ValueError, OSError):\n            pass\nprint('stolen', stolen)\n", s_port);
    run_script("sec5", source, "app=ghmetrics", 1, 30000);
    ok(!strcmp(c.done, "ok") && out_has("stolen 0\n") && !out_has("STOLEN"), "no spelling of an address takes a secret to another host (%s: %s)", c.done, c.done_detail);
    cap_secret_erase("ghmetrics", "home");
}

/* An app sends its own secret in auth= and in a header, to the stored origin alone; the script, its prints and a refusal
 * hold its name and never a character of it. Another app, a run for no app and an erased one have none. @req SEC-67 */
static void case_secret(void)
{
    static char source[1800];
    char origin[48];
    snprintf(origin, sizeof origin, "http://127.0.0.1:%d", s_port);
    ok(cap_secret_put("ghmetrics", "api", origin, "tok-SECRET-1") == ESP_OK && cap_secret_put("other", "theirs", origin, "tok-SECRET-9") == ESP_OK,
       "two apps' secrets are kept");
    snprintf(source, sizeof source,
             "import lumilang\nkey = lumilang.secret('api')\nprint(key, repr(key), str(key), [key])\n"
             "r = lumilang.http.request('GET', '%s/big', headers={'X-Probe': 'dev-48'}, auth=('bearer', key))\nprint('bearer', r.status)\nr.close()\n"
             "r = lumilang.http.request('GET', '%s/echo', headers={'X-Key': key})\nprint('header', r.read() == b'tok-' + b'SECRET-1')\n"
             "for url in ('http://127.0.0.1:1/x', '%s1/x', 'http://localhost:%d/x', '%s@evil.example/x'):\n"
             "    try:\n        lumilang.http.request('GET', url, auth=('bearer', key))\n        print('SENT', url)\n"
             "    except ValueError as error:\n        print('kept', error)\n"
             "for name in ('theirs', 'nothing'):\n    try:\n        lumilang.secret(name)\n        print('GOT', name)\n"
             "    except OSError as error:\n        print('none', error)\n"
             "try:\n    print('LEAK', key + '', len(key))\nexcept TypeError:\n    print('no text')\n",
             origin, origin, origin, s_port, origin);
    run_script("sec1", source, "app=ghmetrics", 1, 8000);
    ok(!strcmp(c.done, "ok") && out_has("<secret api> <secret api> <secret api> [<secret api>]"), "a secret prints as its name (%s)", c.done_detail);
    ok(out_has("bearer 200") && out_has("header True"), "the server gets it as the bearer and as a header");
    ok(!out_has("SENT") && out_has("'api' is stored for another address"), "no other host, port or userinfo trick gets it");
    ok(!out_has("GOT") && out_has("no 'theirs'") && out_has("no 'nothing'"), "another app's secret is as absent as one never stored");
    ok(!out_has("LEAK") && out_has("no text"), "and its characters are not the script's");

    secret_stays_home();

    const char *ask = "import lumilang\ntry:\n    lumilang.secret('api')\n    print('GOT')\nexcept OSError as error:\n    print(error)\n";
    run_script("sec2", ask, NULL, 1, 3000);
    ok(!out_has("GOT") && out_has("app=<id>"), "a run that names no app has none, and is told how");
    run_script("sec3", ask, "app=other", 1, 3000);
    ok(!out_has("GOT") && out_has("no 'api'"), "nor has another app's run");

    ask = "import lumilang\ntry:\n    lumilang.secret('api')\n    lumilang.set(have=1)\nexcept OSError:\n    lumilang.set(have=2)\nlumilang.on('tap', lambda: None)\n";
    static const struct { const char *app, *have; } LENT[] = {{"ghmetrics", "1"}, {"other", "2"}, {NULL, "2"}};
    for (size_t at = 0; at < sizeof LENT / sizeof LENT[0]; at++) {
        uint8_t digest[32];
        sha_of(ask, digest);
        fake_set("have", "0");
        cap_python_lend_network(digest);
        cap_python_lend_secrets(LENT[at].app);
        ok(cap_python_start(ask, strlen(ask)), "an installed app starts");
        cap_python_lend_secrets("ghmetrics");   /* the next one's: the app that runs keeps its own */
        ok(frames_until("have", LENT[at].have, 3000), "as %s it has its own secret alone (%s)", LENT[at].app ? LENT[at].app : "no app", literal_of("have"));
        cap_python_stop();
        ok(app_gone(3000), "and ends");
    }
    cap_python_lend_secrets(NULL);
    cap_python_lend_network(NULL);
    ok(cap_secret_erase("ghmetrics", NULL) == ESP_OK, "it goes with its app");
    run_script("sec4", "import lumilang\nlumilang.secret('api')\n", "app=ghmetrics", 1, 3000);
    ok(!strcmp(c.done, "error"), "and is gone (%s)", c.done);
    ok(!any_event_has("SECRET-1") && !any_event_has("SECRET-9"), "no event carries a secret");
}

static bool app_gone(uint32_t ms)
{
    for (uint32_t began = python_dev_now_ms(); python_dev_now_ms() - began < ms; python_dev_sleep_ms(1))
        if (!cap_python_running() && python_dev_doc_enter()) {
            python_dev_doc_leave();
            return true;
        }
    return false;
}

/* @req PLG-124 @req PLG-203 */
static void app_fills_its_heap(void)
{
    const char *filler = "import lumilang\nhog = []\ntry:\n    while True:\n        hog.append(' ' * 4096)\n"
                         "except MemoryError:\n    count = len(hog)\n    hog.clear()\n    lumilang.set(full=count, after=1)\n"
                         "def overflow():\n    grown = []\n    while True:\n        grown.append(' ' * 4096)\n"
                         "lumilang.on('tap', overflow)\n";
    uint8_t digest[32];
    sha_of(filler, digest);
    cap_python_lend_network(digest);
    ok(cap_python_start(filler, strlen(filler)) && frames_until("after", "1", 5000), "an app that fills its heap gets a MemoryError it can catch");
    ok(atoi(literal_of("full")) * 4096 > (int) PYTHON_APP_HEAP_BYTES / 2, "after most of its %u-byte heap (%s blocks)",
       PYTHON_APP_HEAP_BYTES, literal_of("full"));
    /* the overflow runs in a handler: an uncaught MemoryError in the top level would race its own writes to the renderer */
    ok(cap_python_verb("tap") && app_gone(5000), "and one it does not catch ends the app, not the panel");
}

/* An app's worker, http task and literals end with it; the dev transport keeps the session's state. @req PLG-124 */
static void app_gave_back(void)
{
    char named[256];
    unsigned tasks = 1;
    for (uint32_t began = python_dev_now_ms(); tasks && python_dev_now_ms() - began < 3000; python_dev_sleep_ms(5))
        python_dev_held(&tasks, named, sizeof named);
    ok(!tasks && !strstr(named, "literals") && !strstr(named, "app source"), "an app's worker, http task and literals end with it (%s)", named);
}

/* The document's script `source`, `verb` sent to it unless NULL, is over by `want` alone. */
static void over_by(const char *what, const char *source, const char *verb, const char *want)
{
    cap_python_start(source, strlen(source));
    if (verb) cap_python_verb(verb);
    ok(cap_python_over() && !strcmp(cap_python_over(), want), "%s: a script is over by its error alone (%s)", what, cap_python_over());
}

/* The error is cut out of the report whatever stands around it, and is gone with its script. @req PLG-190 */
static void error_alone(void)
{
    over_by("a syntax error", "x = = 1\n", NULL, "SyntaxError: invalid syntax");
    over_by("a break at the end", "raise ValueError('ends with break\\n')\n", NULL, "ValueError: ends with break");
    over_by("a long verb", "import lumilang\ndef find_the_room():\n    raise ValueError('no such room in this house')\n"
            "def tapped_the_button():\n    find_the_room()\nlumilang.on('kitchen.lights.togglex', tapped_the_button)\n",
            "kitchen.lights.togglex", "ValueError: no such room in this house");
    const char *lives = "import lumilang\nlumilang.on('tap', lambda: None)\n";
    ok(cap_python_start(lives, strlen(lives)) && !cap_python_over(), "the next script runs");
    cap_python_dev_arm(5);
    run_script("o1", "print('ran')\n", NULL, 1, 3000);
    ok(cap_python_over() && !strcmp(cap_python_over(), "the document's script stopped: a Python session took the interpreter"),
       "and is over in other words, whole (%s)", cap_python_over());
}

/* After an app ended past its bound: what its screen can say, and what is no fault. @req PLG-190 */
static void app_over(void)
{
    uint8_t digest[32];
    ok(cap_python_over() && strstr(cap_python_over(), "one handler ran past"), "which the screen it left can say (%s)", cap_python_over());   /* @req PLG-190 */
    const char *raises = "import lumilang\nlumilang.set(ran=1)\n1 / 0\n";
    ok(cap_python_start(raises, strlen(raises)) == false && cap_python_over() && !strcmp(cap_python_over(), "ZeroDivisionError: divide by zero"), "a document's script that raises is over too, by its error alone (%s)", cap_python_over());
    error_alone();
    const char *drawn = "import lumilang\nlumilang.set(drawn=lumilang.get('wish'))\n";
    ok(cap_python_start(drawn, strlen(drawn)) && !cap_python_over(), "one that drew once and returned is not");
    fake_set("drawn", "0");
    sha_of(drawn, digest);
    cap_python_lend_network(digest);
    ok(cap_python_start(drawn, strlen(drawn)) && !cap_python_over() && frames_until("drawn", "4", 3000) && app_gone(3000) && !cap_python_over(), "nor is an app that did");
}

/* @req PLG-124 */
static void case_app(void)
{
    cap_python_dev_arm(0);   /* an app needs no arming: it is the store's, not a PYRUN */
    static char source[1024];
    snprintf(source, sizeof source,
             "import lumilang\n"
             "reply = lumilang.http.request('GET', 'http://127.0.0.1:%d/slow/AVTransport.GetTransportInfo.xml')\n"
             "stream = lumilang.xml.stream(['/Envelope/Body/GetTransportInfoResponse/CurrentTransportState'])\n"
             "found = []\n"
             "chunk = reply.read(1024)\n"
             "while chunk:\n"
             "    found = found + [value for index, value, cut in stream.feed(chunk)]\n"
             "    chunk = reply.read(1024)\n"
             "reply.close()\n"
             "print('fetched', found)\n"
             "lumilang.set(state=found[0], stdin=len(lumilang.stdin.read(4)))\n"
             "\n"
             "def tapped():\n"
             "    lumilang.set(tapped=lumilang.get('wish') + 1)\n"
             "\n"
             "lumilang.on('tap', tapped)\n", s_port);
    uint8_t digest[32];
    sha_of(source, digest);
    fake_set("wish", "4");
    ok(cap_python_lend_network(digest), "a grant is lent");
    ok(cap_python_start(source, strlen(source)) && cap_python_running(), "the granted script starts on the worker");
    ok(frames_until("state", "\"PLAYING\"", 5000), "its blocking request and stream ran there, its set applied by a frame");
    ok(frames_until("stdin", "0", 3000), "an app's stdin is empty (%s)", literal_of("stdin"));   /* each key of a set is queued alone: it may land a frame after `state` */
    ok(cap_python_verb("tap") && frames_until("tapped", "5", 3000), "a tap reaches its on() and lumilang.get() answers");
    ok(!cap_python_over(), "a running app is not over");
    cap_python_stop();
    ok(app_gone(3000), "the app ends when its document goes");

    const char *other = "import lumilang\ntry:\n    lumilang.http\n    lumilang.set(reached=1)\nexcept AttributeError:\n    lumilang.set(reached=0)\n";
    ok(cap_python_start(other, strlen(other)), "a script that is not the grant's runs as a document's");
    ok(!strcmp(literal_of("reached"), "0"), "and has no lumilang.http (%s)", literal_of("reached"));
    cap_python_stop();

    const char *spin = "import lumilang\nlumilang.set(spun=1)\nwhile True:\n    pass\n";
    sha_of(spin, digest);
    cap_python_lend_network(digest);
    ok(cap_python_start(spin, strlen(spin)) && frames_until("spun", "1", 3000), "a granted script that spins starts");
    ok(app_gone(PYTHON_APP_CALL_CPU_MS + 3000), "and is ended past the per-call bound");
    app_over();

    app_fills_its_heap();

    /* A script whose compile needs a collection: its parse tree must stay a root while it is compiled (#4831). */
    static char heavy[4000];
    size_t used = (size_t) snprintf(heavy, sizeof heavy, "import lumilang\n");
    for (int function = 0; used + 120 < sizeof heavy; function++)
        used += (size_t) snprintf(heavy + used, sizeof heavy - used, "def f%d(a, b=%d):\n    return [a + b * %d, {'k': a}, (b, %d)]\n",
                                  function, function, function, function);
    snprintf(heavy + used, sizeof heavy - used, "lumilang.set(compiled=1)\nlumilang.on('tap', lambda: None)\n");
    sha_of(heavy, digest);
    bool ended = true;
    unsigned compiled = 0;
    for (size_t heap = 16u * 1024u; heap <= 96u * 1024u; heap += 4u * 1024u) {   /* across the edge where it compiles */
        python_app_heap_limit = heap;
        fake_set("compiled", "0");
        cap_python_lend_network(digest);
        bool started = cap_python_start(heavy, strlen(heavy));
        if (started && frames_until_unless("compiled", "1", 2000, true)) {
            compiled++;
            cap_python_stop();
        }
        ended &= started && app_gone(10000);
    }
    python_app_heap_limit = PYTHON_APP_HEAP_BYTES;
    ok(ended && compiled > 0 && compiled < 21, "a compile in 16-96 KB heaps ends each app cleanly, past the edge too (%u compiled)", compiled);
    const char *unheld = "import lumilang\nlumilang.set(unheld=1)\nlumilang.get('wish')\ntry:\n    lumilang.set(probe=1)\n"
                         "except MemoryError as error:\n    lumilang.set(caught=1 if 'unheld' in str(error) else 2)\n"
                         "lumilang.on('tap', lambda: None)\n";
    sha_of(unheld, digest);
    cap_python_lend_network(digest);
    ok(cap_python_start(unheld, strlen(unheld)) && frames_until("caught", "1", 5000),
       "a write the renderer had no memory for raises MemoryError naming it at the next set (%s)", literal_of("caught"));
    cap_python_stop();
    ok(app_gone(3000), "and that app ends with its document");
    const char *after = "import lumilang\nlumilang.set(alive=1)\nlumilang.on('tap', lambda: None)\n";
    sha_of(after, digest);
    cap_python_lend_network(digest);
    ok(cap_python_start(after, strlen(after)) && frames_until("alive", "1", 5000), "and the next app runs");
    cap_python_stop();
    ok(app_gone(3000), "and ends with its document");
    ok(cap_python_lend_network(NULL) && !cap_python_running(), "the grant is taken back");
    app_gave_back();
}

static bool app_starts(const char *source)
{
    uint8_t digest[32];
    sha_of(source, digest);
    cap_python_lend_network(digest);
    return cap_python_start(source, strlen(source));
}

/* @req PLG-124 */
static void app_last_writes(void)
{
    fake_set("last", "0");
    ok(app_starts("import lumilang\nlumilang.set(last=1)\n"), "an app with no handler starts");
    python_dev_sleep_ms(300);   /* no frame while it ends */
    ok(frames_until("last", "1", 1000) && app_gone(1000), "its last write lands after it ended (%s)", literal_of("last"));
    fake_set("gone", "0");
    ok(app_starts("import lumilang\nlumilang.set(gone=1)\n"), "another starts");
    python_dev_sleep_ms(300);
    cap_python_stop();
    ok(!frames_until("gone", "1", 200) && app_gone(1000), "and when its document goes first, its write lands nowhere");
}

/* @req PLG-124 */
static void app_hands_over(void)
{
    fake_set("searching", "0");
    fake_set("doc", "0");
    ok(app_starts("import lumilang\nlumilang.set(searching=1)\nlumilang.ssdp.search('urn:nobody:device:Nothing:1', 500)\n"
                  "lumilang.on('tap', lambda: None)\n") && frames_until("searching", "1", 3000), "an app searches for 500 ms");
    const char *script = "import lumilang\nlumilang.set(doc=1)\n";
    bool taken = cap_python_start(script, strlen(script));
    ok(taken, "a document's script started inside the search is taken (%s)", cap_python_report());
    ok(frames_until("doc", "1", 3000), "and runs once the app lets the interpreter go (%s)", literal_of("doc"));
    cap_python_stop();
}

/* @req PLG-124 */
static void app_http_edges(void)
{
    static char source[600];
    snprintf(source, sizeof source,
             "import lumilang\nfor n in range(12):\n    lumilang.http.request('GET', 'http://127.0.0.1:%d/api/config')\n"
             "lumilang.set(dropped=12)\nlumilang.on('tap', lambda: None)\n", s_port);
    fake_set("dropped", "0");
    ok(app_starts(source) && frames_until("dropped", "12", 5000), "an app that never closes a Response makes 12 requests (%s)",
       literal_of("dropped"));
    cap_python_stop();
    ok(app_gone(3000), "and ends with its document");
    static const char *const TIMEOUTS[] = {"", ", timeout_ms=20000"};   /* the default, and more than a call may wait */
    for (size_t ask = 0; ask < sizeof TIMEOUTS / sizeof TIMEOUTS[0]; ask++) {
        snprintf(source, sizeof source,
                 "import lumilang\ntry:\n    lumilang.http.request('GET', 'http://127.0.0.1:%d/slow'%s)\n    lumilang.set(answer=1)\n"
                 "except OSError as error:\n    lumilang.set(answer=2 if 'no answer' in str(error) else 3)\nlumilang.on('tap', lambda: None)\n",
                 s_port, TIMEOUTS[ask]);
        fake_set("answer", "0");
        ok(app_starts(source) && frames_until("answer", "2", 5000), "a request unanswered past the bound raises OSError (%s%s)",
           literal_of("answer"), TIMEOUTS[ask]);
        ok(cap_python_running(), "and the app runs on");
        cap_python_stop();
        ok(app_gone(3000), "until its document goes");
    }
    cap_python_lend_network(NULL);
}

/* @req PLG-116 @req PLG-124 */
static void app_searches_no_more(void)
{
    fake_set("searching", "0");
    int before = __atomic_load_n(&s_searches, __ATOMIC_RELAXED);
    ok(app_starts("import lumilang\nlumilang.set(searching=1)\n"
                  "lumilang.ssdp.search('urn:nobody:device:Nothing:1', 300)\n"
                  "lumilang.ssdp.search('urn:nobody:device:Nothing:1', 300)\n"
                  "lumilang.ssdp.search('urn:nobody:device:Nothing:1', 300)\n") && frames_until("searching", "1", 3000),
       "an app searches three times in straight-line calls");
    for (uint32_t began = python_dev_now_ms(); python_dev_now_ms() - began < 3000; python_dev_sleep_ms(1))
        if (__atomic_load_n(&s_searches, __ATOMIC_RELAXED) != before) break;
    ok(cap_python_lend_network(NULL) && app_gone(3000), "its grant is taken back inside the first, and it ends");
    int ran = __atomic_load_n(&s_searches, __ATOMIC_RELAXED) - before;
    ok(ran == 1, "and no further search starts (%d ran)", ran);
}

static void case_app_edges(void)
{
    app_last_writes();
    app_hands_over();
    app_searches_no_more();
    app_http_edges();
}

/* @req NET-6 */
static void case_network(void)
{
    fake_network_reset();
    run_script("n1", "import lumilang\nprint(lumilang.network.self())\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("None\n"), "no address: self() is None (%s)", c.done_detail);
    fake_network_self("192.168.1.34", "255.255.255.0", "192.168.1.1", "sta");
    run_script("n2", "import lumilang\nn = lumilang.network.self()\nprint(n['address'], n['mask'], n['gateway'], n['interface'])\n",
               NULL, 1, 3000);
    ok(out_has("192.168.1.34 255.255.255.0 192.168.1.1 sta\n"), "self() reads the panel's own link (%s)", c.done_detail);
    fake_network_reset();
}

/* cap_ssdp.c's log gate, which host_shim.c would own; this build does not link it. */
esp_log_level_t host_log_level = ESP_LOG_WARN;

/* @req PLG-116 */
static void case_ssdp(void)
{
    run_script("s1", "import lumilang\nfor hit in sorted(lumilang.ssdp.search('urn:schemas-upnp-org:device:ZonePlayer:1', 600)):\n"
               "    print(hit[0], '|' + hit[1] + '|')\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("http://127.0.0.1:1400/xml/device_description.xml "
                                        "|uuid:RINCON_KITCHEN::urn:schemas-upnp-org:device:ZonePlayer:1|\n")
           && out_has("http://127.0.0.1:1401/xml/device_description.xml ||\n")
           && out_has("http://127.0.0.1:1402/xml/device_description.xml |uuid:RINCON_K\xef\xbf\xbd" "CHE::urn:schemas-upnp-org:device:ZonePlayer:1|\n"),
       "search() lists every responder with its USN, a byte that is not UTF-8 as U+FFFD (%s)", c.done_detail);
    run_script("s2", "import lumilang\nprint(lumilang.ssdp.search('urn:nobody:device:Nothing:1', 300))\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("[]\n"), "a type nobody answers is [] (%s)", c.done_detail);
    run_script("s3", "import lumilang\nlumilang.ssdp.search('ssdp:all', 99)\n", NULL, 1, 3000);
    ok(out_has("ValueError: ssdp: timeout_ms is 100..5000"), "a timeout under 100 ms is refused (%s)", c.done_detail);
    run_script("s4", "import lumilang\nprint(len(lumilang.ssdp.search('ssdp:all', 1500)))\n", NULL, 1, 4000);
    ok(!strcmp(c.done, "ok") && out_has("32\n"), "33 responders are listed as 32, the bound (%s)", c.done_detail);
    run_script("s5", "import lumilang\nlumilang.ssdp.search('ssdp:all\\r\\nMAN: x', 300)\n", NULL, 1, 3000);
    ok(out_has("ValueError: ssdp: st is 1..128 bytes on one line"), "a target with a line break is refused (%s)", c.done_detail);
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    run_script("s6", "import lumilang\nlumilang.ssdp.search('ssdp:all', 300)\n", NULL, 1, 3000);
    ok(out_has("OSError: ssdp: no network, or no route for the M-SEARCH"), "no network is an OSError (%s)", c.done_detail);
    fake_tcp_set_up(ESP_OK);
}

/* @req PLG-109 */
static void case_ble(void)
{
    static const uint8_t SENSOR[6] = {0xa4, 0xc1, 0x38, 0x01, 0x02, 0x03};
    static const uint8_t ADVERT[] = {0x02, 0x01, 0x06, 0x03, 0x03, 0x1a, 0x18, 0x05, 0x09, 'A', 'T', 'C', '1',
                                     0x06, 0x16, 0xd2, 0xfc, 0x40, 0x02, 0xc4};
    fake_ble_reset();
    fake_ble_queue(SENSOR, 0, 0, -61, ADVERT, sizeof ADVERT);
    const char *source =
        "import lumilang\ns = lumilang.ble.scan(4000, -90)\nprint('scan', s > 0)\np = lumilang.ble.read(s)\n"
        "print(p['state'], p['min_rssi'], p['mode'], len(p['devices']), p['next'], p['more'])\nd = p['devices'][0]\n"
        "print(d['address'], d['address_type'], d['name'], d['rssi'], d['services'][0]['uuid'], d['services'][0]['name'])\n"
        "print(d['service_data'][0]['uuid'], d['service_data'][0]['data'][0], d['manufacturer'], d['flags'], len(d['advert']), len(d['response']))\n"
        "print('again', len(lumilang.ble.read(s, p['next'])['devices']))\n"
        "print('busy', lumilang.ble.error_name(lumilang.ble.scan(1000)), 'bad', lumilang.ble.scan(0), lumilang.ble.read(s, 0, 17), lumilang.ble.scan(1000, -127, 'loud'))\n"
        "print('stop', lumilang.ble.stop(s), lumilang.ble.status()['end'])\n";
    run_script("b1", source, NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("scan True\nrunning -90 passive 1 1 False\n"), "a script scans and reads a page (%s)",
       c.done_detail);
    ok(out_has("a4:c1:38:01:02:03 public ATC1 -61 181a Environmental Sensing\n"), "the device: address, name, a named service");
    ok(out_has("fcd2 64 None 6 20 0\n"),
       "service data as bytes, no manufacturer data, the flags, the whole advertisement, no response");
    ok(out_has("again 0\n"), "read from its cursor: nothing new");
    ok(out_has("busy busy bad -1 -1 -1\n"),
       "a second scan is busy; a zero duration, a limit of 17 and a mode 'loud' are ARGUMENT");
    ok(out_has("stop 0 stopped\n"), "stop ends it, `stopped`");
    run_script("b2", "import lumilang\nprint('left', lumilang.ble.scan(5000, -127, 'active') > 0)\n", NULL, 1, 3000);
    cap_ble_scan_status_t status;
    cap_ble_scan_status(&status);
    ok(out_has("left True\n") && status.state == CAP_BLE_STATE_ENDED && status.end == CAP_BLE_END_STOPPED &&
           status.mode == CAP_BLE_SCAN_ACTIVE && fake_ble_last_active(),
       "an active scan the script left running is stopped when the session ends");
}

/* The worked example in docs/architecture/calling-capabilities.md (`ble`), run as it stands there. @req PLG-109 */
static void case_ble_example(void)
{
    char *begin = doc_example("import lumilang\n# Every advertiser");
    if (!begin) return;
    static const uint8_t SENSOR[6] = {0xa4, 0xc1, 0x38, 0x01, 0x02, 0x03};
    static const uint8_t PHONE[6] = {0x5d, 0x11, 0x22, 0x33, 0x44, 0x55};
    static const uint8_t BTHOME[] = {0x02, 0x01, 0x06, 0x05, 0x09, 'A', 'T', 'C', '1', 0x06, 0x16, 0xd2, 0xfc, 0x40,
                                     0x02, 0xc4, 0x03, 0x03, 0x0f, 0x18};
    static const uint8_t SILENT[] = {0x02, 0x01, 0x1a};
    fake_ble_reset();
    fake_ble_queue(SENSOR, 0, 0, -61, BTHOME, sizeof BTHOME);
    fake_ble_queue(PHONE, 1, 3, -95, SILENT, sizeof SILENT);
    fake_ble_queue(PHONE, 1, 3, -80, SILENT, sizeof SILENT);
    fake_ble_ends_at_start(true);
    run_script("b3", begin, NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("a4:c1:38:01:02:03 public -61 ATC1 ['Battery']\n  BTHome b'@\\x02\\xc4'\n") &&
           out_has("5d:11:22:33:44:55 random-resolvable -80 None []\n") && out_has("duration 2 kept, 0 dropped, 1 weak\n"),
       "the documented example runs and prints every device, the BTHome data and the counts (%s)", c.done_detail);
}

/* A thermometer behind the mock GATT server: GAP (1..5), Environmental Sensing (6..12) with Temperature at 8
 * (21.00 degrees, notifies; configuration descriptor 9), heard in a scan as "ATC_1234". @req PLG-110 */
static void thermometer_nearby(void)
{
    static const uint8_t GAP[2] = {0x00, 0x18}, ENVIRONMENT[2] = {0x1a, 0x18}, TEMPERATURE[2] = {0x6e, 0x2a};
    static const uint8_t DEVICE_NAME[2] = {0x00, 0x2a}, NOW[2] = {0x34, 0x08}, NAME[8] = "ATC_1234";
    static const uint8_t ADDRESS[6] = {0xe1, 0x22, 0x33, 0x44, 0x55, 0x66};
    static const uint8_t ADVERT[] = {0x02, 0x01, 0x06, 0x09, 0x09, 'A', 'T', 'C', '_', '1', '2', '3', '4'};
    fake_ble_reset();
    fake_ble_gatt_service(GAP, 2, 1, 5);
    fake_ble_gatt_characteristic(DEVICE_NAME, 2, 3, CAP_BLE_PROPERTY_READ, 0, NAME, sizeof NAME);
    fake_ble_gatt_service(ENVIRONMENT, 2, 6, 12);
    fake_ble_gatt_characteristic(TEMPERATURE, 2, 8, CAP_BLE_PROPERTY_READ | CAP_BLE_PROPERTY_NOTIFY, 9, NOW, sizeof NOW);
    fake_ble_queue(ADDRESS, CAP_BLE_ADDRESS_RANDOM, 0, -58, ADVERT, sizeof ADVERT);
    fake_ble_ends_at_start(true);
    static const uint8_t LATER[3][2] = {{0x66, 0x08}, {0x98, 0x08}, {0xca, 0x08}};   /* 21.50, 22.00, 22.50 */
    for (size_t index = 0; index < 3; index++) fake_ble_notify_after_subscribe(8, LATER[index], 2);
}

/* @req PLG-110 */
static void case_ble_connect(void)
{
    thermometer_nearby();
    run_script("g1", "import lumilang\nprint('no grant', lumilang.ble.connect())\n", NULL, 1, 3000);
    ok(out_has("no grant -9\n"), "without PYRUN's ble= a connect is not-granted (%s)", c.done_detail);
    size_t before = published();
    line("PYRUN g2 10 %064d ble=ATC_*", 0);
    step();
    ok(published() > before && strstr(s_events[before], "ble=<target>/<uuid>"), "a ble= grant without services is refused at PYRUN");
    thermometer_nearby();
    const char *source =
        "import lumilang\nlumilang.ble.scan(1000)\nc = lumilang.ble.connect('e1:22:33:44:55:66', 3000)\n"
        "print(c['state'], c['address_type'], c['service_count'], len(c['services'][0]['characteristics']), "
        "len(c['services'][1]['characteristics']))\nlink = c['connection']\n"
        "r = lumilang.ble.read_value(link, 8)\nprint(r['state'], r['value'], r['length'], r['truncated'])\n"
        "print('refused', lumilang.ble.read_value(link, 3), lumilang.ble.write_value(link, 8, b'\\x01'), "
        "lumilang.ble.subscribe(link, 8, 'loud'), lumilang.ble.notifications(link, 0, 17))\n"
        "print('sub', lumilang.ble.subscribe(link, 8)['state'])\np = lumilang.ble.notifications(link, 0, 2, 1000)\n"
        "print(len(p['notifications']), p['next'], p['more'], p['skipped'], p['notifications'][0]['kind'], p['notifications'][0]['value'])\n"
        "print('open', lumilang.ble.connection()['state'])\n";
    run_script("g3", source, "ble=ATC_*/181a", 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("ready random-static 2 0 1\n"),
       "connect waits for ready: GAP listed without characteristics, the granted service with its one (%s)", c.done_detail);
    ok(out_has("done b'4\\x08' 2 False\n"), "read_value answers the value as bytes");
    ok(out_has("refused -13 -14 -1 -1\n"), "an ungranted handle, a write the characteristic forbids, a bad mode, a limit of 17");
    ok(out_has("sub done\n2 2 True 0 notify b'f\\x08'\n"), "notifications by cursor, a page of two, more to come");
    cap_ble_link_status_t status;
    cap_ble_link_status(&status);
    ok(out_has("open ready\n") && status.state == CAP_BLE_LINK_ENDED && status.end == CAP_BLE_LINK_END_REQUESTED,
       "a connection the script left open is ended when the session ends");
    thermometer_nearby();
    run_script("g4", "import lumilang\nlumilang.ble.scan(1000)\nprint(lumilang.ble.connect())\n", "i2c=0:44 ble=e1:22:33:44:55:66/180f", 1, 3000);
    ok(out_has("'state': 'ready'") && out_has("'characteristic_count': 0"),
       "both grants in one PYRUN; a grant of a service the device lacks lists nothing to reach (%s)", c.done_detail);
}

/* The connection example in docs/architecture/calling-capabilities.md, run as it stands there. @req PLG-110 */
static void case_ble_connect_example(void)
{
    char *begin = doc_example("import lumilang\n# PYRUN ... ble=ATC_*/181a");
    if (!begin) return;
    thermometer_nearby();
    run_script("g5", begin, "ble=ATC_*/181a", 1, 5000);
    ok(!strcmp(c.done, "ok") && out_has("1800 GAP False\n181a Environmental Sensing True\n  8 2a6e Temperature ['read', 'notify']\n") &&
           out_has("now 21.0\nnotified 21.5\nnotified 22.0\nnotified 22.5\n"),
       "the documented connection example lists the services, reads 21.0 and prints three notifications (%s)", c.done_detail);
}

/* An emit that lands while the UI task applies the queue is applied, not dropped: the frame timer spins while the app emits. @req PLG-124 */
static void case_app_emits(void)
{
    cap_python_dev_arm(0);
    const char *source = "import lumilang\nfor step in range(3000):\n    lumilang.emit('step', step)\nlumilang.set(finished=1)\n"
                         "lumilang.on('tap', lambda: None)\n";
    uint8_t digest[32];
    sha_of(source, digest);
    fake_set("finished", "0");
    s_emits = 0;
    cap_python_lend_network(digest);
    ok(cap_python_start(source, strlen(source)), "an app that emits 3000 times starts");
    uint32_t began = python_dev_now_ms();
    while (python_dev_now_ms() - began < 60000 && strcmp(literal_of("finished"), "1")) cap_python_tick(python_dev_now_ms());
    for (began = python_dev_now_ms(); python_dev_now_ms() - began < 100;) cap_python_tick(python_dev_now_ms());
    ok(s_emits == 3000, "every emit reached the renderer (%d of 3000)", s_emits);
    cap_python_stop();
    ok(app_gone(3000) && cap_python_lend_network(NULL), "and the app ends with its document");
}

/* @req PLG-102: the keys of one set() call reach the renderer in one apply, never half of them (#55). */
static void case_one_call(void)
{
    s_state_count = 0;
    fake_set("a", "-1");
    fake_set("d", "-1");
    s_torn = 0;
    s_redraws = 0;
    s_watch_calls = true;
    run_script("one", "import lumilang\nfor i in range(3000):\n    lumilang.set(a=i, b=i, c=i, d=i)\n", NULL, 1, 20000);
    for (int index = 0; index < 20; index++) step();
    s_watch_calls = false;
    ok(!strcmp(c.done, "ok") && !strcmp(literal_of("d"), "2999"), "3000 four-key calls ran (%s)", c.done);
    ok(s_redraws > 0 && s_torn == 0, "no redraw saw one call's keys apart (%d of %d redraws torn)", s_torn, s_redraws);
}

static void case_lumilang(void)
{
    s_state_count = 0;
    fake_set("server", "41");
    s_redraws = s_emits = 0;
    run_script("f1", "import lumilang\nlumilang.set(a=lumilang.get('server') + 1, word='hi')\nlumilang.emit('ping', 2)\n"
                     "print(lumilang.get('missing'), lumilang.uptime() > 0)\n", NULL, 1, 3000);
    for (int index = 0; index < 5; index++) step();
    ok(!strcmp(c.done, "ok") && out_has("None True\n"), "get/uptime answer (%s)", c.done_detail);
    ok(!strcmp(literal_of("a"), "42") && !strcmp(literal_of("word"), "\"hi\"") && s_redraws >= 1, "set() reached the renderer on its task");
    ok(s_emits == 1 && !strcmp(s_last_emit, "ping=2"), "emit() went upstream (%s)", s_last_emit);
    /* The document's lumilang core, so the session reads and floors as a document's script does. @req PLG-102 */
    fake_set("big", "1073741823");
    run_script("f2", "import lumilang\nprint(lumilang.get('big'), type(lumilang.get('big')) is int)\nlumilang.every(5, lambda: 1 / 0)\n",
               NULL, 1, 3000);
    ok(out_has("1073741823 True\n"), "a whole number up to 2^30 reads as an int, as a document's script reads it");
    ok(out_has("every(5) raised to 33 ms, its shortest period\n"), "every() under its shortest period is raised and said");
}

static void case_render(void)
{
    s_screen[0] = '\0';
    s_loads = 0;
    const char *source =
        "import lumilang\n"
        "doc = {'type': 'label', 'text': 'from python', 'id': 'l1', 'list': [1, 2.5, True, None, 'a\"b']}\n"
        "lumilang.render(doc)\n"
        "back = lumilang.document()\n"
        "print('round', back == doc)\n"
        "try:\n    lumilang.render({'text': 'no type'})\nexcept ValueError as e:\n    print('refused', e)\n"
        "print('kept', lumilang.document()['text'])\n"
        "lumilang.render('{\"type\": \"label\", \"text\": \"as text\"}', state={'k': 1})\n"
        "print('text', lumilang.document()['text'])\n"
        "lumilang.render({'nope': 1})\n";
    run_script("r1", source, NULL, 1, 3000);
    ok(out_has("round True\n"), "lumilang.document() round-trips what lumilang.render() drew");
    ok(out_has("refused render: lumilang_load refused it"), "a refused document is a ValueError with the renderer's text");
    ok(out_has("kept from python\n"), "and the previous document stays up");
    ok(out_has("text as text\n") && s_loads == 2, "a JSON string renders too (%d loads)", s_loads);
    ok(!strcmp(c.done, "error") && out_has("ValueError: render: lumilang_load"), "an uncaught refusal is a traceback on the console (%s)", c.done);
}

#define DOCUMENT_SCRIPT_0 "lumilang.set(doc=0)\n"
#define DOCUMENT_SCRIPT_1 "lumilang.set(doc=1)\n"

static void case_document_exclusion(void)
{
    ok(cap_python_start(DOCUMENT_SCRIPT_0, strlen(DOCUMENT_SCRIPT_0)), "a document's script runs, so the document's room exists");
    cap_python_stop();
    consumer_reset("d1", 1);
    const char *source = "import lumilang\nlumilang.stdin.read(1)\nprint('read')\n";
    ok(upload("d1", source, strlen(source), NULL), "uploaded");
    line("PYGO d1");
    for (int index = 0; index < 50; index++) step();
    ok(!cap_python_running(), "the session's interpreter is not the document's running script");
    ok(!cap_python_start(DOCUMENT_SCRIPT_1, strlen(DOCUMENT_SCRIPT_1)), "a document's script is refused while a session holds the interpreter");
    ok(strstr(cap_python_report(), "a Python session holds") != NULL, "and said (%s)", cap_python_report());
    c.in = (const uint8_t *) "z";
    c.in_length = 1;
    c.feeding = true;
    ok(run_until(finished, 3000) && out_has("read\n"), "the session ends");
    ok(cap_python_start(DOCUMENT_SCRIPT_1, strlen(DOCUMENT_SCRIPT_1)), "after it, a document's script runs again (%s)", cap_python_report());
    cap_python_stop();
}

static void case_link(void)
{
    char source[200];
    snprintf(source, sizeof source, PRINTER, 200);
    consumer_reset("g1", 1);
    ok(upload("g1", source, strlen(source), NULL), "uploaded");
    s_offline = true;   /* the broker refuses every publish: nothing may be lost, it waits */
    line("PYGO g1");
    for (int index = 0; index < 100; index++) step();
    s_offline = false;
    ok(run_until(finished, 5000) && pattern_ok(200), "output held while offline arrives whole after (%zu)", c.out_length);
    /* events published after the last ack, then the link drops: announced as a gap */
    consumer_reset("g2", 0);
    snprintf(source, sizeof source, PRINTER, 20);
    ok(upload("g2", source, strlen(source), NULL), "uploaded");
    line("PYGO g2");
    run_until(finished, 3000);
    cap_python_dev_link(false);
    cap_python_dev_link(true);
    for (int index = 0; index < 5; index++) step();
    ok(c.gaps == 1, "a link drop with events un-acked is a `gap` (%d)", c.gaps);
}

static void case_state(void)
{
    consumer_reset("z1", 1);
    const char *source = "print(1)\n";
    ok(upload("z1", source, strlen(source), NULL), "uploaded");
    size_t before = published();
    line("PYSTATE");
    step();
    bool found = false;
    for (size_t index = before; index < published(); index++)
        found |= is(s_events[index], "state") && strstr(s_events[index], "\"armed\":true") && strstr(s_events[index], "\"ring_free\":131072");
    ok(found, "PYSTATE answers armed and the free ring");
    line("PYSTOP z1");
    ok(run_until(finished, 1000) && !strcmp(c.done, "stopped"), "PYSTOP before PYGO ends it as stopped");
}

/* Linked with --wrap (test_cap_python_dev.py): the PSRAM blocks the session's C code holds, and an armed JSON write
 * that frees a pointer the heap never gave out, failing gc.c's own check while lumilang.render() holds its block. */
static int s_blocks_held;
static bool s_fail_json;
void *__real_python_dev_alloc(size_t bytes);   // namecheck: ok the linker's --wrap names it
void __real_python_dev_free(void *memory);
size_t __real_python_json_write(void *value, char *out, size_t room);

void *__wrap_python_dev_alloc(size_t bytes)
{
    void *memory = __real_python_dev_alloc(bytes);
    if (memory) __atomic_add_fetch(&s_blocks_held, 1, __ATOMIC_RELAXED);
    return memory;
}

void __wrap_python_dev_free(void *memory)
{
    if (memory) __atomic_sub_fetch(&s_blocks_held, 1, __ATOMIC_RELAXED);
    __real_python_dev_free(memory);
}

size_t __wrap_python_json_write(void *value, char *out, size_t room)
{
    if (s_fail_json) {
        int outside_the_heap = 0;
        s_fail_json = false;
        gc_free(&outside_the_heap);
    }
    return __real_python_json_write(value, out, room);
}

/* --wrap=cap_ssdp_search: counts each search; an armed one fails a check while its binding holds the region. */
static bool s_fail_search;
esp_err_t __real_cap_ssdp_search(const char *search_target, int timeout_ms, cap_ssdp_hit_t hit, void *user);
esp_err_t __wrap_cap_ssdp_search(const char *search_target, int timeout_ms, cap_ssdp_hit_t hit, void *user)
{
    __atomic_add_fetch(&s_searches, 1, __ATOMIC_RELAXED);
    if (s_fail_search) {
        int outside_the_heap = 0;
        gc_free(&outside_the_heap);
    }
    return __real_cap_ssdp_search(search_target, timeout_ms, hit, user);
}

/* `test_cap_python_dev <port> ssdp_held`, in its own process: that check must abort, not jump past the open socket. */
static void abort_in_held_search(void)
{
    s_fail_search = true;
    printf("aborting: a failed check while the SSDP search holds its region\n");
    fflush(stdout);
    run_script("h9", "import lumilang\nlumilang.ssdp.search('ssdp:all', 100)\n", NULL, 1, 3000);
    printf("  FAIL  it did not abort (%s: %s)\n", c.done, c.done_detail);
}

/* `silent()`, a function only this test's scripts have: it gives no answer while s_silent holds. */
static volatile bool s_silent;
static mp_obj_t silent(void)
{
    while (s_silent) {}
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(silent_obj, silent);
void __real_mp_init(void);
void __wrap_mp_init(void)
{
    __real_mp_init();
    mp_store_global(qstr_from_str("silent"), MP_OBJ_FROM_PTR(&silent_obj));
}

static const char RUNS_ON[] = "import lumilang\nlumilang.set(up=1)\ndef tapped():\n    silent()\n    lumilang.set(after=1)\nlumilang.on('tap', tapped)\n";
static bool says_stuck(const char *text) { return text && strstr(text, "no longer answered"); }

/* Every way to a script is closed and says so, and an answer that comes after all changes nothing. */
static void all_refused(void)
{
    ok(!app_starts(RUNS_ON) && says_stuck(cap_python_over()), "an app opened now is refused, and why (%s)", cap_python_over());
    const char *plain = "import lumilang\nlumilang.set(plain=1)\n";
    cap_python_lend_network(NULL);
    ok(!cap_python_start(plain, strlen(plain)) && says_stuck(cap_python_over()) && !cap_python_running(), "so is a document's script");
    s_silent = false;
    ok(!frames_until("after", "1", 500), "an answer after all: its script does not go on");
    cap_python_dev_arm(5);
    consumer_reset("s9", 1);
    size_t before = published();
    ok(!upload("s9", plain, strlen(plain), NULL) && published() > before && says_stuck(s_events[before]), "a session is refused, and why");
}

/* `test_cap_python_dev <port> runs_on_<where>`, one per process: a script that no longer answers, on the session's worker.
 * @req PLG-203 */
static int runs_on(const char *where)
{
    s_case = "runs_on";
    python_dev_watch_ms = 20;
    fake_set("up", "0");
    fake_set("after", "0");
    if (!strcmp(where, "session")) {
        cap_python_dev_arm(5);
        s_silent = true;
        run_script("s1", "silent()\n", NULL, 1, 5000);
        ok(!strcmp(c.done, "budget") && says_stuck(c.done_detail), "a session's run ends, and why (%s: %s)", c.done, c.done_detail);
        all_refused();
        return fails;
    }
    ok(app_starts(RUNS_ON) && frames_until("up", "1", 3000), "an app starts");
    ok(!frames_until("after", "1", 20 * python_dev_watch_ms) && cap_python_running(), "and one that only waits is left alone");
    s_silent = true;
    ok(cap_python_verb("tap"), "from a tap on it no longer answers");
    if (!strcmp(where, "left")) {   /* its screen goes meanwhile; nothing ticks the app any more */
        python_dev_sleep_ms(100);
        const char *next = "import lumilang\nlumilang.set(next=1)\n";
        ok(cap_python_start(next, strlen(next)) || true, "the next document waits for the interpreter");
        ok(frames_until_unless("next", "1", 5000, true) == false && says_stuck(cap_python_over()), "and is told (%s)", cap_python_over());
    } else {
        ok(!frames_until_unless("after", "1", 5000, true) && !cap_python_running() && says_stuck(cap_python_over()),
           "the app is over, and why (%s)", cap_python_over());
    }
    all_refused();
    return fails;
}

/* lumilang.render() and lumilang.document() free their PSRAM block when Python raises while they hold it. @req PLG-136 */
static void case_render_blocks(void)
{
    s_screen[0] = '\0';
    int before = __atomic_load_n(&s_blocks_held, __ATOMIC_RELAXED);
    run_script("rb1", "import lumilang\n"
                      "try:\n    lumilang.render({'type': 'label'}, state=object())\nexcept TypeError:\n    print('state refused')\n"
                      "lumilang.render('{\"type\": [')\n"
                      "try:\n    lumilang.document()\nexcept ValueError:\n    print('document refused')\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("state refused\n") && out_has("document refused\n"),
       "a state that is no JSON and a document that breaks both raise (%s: %s)", c.done, c.done_detail);
    int after = __atomic_load_n(&s_blocks_held, __ATOMIC_RELAXED);
    ok(after == before, "and both blocks are freed (%d held before, %d after)", before, after);
    s_screen[0] = '\0';
}

/* An error whose __repr__ loops while its traceback prints: the budget still ends the run. @req PLG-136 */
static void case_slow_report(void)
{
    run_script("sr1", "class Slow(Exception):\n    def __repr__(self):\n        while True:\n            pass\nraise Slow()\n",
               NULL, 1, PYTHON_DEV_CPU_MS + 3000);
    ok(!strcmp(c.done, "budget"), "a __repr__ that loops ends at the CPU budget (%s: %s)", c.done, c.done_detail);
    run_script("sr2", "print('after')\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("after\n"), "and the next run starts (%s: %s)", c.done, c.done_detail);
}

/* A failed MicroPython check ends the run naming file and line, frees what C code held, and the next run starts. The
 * only one in this process: a second in one boot aborts. @req PLG-136 */
static void case_check(void)
{
    int before = __atomic_load_n(&s_blocks_held, __ATOMIC_RELAXED);
    s_fail_json = true;   /* after a search, whose region is let go: a search that kept it would abort here */
    run_script("k1", "import lumilang\nlumilang.ssdp.search('urn:nobody:device:Nothing:1', 100)\n"
                     "lumilang.render({'type': 'label', 'text': 'never'})\nprint('went on')\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "error") && strstr(c.done_detail, "MicroPython failed its check at py/gc.c:") && !out_has("went on"),
       "a failed check ends the run, naming file and line (%s: %s)", c.done, c.done_detail);
    int after = __atomic_load_n(&s_blocks_held, __ATOMIC_RELAXED);
    ok(after == before, "the PSRAM block lumilang.render() held is freed (%d held before, %d after)", before, after);
    run_script("k2", "print('next')\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && out_has("next\n"), "the next run starts (%s: %s)", c.done, c.done_detail);
}

static size_t s_held_at_up;   /* python_dev_held() once the transport is up: the session's state alone */

/* The census back to the transport's own state within `ms`, the UI task ticking; what is held, named, into `named`. */
static bool held_back(unsigned want_tasks, size_t want_bytes, char *named, size_t room, uint32_t ms)
{
    unsigned tasks = 0;
    size_t bytes = 0;
    for (uint32_t began = python_dev_now_ms(); python_dev_now_ms() - began < ms; step()) {
        bytes = python_dev_held(&tasks, named, room);
        if (tasks == want_tasks && bytes == want_bytes) return true;
    }
    return false;
}

static bool disarmed(void) { return !cap_python_dev_armed(); }
static bool app_is_over(void) { return cap_python_over() != NULL; }

/* An app that counts its taps on the screen. */
static const char COUNTER[] =
    "import lumilang\ncount = [0]\ndef tapped():\n    count[0] += 1\n    lumilang.set(taps=count[0])\n"
    "lumilang.on('tap', tapped)\nlumilang.set(taps=0)\n";

/* One tap of the open app counted within a second: it still runs. */
static bool app_answers(int count)
{
    char want[12];
    snprintf(want, sizeof want, "%d", count);
    return cap_python_verb("tap") && frames_until("taps", want, 1000) && !cap_python_over();
}

/* A script uploaded before the app opened waits for the interpreter; disarming ends its wait, not the app. @req PLG-190 */
static void app_outlives_a_waiting_session(void)
{
    char named[300];
    cap_python_stop();
    ok(app_gone(3000), "the app before is gone");
    consumer_reset("e2", 1);
    const char *source = "print('never')\n";
    ok(upload("e2", source, strlen(source), NULL), "a script is uploaded");
    fake_set("taps", "");
    ok(app_starts(COUNTER) && frames_until("taps", "0", 3000), "then an app opens");
    line("PYGO e2");
    ok(app_answers(1), "which runs on while the script waits");
    cap_python_dev_arm(0);
    ok(run_until(finished, 2000) && !strcmp(c.done, "stopped") && !out_has("never"), "disarming ends the waiting script (%s)", c.done_detail);
    ok(app_answers(2), "and not the app");
    cap_python_stop();
    ok(app_gone(3000), "which ends with its document");
    cap_python_dev_arm(5);
    ok(held_back(0, s_held_at_up, named, sizeof named, 3000), "and the script that never ran holds nothing (%s)", named);
}

/* The interpreter is one: PYRUN takes it from the open app, whose screen can say so, and an app opened meanwhile too. @req PLG-190 */
static void app_gives_way_to_a_session(void)
{
    char named[300];
    consumer_reset("e2", 1);
    const char *waits = "print('never')\n", *stays = "import lumilang\nlumilang.every(50, lambda: None)\n";
    ok(upload("e2", waits, strlen(waits), NULL), "a script is uploaded");
    fake_set("taps", "");
    ok(app_starts(COUNTER) && frames_until("taps", "0", 3000), "an app opens beside it");
    line("PYGO e2");
    line("PYSTOP e2");
    ok(run_until(finished, 2000) && app_answers(1), "the script waited and was called off");
    for (int index = 0; index < 100; index++) step();   /* its last PYACK comes while the app still runs */
    cap_python_stop();
    ok(held_back(0, s_held_at_up, named, sizeof named, 3000), "and holds nothing once the app ended (%s)", named);
    fake_set("busy", "");
    ok(app_starts("import lumilang\nlumilang.set(busy=1)\nwhile True:\n    lumilang.ssdp.search('urn:nobody:device:Nothing:1', 100)\n")
       && frames_until("busy", "1", 3000), "an app that never waits for an event is next");
    consumer_reset("e3", 1);
    ok(upload("e3", stays, strlen(stays), NULL), "a second one is uploaded");
    ok(cap_python_over() && strstr(cap_python_over(), "another script"), "the app gave way, and why (%s)", cap_python_over() ? cap_python_over() : "nothing");
    line("PYGO e3");
    for (int index = 0; index < 100; index++) step();
    ok(!app_starts(COUNTER), "an app opened now is refused");
    ok(run_until(app_is_over, 1000), "and its screen can say why (%s)", cap_python_over() ? cap_python_over() : "nothing");
    line("PYSTOP e3");
    ok(run_until(finished, 2000), "the session ends");
    ok(app_starts(COUNTER) && frames_until("taps", "0", 3000) && !cap_python_over(), "and the app starts again");
    cap_python_stop();
    ok(app_gone(3000), "until its document goes");
}

/* An app that ends by itself while a script waits: what it set last is applied before the script runs. @req PLG-124 */
static void last_writes_land(void)
{
    const char *source = "print('ran')\n", *ends = "import lumilang\nlumilang.set(first=1)\n"
        "lumilang.ssdp.search('urn:nobody:device:Nothing:1', 300)\nlumilang.set(last=1)\n";
    consumer_reset("e6", 1);
    ok(upload("e6", source, strlen(source), NULL), "e6 is uploaded");
    fake_set("first", ""), fake_set("last", "");
    ok(app_starts(ends) && frames_until("first", "1", 3000), "an app that ends soon opens");
    line("PYGO e6");
    python_dev_sleep_ms(700);   /* no UI frame meanwhile, as in a slow draw */
    ok(frames_until("last", "1", 1500) && run_until(finished, 3000) && out_has("ran"), "its last write lands and the script runs");
    cap_python_stop();
}

/* PYGO behind an open app: it runs once that app ended, however it ended, and then the app opened after it. @req PLG-190 */
static void a_waiting_session_runs(const char *session_id, bool replaced)
{
    consumer_reset(session_id, 1);
    const char *source = "print('ran')\n";
    ok(upload(session_id, source, strlen(source), NULL), "%s is uploaded", session_id);
    fake_set("taps", "");
    ok(app_starts(COUNTER) && frames_until("taps", "0", 3000), "%s: an app opens", session_id);
    char go[16];
    snprintf(go, sizeof go, "PYGO %s", session_id);
    line(go);
    fake_set("next", "");
    if (replaced) ok(app_starts("import lumilang\nlumilang.set(next=1)\nlumilang.on('tap', lambda: None)\n"), "%s: another app takes its place", session_id);
    else cap_python_stop();
    ok(run_until(finished, 3000) && !strcmp(c.done, "ok") && out_has("ran"), "%s: the script ran (%s: %s)", session_id, c.done, c.done_detail);
    if (replaced) ok(frames_until("next", "1", 5000), "%s: and then the app", session_id);
    cap_python_stop();
    ok(app_gone(3000), "%s: it ends", session_id);
}

/* The arming ends what it let in - a session, an upload - and never the installed app that is open. @req PLG-190 */
static void app_outlives_the_arming(void)
{
    fake_set("taps", "");
    ok(app_starts(COUNTER) && frames_until("taps", "0", 3000), "an installed app starts");
    ok(app_answers(1), "and answers a tap");
    python_dev_minute_ms = 300;
    cap_python_dev_arm(1);
    python_dev_minute_ms = 60000;
    ok(run_until(disarmed, 3000), "the arming runs out");
    ok(app_answers(2), "the app goes on (%s)", cap_python_over() ? cap_python_over() : "");
    cap_python_dev_arm(5);
    line("PYSTOP e1");
    ok(app_answers(3), "a PYSTOP for the session before it leaves it alone");
    cap_python_dev_arm(0);
    ok(app_answers(4), "and so does devpy=0");
    cap_python_dev_arm(5);
    app_outlives_a_waiting_session();
    cap_python_stop();
    ok(app_gone(3000), "it ends with its document");
    cap_python_dev_arm(5);
}

static void case_expiry(void)
{
    consumer_reset("e1", 1);
    const char *source = "import lumilang\nlumilang.every(50, lambda: None)\n";
    ok(upload("e1", source, strlen(source), NULL), "uploaded");
    line("PYGO e1");
    for (int index = 0; index < 100; index++) step();
    ok(!finished(), "a script with every() keeps the session");
    cap_python_dev_arm(0);
    ok(run_until(finished, 2000) && !strcmp(c.done, "stopped"), "disarming stops it (%s: %s)", c.done, c.done_detail);
    cap_python_dev_arm(5);
    app_outlives_the_arming();
    app_gives_way_to_a_session();
    last_writes_land();
    a_waiting_session_runs("e4", false);
    a_waiting_session_runs("e5", true);
}

/* A run gives back its tasks, literals, source and rings once it ended and every event is acked. @req DEV-49 */
static void case_release(void)
{
    char named[256];
    run_script("rel1", "import lumilang\nprint('x' * 3000)\nlumilang.set(released=1)\n", NULL, 1, 3000);
    ok(held_back(0, s_held_at_up, named, sizeof named, 3000), "only the session's state stays (%s)", named);
    run_script("rel2", "print('again')\n", NULL, 1, 3000);
    ok(!strcmp(c.done, "ok") && held_back(0, s_held_at_up, named, sizeof named, 3000), "and the next run takes and gives back again (%s)", named);
    consumer_reset("rel3", 1);
    char sha[65];
    sha_hex("print(3)\n", 9, sha);
    line("PYRUN rel3 9 %s", sha);
    line("PYGO rel3");   /* no source arrived: refused */
    ok(held_back(0, s_held_at_up, named, sizeof named, 3000) && c.upload_errors == 1, "a refused PYGO gives them back too (%s)", named);
}

#include "python_async_cases.h"

typedef struct { const char *name; void (*run)(void); } case_t;
static const case_t CASES[] = {
    {"unarmed", case_unarmed}, {"remote_arm", case_remote_arm}, {"hello", case_hello}, {"traceback", case_traceback}, {"sha", case_sha},
    {"order", case_order}, {"window", case_window}, {"big_source", case_big_source},
    {"blocked_print", case_blocked_print}, {"stall_end", case_stall_end}, {"stop_unblocks", case_stop_unblocks},
    {"megabytes", case_megabytes}, {"budget", case_budget}, {"stdin", case_stdin}, {"http", case_http}, {"argument_types", case_argument_types}, {"http_later", case_http_later}, {"http_example", case_http_example},
    {"upload", case_upload}, {"i2c", case_i2c}, {"network", case_network}, {"ssdp", case_ssdp}, {"slice", case_slice}, {"ble", case_ble}, {"ble_example", case_ble_example}, {"ble_connect", case_ble_connect}, {"ble_connect_example", case_ble_connect_example}, {"lumilang", case_lumilang}, {"render", case_render}, {"stream", case_stream}, {"stream_paths", case_stream_paths}, {"json", case_json}, {"fstring", case_format_string}, {"compile_text", case_compile_text}, {"app", case_app}, {"secret", case_secret}, {"app_emits", case_app_emits}, {"app_edges", case_app_edges},
    {"document_exclusion", case_document_exclusion}, {"link", case_link}, {"state", case_state}, {"expiry", case_expiry},
    {"release", case_release}, {"render_blocks", case_render_blocks}, {"slow_report", case_slow_report}, {"check", case_check}, {"one_call", case_one_call},
    {"async", case_async}, {"async_guards", case_async_guards}, {"async_handed", case_async_handed},
    {"async_example", case_async_example}, {"clock", case_clock},
};

/* For test_python_walk.py: the script in the file at `path`, as an app or a document's, until it is over or has run 25 s. @req PLG-197 */
static int walk(const char *kind, const char *path)
{
    static char source[60000];
    FILE *file = fopen(path, "rb");
    size_t length = file ? fread(source, 1, sizeof source - 1, file) : 0;
    if (file) fclose(file);
    if (!length || length == sizeof source - 1) return 2;
    fake_set("walked", "0");
    int after = 50;   /* what it left registered runs a little on */
    if (!strcmp(kind, "app")) app_starts(source);
    else {
        cap_python_lend_network(NULL);
        cap_python_start(source, length);
    }
    for (uint32_t began = python_dev_now_ms(); after && !cap_python_over() && python_dev_now_ms() - began < 25000; python_dev_sleep_ms(1)) {
        cap_python_tick(python_dev_now_ms());
        cap_python_verb("a");
        after -= !strcmp(literal_of("walked"), "1");
    }
    fprintf(stderr, "WALKOVER %s\n", cap_python_over() ? cap_python_over() : "stopped");
    cap_python_stop();
    if (!app_gone(8000)) fprintf(stderr, "WALKSTUCK\n");
    return 0;
}

static void run_case(const case_t *one)
{
    s_case = one->name;
    if (strcmp(s_case, "unarmed") && strcmp(s_case, "remote_arm")) cap_python_dev_arm(5);
    int before = fails;
    one->run();
    printf("  %s  %s\n", fails == before ? "ok  " : "FAIL", s_case);
    fflush(stdout);
}

/* The cases named on the command line in that order, or all of them in the table's. */
static void run_cases(int argc, char **argv)
{
    const size_t count = sizeof CASES / sizeof CASES[0];
    for (size_t index = 0; argc == 2 && index < count; index++) run_case(&CASES[index]);
    for (int given = 2; given < argc; given++) {
        size_t index = 0;
        while (index < count && strcmp(argv[given], CASES[index].name)) index++;
        ok(index < count, "a case named %s", argv[given]);
        if (index < count) run_case(&CASES[index]);
    }
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: test_cap_python_dev <port> [case ...]\n");
        return 2;
    }
    s_port = atoi(argv[1]);
    s_events = calloc(EVENTS_MAX, sizeof *s_events);
    ok(!cap_python_dev_armed(), "unarmed at boot");
    ok(cap_python_up(&HOST), "the python capability is up");
    ok(cap_python_dev_up(&TRANSPORT), "the session is up");
    unsigned tasks = 0;
    char named[256];
    s_held_at_up = python_dev_held(&tasks, named, sizeof named);
    cap_python_dev_renderer(&RENDERER);
    if (argc == 3 && !strcmp(argv[2], "ssdp_held")) {
        cap_python_dev_arm(5);
        abort_in_held_search();
        return 1;
    }
    if (argc == 3 && !strcmp(argv[2], "script")) {
        cap_python_dev_arm(5);
        case_script();
        return fails ? 1 : 0;
    }
    if (argc == 5 && !strcmp(argv[2], "walk")) {
        int left = walk(argv[3], argv[4]);
        fflush(NULL);
        _exit(left);   /* past this machine's OpenSSL clean-up, which races its own in a worker that still ends */
    }
    if (argc == 3 && !strncmp(argv[2], "runs_on_", 8)) return runs_on(argv[2] + 8) ? 1 : 0;
    run_cases(argc, argv);
    printf("test_cap_python_dev: %d checks, %d failed\n", checks, fails);
    fflush(NULL);
    _exit(fails ? 1 : 0);   /* as after a walk */
}
