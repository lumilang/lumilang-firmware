/*
 * The probe's console — which mostly means the probe asking, not being asked.
 *
 * Identifying an unknown panel is a search, not a report: try a pin map, read
 * what came back, try the next. A one-shot firmware makes every step of that
 * search cost a reflash, which is why a console exists at all.
 *
 * It asks only when it genuinely cannot continue alone — which pin map to try
 * next, whether the panel actually went red, which network to join. Asking
 * what somebody wants to do is not one of those: a probe that opens with a
 * menu has made the operator do the work it was written to do. So it reports
 * on its own and stays quiet until it reaches a real fork.
 *
 * A question goes out as a structured line carrying its own options, so the
 * flashing page can draw buttons or a drop-down without knowing a thing about
 * the command set — and a plain terminal can still answer by typing the value.
 *
 * The reader and the interaction loop are separate tasks on purpose: it lets a
 * handler ask the operator a question and block for the answer while lines
 * keep arriving.
 */
/* @req HW-3 begin */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "soc/soc_caps.h"
#if SOC_USB_SERIAL_JTAG_SUPPORTED   /* native USB console */
#include "driver/usb_serial_jtag.h"
#endif
#include "esp_app_desc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"


#include "board_profiles.h"
#include "logic.h"
#include "probe.h"

#define CTRL_UART       UART_NUM_0
#define PROBE_LINE_MAX  96
#define QUEUE_DEPTH     4
#define MENU_TIMEOUT_MS 300000

static QueueHandle_t s_lines;
/* Set once, the first time a real line is read off UART0 - see
 * probe_console_uart0_input_seen() below and pl_native_usb_relaxed() in
 * logic.h for why. Never cleared: it answers "has this been proven true
 * yet this boot", and a chip reset (the only way this process restarts)
 * already zeroes it for free. */
static bool s_uart0_input_seen = false;

bool probe_console_uart0_input_seen(void)
{
    return s_uart0_input_seen;
}

static bool s_usj_input_seen = false;

bool probe_console_usj_input_seen(void)
{
    return s_usj_input_seen;
}

/* The one word a host may send at any moment without it being mistaken for an
 * answer.
 *
 * Every other line the probe reads is either a command (when nothing is
 * pending) or an answer (when a question is). A page that has just attached
 * knows which of those it is only by having watched from the start, and it
 * usually has not: esp-web-tools holds the port for a second or two after the
 * write, so the opening lines - the banner, the board, often the first
 * question - are already gone by the time anyone is listening. Sending `run`
 * on spec is what that used to produce, and a pending question ate it as a
 * wrong answer.
 *
 * So one token is reserved, it is answerable mid-question, and it never
 * consumes anything: it re-states where the run is and re-emits the question
 * it is blocked on. It begins with a character no option value or free-text
 * answer in this firmware starts with, which is what keeps it out of the
 * answer space rather than merely unlikely in it. */
#define RESYNC_TOKEN "!sync"

static bool is_resync(const char *line)
{
    return strcmp(line, RESYNC_TOKEN) == 0;
}

/* What a reconnecting host needs to know and cannot ask for twice: who this
 * board is, how far the run has got, and what it is waiting on.
 *
 * The board line is kept verbatim rather than rebuilt, because the page keys
 * its stored configuration on the MAC in it and a second, differently-built
 * line would be a second source of truth for the same fact. */
static char s_last_board[320];
/* 1280, not the 1024 this carried until rgb.saw grew two more options
 * (worse/better - logic.h's PL_RGB_SAW_N). The bound this buffer is actually
 * standing in for is not a real one: TX on this UART is unbuffered
 * (`uart_driver_install`'s tx_buffer_size argument is 0, so a write blocks
 * until it is on the wire rather than being size-limited), and the flashing
 * page's read loop (`tools/mksite.py`, readLoop) accumulates into a plain JS
 * string with no length cap of its own. So there was no wire or transport
 * reason to hold this at 1024 - it was sized to "the questions this
 * firmware happened to ask" and rgb.saw's new content just stopped fitting
 * that comfortably, at 977 of the 992 bytes console_ask actually has to work
 * with (1024 minus the 32-byte tail reserve below) - 15 bytes of headroom
 * for the next label edit. 1280 leaves rgb.saw about 270 bytes of headroom
 * instead, measured against its real content rather than rounded up on
 * instinct - internal RAM on the real target is scarce enough
 * (CLAUDE.md's "Internal RAM is scarce") that the fix for "too tight" is the
 * smallest margin that stops being tight, not the largest one that feels
 * safe. */
static char s_ask_line[1280];
static char s_ask_id[64];
static bool s_ask_open;

/* Where the guided run has got to. Only three states are worth a host
 * distinguishing: it has never run, it is running now, or it has ended. */
typedef enum { RUN_NONE, RUN_ACTIVE, RUN_ENDED } run_state_t;
static run_state_t s_run = RUN_NONE;

/* @req HW-3
 * Which run, which stage, which question. Every ask, answer and state line
 * carries them, and an answer may be sent as "@<seq> <value>": one tagged for
 * a question that is no longer open is refused, so a reply queued behind a
 * slow link can never be taken for progress or for the end of a run. An
 * untagged answer still works, for a plain terminal. */
static int s_run_no, s_stage, s_seq;

int probe_run_no(void) { return s_run_no; }
void probe_stage_note(int n) { s_stage = n; }

/* `line` without its "@<seq> " tag, or NULL (and said why) when the tag names
 * a question other than the open one. */
static const char *untag(const char *line)
{
    if (line[0] != '@') {
        return line;
    }
    char *end = NULL;
    long n = strtol(line + 1, &end, 10);
    if (end == line + 1 || (*end != ' ' && *end != '\0')) {
        return line;                     /* not a tag; matched as typed */
    }
    if (n != s_seq) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"stale answer\",\"seq\":%ld,"
                    "\"open\":%d,\"run\":%d,\"note\":\"this answer was for "
                    "question %ld, which is no longer open - ignored\"}",
                    n, s_seq, s_run_no, n);
        return NULL;
    }
    return *end ? end + 1 : end;
}

void probe_run_state_set(int active)
{
    if (active) {
        s_run_no++;
        s_stage = 0;
    }
    s_run = active ? RUN_ACTIVE : RUN_ENDED;
}

/* ---- output sink ------------------------------------------------------- */

static void stdout_sink(const char *line)
{
    printf("%s\n", line);
    fflush(stdout);
}

static probe_sink_fn s_sink = stdout_sink;

void probe_emit_set(probe_sink_fn sink)
{
    s_sink = sink ? sink : stdout_sink;
}

/* Two stack overflows were found by crashing. This is so the third is found
 * by reading. The number is the *smallest* free space this task has ever had,
 * so it only ever gets worse - which is exactly the property you want. */
size_t probe_stack_headroom(void)
{
    return uxTaskGetStackHighWaterMark(NULL);
}

/* Every report line goes through here, and every one of them is JSON.
 *
 * vsnprintf truncates silently and returns what it *would* have written, which
 * is the only warning anyone gets. A truncated line is not a shorter report; it
 * is an unparseable one - the closing brace is gone - so a viewer drops it and
 * the fact it carried disappears without an error anywhere. Two lines in
 * discover.c are already split in two by hand with a comment saying "both on
 * one exceeds the emit buffer", which is a rule enforced by whoever last
 * counted the characters.
 *
 * So the truncation is detected and the line is replaced with a valid one that
 * says what was lost. Dropping a line loudly is recoverable; corrupting one
 * quietly is the failure mode PROBING.md section 5 is about. */
/* 1024. The longest format literal in probe/main/ is 706 bytes, and a literal
 * may use at most 85% of this buffer because its own length is only a lower
 * bound on what it prints - at 768 the ceiling would be 652 and that literal
 * would be one long substitution from being dropped unprinted, which is how
 * two decay header lines were lost from every transcript ever taken.
 * `python3 tools/emitcheck.py check` enforces it and reads the size from here.
 * @req HW-12 */
void probe_emitf(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int need = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (need < 0 || need >= (int) sizeof(buf)) {
        snprintf(buf, sizeof(buf),
                 "{\"t\":\"err\",\"msg\":\"a report line needed %d bytes and the "
                 "emit buffer is %d, so it was dropped rather than sent in half "
                 "- a truncated JSON line is unparseable, not short\","
                 "\"needed\":%d,\"buffer\":%d}",
                 need, (int) sizeof(buf), need, (int) sizeof(buf));
    }
    /* Kept so a host that attached after it went past can be told who this
     * board is without re-running anything. This is the cheapest place to do
     * it - every report line in the firmware comes through here. */
    if (strncmp(buf, "{\"t\":\"board\"", 12) == 0) {
        strlcpy(s_last_board, buf, sizeof(s_last_board));
    }
    s_sink(buf);
}

/* A line built elsewhere and longer than probe_emitf's buffer may be: the fingerprint record
 * (up to 3072 bytes, probe/FINGERPRINT.md §1). @req HW-34 */
void probe_emit_line(const char *line)
{
    s_sink(line);
}

/* Everything a host needs to establish where it has joined, in the order it
 * needs it: who the board is, what the run is doing, and - last, so the
 * controls are the final thing drawn - the question it is blocked on.
 *
 * Emitted at the end of the boot report and in answer to `!sync`, from both
 * the dispatcher and from inside an open question. It states, it never asks,
 * and it changes nothing. */
void probe_state_report(void)
{
    if (s_last_board[0]) {
        s_sink(s_last_board);
    }
    char id[80];
    if (s_ask_open) {
        snprintf(id, sizeof(id), "\"%s\"", s_ask_id);
    } else {
        strlcpy(id, "null", sizeof(id));
    }
    probe_emitf("{\"t\":\"state\",\"phase\":\"%s\",\"asking\":%s,"
                "\"run\":%d,\"stage\":%d,\"seq\":%d,"
                "\"safe_mode\":%s,\"cmd\":\"run\","
                "\"note\":\"this line answers " RESYNC_TOKEN ", which is safe to "
                "send at any moment - it is never taken as an answer\"}",
                s_run == RUN_ACTIVE ? "running"
                                    : (s_run == RUN_ENDED ? "done" : "idle"),
                id, s_run_no, s_stage, s_seq,
                probe_safe_mode() ? "true" : "false");
    if (s_ask_open) {
        s_sink(s_ask_line);
    }
}

/* Board names carry quotes - "Elecrow CrowPanel ESP32 Terminal 3.5"" - and an
 * unescaped one makes the whole line invalid JSON. The page then fails to
 * parse it, silently falls back to printing it raw, and never draws the
 * buttons. Nothing errors; the controls just do not appear. */
/* Kept as a thin wrapper so the escaping itself lives in logic.c and is
 * covered by the host tests - an unescaped quote broke a whole run once. */
static const char *jesc(char *dst, size_t n, const char *src)
{
    return pl_json_escape(dst, n, src);
}

/* ---- asking the operator ----------------------------------------------- */

static bool pop_line(char *out, TickType_t wait)
{
    return s_lines && xQueueReceive(s_lines, out, wait) == pdTRUE;
}

/* An answer may be the option value, its label, or its 1-based index. Anything
 * else is rejected out loud rather than guessed at: a misread answer during
 * bring-up is worse than no answer, because it looks like progress. */
static int match_option(const char *ans, const probe_option_t *opts, size_t n)
{
    if (ans[0] == '\0') {
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        if (strcasecmp(ans, opts[i].value) == 0 ||
            strcasecmp(ans, opts[i].label) == 0) {
            return (int) i;
        }
        char idx[12];
        snprintf(idx, sizeof(idx), "%u", (unsigned) i + 1);
        if (strcmp(ans, idx) == 0) {
            return (int) i;
        }
    }
    return -1;
}

/* True when `line` is an answer to the open question, untagged in place;
 * false for a resync (answered) or a stale tag (refused). @req HW-3 */
static bool take_answer(char *line)
{
    if (is_resync(line)) {
        probe_state_report();
        return false;
    }
    const char *ans = untag(line);
    if (ans) {
        memmove(line, ans, strlen(ans) + 1);
    }
    return ans != NULL;
}

static bool pop_answer(char *line, TickType_t wait)
{
    return pop_line(line, wait) && take_answer(line);
}

static int console_ask(const char *id, const char *question, probe_ui_t ui,
                       const probe_option_t *opts, size_t n, int timeout_ms)
{
    /* Emitted as one line so a host can parse it without buffering state. */
    /* One line, and it must be *valid* - a truncated question is worse than a
     * short one, because the page cannot parse it, renders no controls, and
     * leaves the operator staring at a broken line while the probe waits for
     * an answer it never offered. So build it, and if it will not fit, fall
     * back to a compact form rather than emitting half of one. */
    /* Static for the same reason: 1.3 kB of locals in a function called from
     * deep inside the discovery chain is what overflowed the task stack. Only
     * the console task ever asks, so there is nothing to race. */
    /* Sized for the questions actually asked, not for a guess. e1 was 160
     * bytes, which is under the length of several questions in this firmware -
     * the header list in discover.c and the stripe-position question in
     * refine.c are both about 150 characters before escaping - so those were
     * being cut off mid-sentence and sent as valid JSON asking half a
     * question. Nothing errored, because nothing was malformed. That is rule 6
     * of PROBING.md's questionnaire failing in exactly the way rule 6 is
     * about, and the length check below is the part that was missing. */
    static char e1[512], e2[192];
    char *buf = s_ask_line;
    const size_t bufsz = sizeof(s_ask_line);
    bool ok = pl_json_escape_fits(sizeof(e1), question);
    s_seq++;
    int len = snprintf(buf, bufsz,
                       "{\"t\":\"ask\",\"id\":\"%s\",\"seq\":%d,\"run\":%d,"
                       "\"stage\":%d,\"q\":\"%s\",\"ui\":\"%s\",\"opts\":[",
                       id, s_seq, s_run_no, s_stage,
                       jesc(e1, sizeof(e1), question),
                       ui == PROBE_UI_SELECT ? "select" : "buttons");
    if (len < 0 || len >= (int) bufsz) {
        ok = false;
    }
    for (size_t i = 0; ok && i < n; i++) {
        if (!pl_json_escape_fits(sizeof(e1), opts[i].value)
            || !pl_json_escape_fits(sizeof(e2), opts[i].label)) {
            ok = false;
            break;
        }
        int w = snprintf(buf + len, bufsz - len,
                         "%s{\"v\":\"%s\",\"l\":\"%s\"}",
                         i ? "," : "", jesc(e1, sizeof(e1), opts[i].value),
                         jesc(e2, sizeof(e2), opts[i].label));
        if (w < 0 || len + w >= (int) bufsz - 32) {   /* 32 for the tail */
            ok = false;
            break;
        }
        len += w;
    }
    if (ok) {
        int w = snprintf(buf + len, bufsz - len,
                         "],\"timeout_ms\":%d}", timeout_ms);
        ok = (w > 0 && len + w < (int) bufsz);
    }
    if (!ok) {
        /* Values only, no labels and no question text. Ugly, still valid,
         * still answerable - and it says why it is ugly. The question itself
         * is emitted separately as a note, because "answer by value" with no
         * question on screen is not a question either. */
        probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"%s\"}",
                    id, jesc(e1, sizeof(e1), question));
        len = snprintf(buf, bufsz,
                       "{\"t\":\"ask\",\"id\":\"%s\",\"seq\":%d,\"run\":%d,"
                       "\"stage\":%d,\"q\":\"(too long to send - "
                       "answer by value)\",\"ui\":\"%s\",\"opts\":[", id,
                       s_seq, s_run_no, s_stage,
                       ui == PROBE_UI_SELECT ? "select" : "buttons");
        for (size_t i = 0; i < n && len < (int) bufsz - 48; i++) {
            len += snprintf(buf + len, bufsz - len,
                            "%s{\"v\":\"%s\",\"l\":\"%s\"}", i ? "," : "",
                            opts[i].value, opts[i].value);
        }
        snprintf(buf + len, bufsz - len, "],\"timeout_ms\":%d}", timeout_ms);
    }
    strlcpy(s_ask_id, id, sizeof(s_ask_id));
    s_ask_open = true;
    s_sink(buf);

    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    char line[PROBE_LINE_MAX];
    for (;;) {
        TickType_t now = xTaskGetTickCount();
        if (now >= deadline) {
            probe_emitf("{\"t\":\"answer\",\"id\":\"%s\",\"seq\":%d,"
                        "\"value\":null,\"note\":\"timed out\"}", id, s_seq);
            s_ask_open = false;
            return -1;
        }
        /* A resync is answered and waited past - the deadline is not
         * extended, so polling cannot hold a question open for ever. */
        if (!pop_answer(line, deadline - now)) {
            continue;
        }
        int idx = match_option(line, opts, n);
        if (idx >= 0) {
            probe_emitf("{\"t\":\"answer\",\"id\":\"%s\",\"seq\":%d,"
                        "\"value\":\"%s\"}", id, s_seq, opts[idx].value);
            s_ask_open = false;
            return idx;
        }
        probe_emitf("{\"t\":\"err\",\"msg\":\"not one of the options\","
                    "\"id\":\"%s\",\"got\":\"%s\",\"note\":\"the question is "
                    "still open - send " RESYNC_TOKEN " to have it repeated\"}",
                    id, jesc(e1, sizeof(e1), line));
    }
}

/* Some answers are not a choice from a list - a number read off a silkscreen
 * is the operator supplying a fact, not selecting one. The page renders this
 * as a text box; a terminal just types the line. */
int probe_ask_line(const char *id, const char *question, char *out, size_t n,
                   int timeout_ms)
{
    /* 96 bytes, and the two free-text questions this firmware asks are 148 and
     * 158 characters. Both were being cut in half - "Are GPIO numbers printed
     * next to any headers or pads (IO40, IO19...)? Type them separ" - and both
     * still arrived as valid JSON. Static rather than on the stack: this is
     * called from inside the discovery chain, which is what overflowed a task
     * stack once already, and only the console task ever asks. */
    static char e1[512];
    s_seq++;
    int len = snprintf(s_ask_line, sizeof(s_ask_line),
                       "{\"t\":\"ask\",\"id\":\"%s\",\"seq\":%d,\"run\":%d,"
                       "\"stage\":%d,\"q\":\"%s\",\"ui\":\"text\","
                       "\"opts\":[],\"timeout_ms\":%d}",
                       id, s_seq, s_run_no, s_stage,
                       jesc(e1, sizeof(e1), question), timeout_ms);
    if (len < 0 || len >= (int) sizeof(s_ask_line)) {
        snprintf(s_ask_line, sizeof(s_ask_line),
                 "{\"t\":\"ask\",\"id\":\"%s\",\"q\":\"(too long to send - "
                 "type the value)\",\"ui\":\"text\",\"opts\":[],"
                 "\"timeout_ms\":%d}", id, timeout_ms);
    }
    strlcpy(s_ask_id, id, sizeof(s_ask_id));
    s_ask_open = true;
    s_sink(s_ask_line);

    /* A blank line is a valid answer here - several of these questions are
     * "type them, or nothing if there are none" - so the resync token is the
     * only thing that can be told apart from an answer, and it is the reason
     * this loops instead of taking the first line that arrives. */
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        TickType_t now = xTaskGetTickCount();
        if (now >= deadline || !pop_line(out, deadline - now)) {
            probe_emitf("{\"t\":\"answer\",\"id\":\"%s\",\"value\":null}", id);
            s_ask_open = false;
            return -1;
        }
        if (take_answer(out)) {
            break;
        }
    }
    out[n - 1] = '\0';
    s_ask_open = false;
    probe_emitf("{\"t\":\"answer\",\"id\":\"%s\",\"seq\":%d,\"value\":\"%s\"}",
                id, s_seq, jesc(e1, sizeof(e1), out));
    return 0;
}

static probe_ask_fn s_asker = console_ask;

void probe_ask_set(probe_ask_fn asker)
{
    s_asker = asker ? asker : console_ask;
}

/* @req HW-26 */
static TickType_t s_settle_until;
static bool s_settle_set;

void probe_ask_settle_after(int ms)
{
    if (ms <= 0) {
        return;
    }
    TickType_t t = xTaskGetTickCount() + pdMS_TO_TICKS(ms);
    if (!s_settle_set || (int32_t) (t - s_settle_until) > 0) {
        s_settle_until = t;
        s_settle_set = true;
    }
}

int probe_ask(const char *id, const char *question, probe_ui_t ui,
              const probe_option_t *opts, size_t n, int timeout_ms)
{
    /* @req HW-26
     * Two faults, both live. A question used to appear the instant the draw
     * was issued, so a prompt answer described the previous frame. And the
     * queue is read the moment the ask goes out, so anything typed before the
     * question existed - a double-click, a button meant for the previous
     * question - arrived as a considered answer. Dropped, and said out loud:
     * silently discarding an operator's input would be its own version of
     * this bug. */
    if (s_settle_set) {
        TickType_t now = xTaskGetTickCount();
        TickType_t left = ((int32_t) (s_settle_until - now) > 0)
                            ? s_settle_until - now : 0;
        /* Emitted even when nothing was left to wait for. The line is the
         * record that this question was gated at all, and a check that has to
         * infer "the gate ran" from the absence of a wait cannot tell a
         * settled panel from a build without the gate. */
        probe_emitf("{\"t\":\"settling\",\"id\":\"%s\",\"ms\":%d,\"msg\":\"the "
                    "panel is still changing - this question is held back "
                    "until it has settled, because an answer given now would "
                    "be about the frame before it\"}",
                    id, (int) (left * portTICK_PERIOD_MS));
        if (left) {
            vTaskDelay(left);
        }
        s_settle_set = false;
    }
    {
        char stale[PROBE_LINE_MAX];
        int dropped = 0;
        while (s_lines && xQueueReceive(s_lines, stale, 0) == pdTRUE) {
            dropped++;
        }
        if (dropped) {
            probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"dropped\":%d,"
                        "\"msg\":\"%d line(s) arrived before this question was "
                        "asked, so they cannot be answers to it and were "
                        "discarded. If one of them was meant for this "
                        "question, answer it again\"}", id, dropped, dropped);
        }
    }

    /* Say plainly that the run has stopped and is waiting. Everything else
     * the probe prints is it talking to itself - stages, measurements, pins
     * it is about to drive - and a question scrolls past looking much the
     * same. It is the one line where nothing happens until somebody acts. */
    probe_emitf("{\"t\":\"ask\",\"id\":\"%s\",\"msg\":\"YOUR TURN - answer with "
                "the buttons below\"}", id);

    /* Static rather than on the stack for the reason probe_ask_line's buffers
     * already are: this is called from inside the discovery chain, which has
     * overflowed a task stack once, and only the console task ever asks. */
    static probe_option_t escaped[PL_ASK_MAX_OPTS];
    const probe_option_t *ask = opts;
    size_t nask = n;
    if (opts && n && n < PL_ASK_MAX_OPTS) {
        for (size_t i = 0; i < n; i++) {
            escaped[i] = opts[i];
        }
        escaped[n].value = pl_ask_escape_value();
        escaped[n].label = pl_ask_escape_label();
        ask = escaped;
        nask = n + 1;
    }

    int r = s_asker(id, question, ui, ask, nask, timeout_ms);
    if (ask != escaped || r != (int) n) {
        return r;
    }

    /* The escape was taken, so the option list did not describe what is on the
     * glass. Record the operator's own words and then report no usable answer:
     * -1 is what every call site already does something conservative with, and
     * inventing one of the offered answers here is exactly the fault. */
    static char said[PL_ASK_SAID_MAX], sub[48], e[PL_ASK_SAID_MAX * 2 + 1];
    said[0] = '\0';
    snprintf(sub, sizeof(sub), "%s.describe", id);
    probe_ask_line(sub, pl_ask_escape_question(), said, sizeof(said),
                   timeout_ms);
    probe_emitf("{\"t\":\"unrepresented\",\"id\":\"%s\",\"said\":\"%s\","
                "\"msg\":\"the options did not describe what the operator can "
                "see, so this run has no answer to this question rather than a "
                "wrong one. What they typed is the finding - it is about the "
                "question set, not about the board\"}",
                id, jesc(e, sizeof(e), said));
    return -1;
}

/* ---- commands ---------------------------------------------------------- */

static const char *HELP[] = {
    "run               guided bring-up, start to finish",
    RESYNC_TOKEN "             where the run is, and the open question again",
    "discover          work out a board that is in no board file",
    "help              this list",
    "identify          board, efuse and a full I2C sweep",
    "board             chip, flash, PSRAM, MAC",
    "efuse             what the silicon says about its own package",
    "boards            the board table generated from boards/*.yml",
    "i2c               scan every safe candidate pin pair",
    "i2c <sda> <scl>   scan one named bus",
    "step pins=G:L,... [hold=ms] [pairs=sda/scl,...] [control=G]   drive a group, re-read every pin, scan the pairs, let go, compare with the control pin",
    "i2cscan <sda> <scl>   one pair on the internal pull-ups: lines measured, clock from their rise, every address asked three times, identities read",
    "expander sda=S scl=C addr=A chip=K pin=N level=L [hold=ms] [pairs=...]   switch one IO expander pin briefly, re-read, put it back; expander [clear] lists or empties the blacklist",
    "touchrst rst=G pair=sda/scl [int=G] [level=0|1]   pulse a touch reset candidate with a GT911's INT strap, then scan the pair",
    "lamp map KEY=VALUE ... | lamp [pins=G:L,...] [white=0|1] [hold=ms]   hold a group, draw white through the staged map, ask if lit, let go",
    "draw bars|stripes|corner|corners [hold=ms]   one picture through the staged map, one question about it",
    "xpt2046 [cs=G,...] [int=G,...] [sck=G mosi=G miso=G] [taps=1]   read an XPT2046 at rest, pressed and released; taps fit the glass",
    "hello   which firmware and build this is: {\"t\":\"hello\",\"fwk\":\"probe\",...}",
    "rail [gpio [high|low]]   drive each candidate (or one pin) weakly and report which other pins idle differently; rail hold <gpio> [high|low] | rail release",
    "gpio <n> <0|1>    drive a pin, refusing if something else already is",
    "gpio force <n> <l> drive it anyway - you are asserting nothing else does",
    "panel [board]     light the panel up and ask what appeared",
    "panel off         shut the panel down",
    "refine            fix colour and geometry on a lit panel",
    "bus               16 stripes, one per data line - names a dead wire",
    "findrst           bisect the free pins to find panel reset",
    "rescue            work through the causes of a lit but blank panel",
    "touch [seconds]   draw a target and check where taps land",
    "pins <role> [brd] propose a pin for a role, eliminating those in use",
    "observe [pin]     measure what is holding a pin, or sweep them all",
    "charac [pin]      characterise pins: stiffness, impedance class, capacitance",
    "decay [cap_us] [n] [pin=N] [order=up|down] [pullcap=us]   time every pin charging through a pull and decaying through none",
    "fingerprint [silicon|pins|decay|i2c|all|collect [order=down]]   one {t:fp} record line (probe/FINGERPRINT.md); decay (quick) and i2c stay in it for the session; collect = full + quick decay, ~8 s",
    "findtouch         find an I2C touch bus by its pull-ups, then confirm it",
    "findint [seconds] find the touch INT line by what moves under a finger",
    "match [sda] [scl] name every board known to use that touch bus",
    NULL,
};


/* Up to two optional integer arguments, each left at its default when absent.
 * Returns how many were actually given, which is the distinction `observe`
 * needs between "this pin" and "every pin". */
static bool next_int(char **p, int *out);

static int next_opt_ints(char *p, int *a, int *b)
{
    int got = 0;
    if (a && next_int(&p, a)) {
        got++;
        if (b && next_int(&p, b)) {
            got++;
        }
    }
    return got;
}

/* The two pin-characterisation commands. @req HW-12
 *
 * `charac` carries the board file so every record has the role a human traced
 * from a schematic beside the class this measured. `decay` is standalone, and
 * its floating ceiling is an argument because that is the one parameter
 * physics does not fix - leakage spans orders of magnitude and doubles per
 * 10 C, so a board whose pins all time out wants a larger one and nobody
 * should need a rebuild to try it. */
/* `key=value` after the two positional integers. A key=value token can never
 * parse as an integer, so `decay 5` still means cap = 5 us and every control
 * added since is named in the transcript that carries it. Unknown keys are
 * refused rather than ignored: a mistyped control that silently does nothing
 * is a run whose conditions are not what the operator thinks. @req HW-12 */
/* A whole value, in range, or the key is refused - which is what makes the
 * refusal above real. `pin=` and `pin=x` both parse as 0 with a bare strtol,
 * and the sweep then measures GPIO 0 alone and says so nowhere. 48 is the
 * highest pin the sweep visits. */
static bool decay_int(char *s, int *out, int lo, int hi)
{
    int v = 0;
    if (!next_int(&s, &v) || *s || v < lo || v > hi) {
        return false;
    }
    *out = v;
    return true;
}

static bool decay_opt(char *tok, probe_decay_opts_t *o)
{
    char *eq = strchr(tok, '=');
    if (!eq) {
        return false;
    }
    *eq++ = '\0';
    if (strcmp(tok, "pin") == 0) {
        return decay_int(eq, &o->only_gpio, 0, 48);
    }
    if (strcmp(tok, "pullcap") == 0) {
        return decay_int(eq, &o->pull_cap_us, 1, 1000000);
    }
    if (strcmp(tok, "order") == 0) {
        o->descending = strcmp(eq, "down") == 0;
        return o->descending || strcmp(eq, "up") == 0;
    }
    return false;
}

static void cmd_decay(char *arg)
{
    probe_decay_opts_t o = {.only_gpio = -1};
    char *save = NULL;
    next_opt_ints(arg, &o.float_cap_us, &o.trials);
    for (char *tok = strtok_r(arg, " ", &save); tok;
         tok = strtok_r(NULL, " ", &save)) {
        if (strchr(tok, '=') && !decay_opt(tok, &o)) {
            probe_emitf("{\"t\":\"err\",\"msg\":\"usage: decay [cap_us] "
                        "[trials] [pin=N] [order=up|down] [pullcap=US]\","
                        "\"bad\":\"%s\"}", tok);
            return;
        }
    }
    probe_pins_decay_sweep(NULL, &o);
}

static void cmd_pinchar(const char *cmd, char *arg)
{
    if (strcmp(cmd, "decay") == 0) {
        cmd_decay(arg);
    } else {
        int n = -1;
        next_opt_ints(arg, &n, NULL);
        probe_pins_characterise(n, probe_pin_matched_file());
    }
}

static bool next_int(char **p, int *out)
{
    while (**p == ' ') {
        (*p)++;
    }
    if (**p == '\0') {
        return false;
    }
    char *end = NULL;
    long v = strtol(*p, &end, 0);
    if (end == *p) {
        return false;
    }
    *p = end;
    *out = (int) v;
    return true;
}

static void cmd_identify(void)
{
    probe_report_board();
    probe_report_efuse();
    probe_emitf("{\"t\":\"scan\",\"note\":\"probing safe touch I2C pin pairs\"}");
    if (probe_scan_i2c() == 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no I2C touch found = likely "
                    "resistive (XPT2046 on SPI), which this scan cannot see\"}");
    }
}

/* The commands that are one call each, by name. */
static void c_run(char *a)       { (void) a; probe_flow_run(); }
static void c_discover(char *a)  { (void) a; probe_discover(); }
static void c_identify(char *a)  { (void) a; cmd_identify(); }
static void c_board(char *a)     { (void) a; probe_report_board(); }
static void c_efuse(char *a)     { (void) a; probe_report_efuse(); }
static void c_boards(char *a)    { (void) a; probe_report_boards(); }
static void c_findtouch(char *a) { (void) a; probe_find_touch_bus(); }
static void c_rescue(char *a)    { (void) a; probe_rescue_white(); }
static void c_findrst(char *a)   { (void) a; probe_find_reset(); }
static void c_bus(char *a)       { (void) a; probe_diagnose_bus(); }
static void c_refine(char *a)    { (void) a; probe_refine(); }
static void c_fingerprint(char *a) { probe_fingerprint(a); }   /* @req HW-34 */
static void c_rail(char *a)      { probe_rail_command(a); }   /* @req HW-79 */   // namecheck: ok PLAIN's handler shape
static void c_step(char *a)      { probe_step_command(a); }   /* @req HW-79 */   // namecheck: ok PLAIN's handler shape
static void c_expander(char *words) { probe_expander_command(words); }   /* @req HW-84 */   // namecheck: ok PLAIN's handler shape
static void c_touchrst(char *words) { probe_touch_reset_command(words); }   /* @req HW-85 */   // namecheck: ok PLAIN's handler shape
static void console_lamp(char *words) { probe_lamp_command(words); }   /* @req HW-86 */
static void console_draw(char *words) { probe_draw_command(words); }   /* @req HW-92 */
static void console_xpt2046(char *words) { probe_xpt2046_command(words); }   /* @req HW-87 */

/* @req HW-52. Which firmware and build answers, for the page's gate (WEB-28). */
static void console_hello(char *words)
{
    (void) words;
    char build[17], version[64];
    esp_app_get_elf_sha256(build, sizeof build);
    probe_emitf("{\"t\":\"hello\",\"fwk\":\"probe\",\"fw\":\"%s\",\"build\":\"%s\"}",
                jesc(version, sizeof version, esp_app_get_description()->version), build);
}

/* @req HW-80 */
static void c_i2cscan(char *words)   // namecheck: ok PLAIN's handler shape
{
    int sda = -1, scl = -1;
    if (!next_int(&words, &sda) || !next_int(&words, &scl)) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: i2cscan <sda> <scl>\"}");
        return;
    }
    probe_i2c_scan_pair(sda, scl);
}

static const struct {
    const char *name;
    void (*run)(char *arg);
} PLAIN[] = {
    {"run", c_run}, {"discover", c_discover}, {"identify", c_identify}, {"board", c_board},
    {"efuse", c_efuse}, {"boards", c_boards}, {"findtouch", c_findtouch}, {"rescue", c_rescue},
    {"findrst", c_findrst}, {"bus", c_bus}, {"refine", c_refine}, {"fingerprint", c_fingerprint}, {"rail", c_rail},
    {"i2cscan", c_i2cscan}, {"step", c_step}, {"expander", c_expander}, {"touchrst", c_touchrst},
    {"lamp", console_lamp}, {"draw", console_draw}, {"hello", console_hello}, {"xpt2046", console_xpt2046},
};

static bool plain_command(const char *cmd, char *arg)
{
    for (size_t i = 0; i < sizeof(PLAIN) / sizeof(PLAIN[0]); i++) {
        if (strcmp(cmd, PLAIN[i].name) == 0) {
            PLAIN[i].run(arg);
            return true;
        }
    }
    return false;
}

void probe_console_dispatch(const char *line, probe_sink_fn reply)
{
    probe_sink_fn saved = s_sink;
    if (reply) {
        s_sink = reply;
    }

    char buf[PROBE_LINE_MAX];
    strlcpy(buf, line, sizeof(buf));
    char *arg = buf;
    while (*arg && *arg != ' ') {
        arg++;
    }
    if (*arg) {
        *arg++ = '\0';
    }

    if (buf[0] == '\0') {
        /* blank line - a prompt, not an error */
    } else if (strcmp(buf, "help") == 0 || strcmp(buf, "?") == 0) {
        for (int i = 0; HELP[i]; i++) {
            probe_emitf("{\"t\":\"help\",\"cmd\":\"%s\"}", HELP[i]);
        }
    } else if (is_resync(buf)) {
        /* Reached here only when nothing is pending - a question would have
         * taken it off the queue first - so this says "idle, and here is what
         * to send". */
        probe_state_report();
    } else if (plain_command(buf, arg)) {
        /* done */
    } else if (strcmp(buf, "i2c") == 0) {
        int sda, scl;
        char *p = arg;
        if (next_int(&p, &sda) && next_int(&p, &scl)) {
            int n = probe_scan_i2c_pins(sda, scl);
            if (n < 0) {
                probe_emitf("{\"t\":\"err\",\"msg\":\"pins unusable on this chip\","
                            "\"sda\":%d,\"scl\":%d}", sda, scl);
            } else if (n == 0) {
                probe_emitf("{\"t\":\"note\",\"msg\":\"nothing answered\","
                            "\"sda\":%d,\"scl\":%d}", sda, scl);
            }
        } else if (probe_scan_i2c() == 0) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"nothing answered on any safe "
                        "candidate pair\"}");
        }
    } else if (strcmp(buf, "gpio") == 0) {
        int n, level;
        char *p = arg;
        bool force = (strncmp(arg, "force", 5) == 0);
        if (force) {
            p += 5;
        }
        if (next_int(&p, &n) && next_int(&p, &level) && force) {
            /* Explicitly asked for, so it is on the operator - but say so. */
            gpio_set_level(n, level ? 1 : 0);   /* latch before enabling */
            gpio_config_t cfg = {.pin_bit_mask = 1ULL << n, .mode = GPIO_MODE_OUTPUT};
            gpio_config(&cfg);
            gpio_set_level(n, level ? 1 : 0);
            probe_emitf("{\"t\":\"gpio\",\"pin\":%d,\"level\":%d,\"forced\":true,"
                        "\"note\":\"contention check skipped on request\"}",
                        n, level ? 1 : 0);
        } else if (next_int(&p, &n) && next_int(&p, &level)) {
            /* Driving is the one operation here that can destroy something.
             * Two outputs fighting over a pin is a short, not a glitch, so
             * measure before driving and refuse a contest. */
            int mv = -1;
            const char *st = probe_pin_is_dangerous(n) ? "reserved"
                                                       : probe_pin_observe(n, &mv);
            if (!strcmp(st, "reserved")) {
                probe_emitf("{\"t\":\"err\",\"msg\":\"refused: flash/PSRAM, console "
                            "or unbonded pin\",\"pin\":%d}", n);
            } else if (!strcmp(st, "busy")) {
                probe_emitf("{\"t\":\"err\",\"msg\":\"refused: a panel is up and may "
                            "be using this pin. Run: panel off\",\"pin\":%d}", n);
            } else if (strcmp(st, "free") != 0) {
                probe_emitf("{\"t\":\"err\",\"msg\":\"refused: measured as %s, so "
                            "something else is already driving it - two outputs on "
                            "one pin is a short, not a glitch\",\"pin\":%d,\"mv\":%d,"
                            "\"override\":\"gpio force <n> <0|1>\"}", st, n, mv);
            } else {
                gpio_set_level(n, level ? 1 : 0);   /* latch before enabling */
                gpio_config_t cfg = {.pin_bit_mask = 1ULL << n, .mode = GPIO_MODE_OUTPUT};
                gpio_config(&cfg);
                gpio_set_level(n, level ? 1 : 0);
                probe_emitf("{\"t\":\"gpio\",\"pin\":%d,\"level\":%d,\"was\":\"free\"}",
                            n, level ? 1 : 0);
            }
        } else {
            probe_emitf("{\"t\":\"err\",\"msg\":\"usage: gpio <n> <0|1>\"}");
        }
    } else if (strcmp(buf, "pins") == 0) {
        char *sp = strchr(arg, ' ');
        const probe_board_t *b = NULL;
        if (sp) {
            *sp++ = '\0';
            for (size_t i = 0; i < PROBE_BOARD_COUNT; i++) {
                if (strcmp(PROBE_BOARDS[i].id, sp) == 0) {
                    b = &PROBE_BOARDS[i];
                }
            }
        }
        if (arg[0] == '\0') {
            probe_emitf("{\"t\":\"err\",\"msg\":\"usage: pins <role> [board]\","
                        "\"roles\":\"backlight dc cs rst wr rd sck mosi miso "
                        "touch_sda touch_scl touch_int\"}");
        } else {
            probe_pins_suggest(arg, b);
        }
    } else if (strcmp(buf, "charac") == 0 || strcmp(buf, "decay") == 0) {
        cmd_pinchar(buf, arg);
    } else if (strcmp(buf, "observe") == 0) {
        int n = -1;
        if (next_opt_ints(arg, &n, NULL)) {
            int mv = -1;
            const char *st = probe_pin_observe(n, &mv);
            probe_emitf("{\"t\":\"observe\",\"pin\":%d,\"state\":\"%s\",\"mv\":%d}",
                        n, st, mv);
        } else {
            probe_pins_observe_all();
        }
    } else if (strcmp(buf, "match") == 0) {
        int sda, scl;
        char *p = arg;
        if (!(next_int(&p, &sda) && next_int(&p, &scl))
            && !probe_last_i2c_bus(&sda, &scl)) {
            probe_emitf("{\"t\":\"err\",\"msg\":\"no bus has answered yet - run "
                        "i2c or findtouch first, or give pins: match <sda> <scl>\"}");
        } else {
            probe_match_boards(sda, scl);
        }
    } else if (strcmp(buf, "findint") == 0) {
        int secs = 10;
        char *p = arg;
        next_int(&p, &secs);
        if (secs < 1 || secs > 60) {
            secs = 10;
        }
        probe_find_touch_int(secs);
    } else if (strcmp(buf, "panel") == 0) {
        if (strcmp(arg, "off") == 0) {
            probe_panel_down();
            probe_emitf("{\"t\":\"panel\",\"up\":false}");
        } else {
            probe_panel_test(arg);
        }
    } else if (strcmp(buf, "touch") == 0) {
        int secs = 20;
        char *p = arg;
        next_int(&p, &secs);
        if (secs < 1 || secs > 120) {
            secs = 20;
        }
        probe_touch_test(secs);
    } else {
        probe_emitf("{\"t\":\"err\",\"msg\":\"unknown command\",\"cmd\":\"%s\","
                    "\"note\":\"try help, or menu to be asked instead\"}", buf);
    }

    s_sink = saved;
}

/* ---- the interaction loop ---------------------------------------------- */

/* Shared by both reader tasks below - a UART0 byte and a native-USB byte
 * differ only in which driver call fetched them and whether they count as
 * UART0 evidence; assembling a line and deciding what to do with it is the
 * same either way, which is what jscpd flagged as a straight copy when this
 * was written out twice. */
static void feed_byte(char *line, size_t *len, uint8_t ch, bool is_uart0)
{
    if (ch == '\r') {
        return;
    }
    if (ch == '\n') {
        line[*len] = '\0';
        /* Trailing spaces are the difference between a command working and
         * a baffling "unknown command" after a paste. */
        while (*len && line[*len - 1] == ' ') {
            line[--*len] = '\0';
        }
        /* Printable only: a floating RX pin frames the odd byte, typed input never fails
         * this. An empty line (bare Enter) is deliberate and counts. */
        if (bfp_line_looks_typed(line)) {
            if (is_uart0) {
                s_uart0_input_seen = true;
            } else {
                s_usj_input_seen = true;   /* @req HW-34: con.usj */
            }
        }
        xQueueSend(s_lines, line, 0);
        *len = 0;
    } else if (*len < PROBE_LINE_MAX - 1) {
        line[(*len)++] = (char) ch;
    }
}

static void reader_task(void *arg)
{
    (void) arg;
    static char line[PROBE_LINE_MAX];
    size_t len = 0;

    for (;;) {
        uint8_t ch;
        if (uart_read_bytes(CTRL_UART, &ch, 1, portMAX_DELAY) == 1) {
            feed_byte(line, &len, ch, true);
        }
    }
}

#if SOC_USB_SERIAL_JTAG_SUPPORTED   /* native USB console */
/* The other channel - a board wired straight to the chip's native USB
 * (NM-EPD-420, TRMNL-OG-75, no bridge chip on UART0 at all) has no other
 * way for an operator to ever send this firmware anything. Feeds the same
 * s_lines queue: the dispatcher does not care which physical wire a
 * command arrived on. is_uart0 is always false here - input over this
 * channel proves nothing about whether a UART bridge exists, so it must
 * never relax the 19/20 reservation; only real UART0 evidence may do
 * that. */
static void reader_task_usb(void *arg)
{
    (void) arg;
    static char line[PROBE_LINE_MAX];
    size_t len = 0;

    for (;;) {
        uint8_t ch;
        if (usb_serial_jtag_read_bytes(&ch, 1, portMAX_DELAY) == 1) {
            feed_byte(line, &len, ch, false);
        }
    }
}
#endif

static void interaction_task(void *arg)
{
    /* Anything that asks a question must run *here*, not alongside. probe_ask
     * takes its answer off the same queue this loop dispatches from, so two
     * readers would race and an answer could be swallowed as a bad command. */
    void (*on_ready)(void) = (void (*)(void)) arg;
    if (on_ready) {
        on_ready();
    }
    char line[PROBE_LINE_MAX];
    for (;;) {
        if (pop_line(line, portMAX_DELAY)) {
            probe_console_dispatch(line, NULL);
        }
    }
}

void probe_console_start(void (*on_ready)(void))
{
    s_lines = xQueueCreate(QUEUE_DEPTH, PROBE_LINE_MAX);
    if (!s_lines) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"console queue alloc failed\"}");
        return;
    }
    if (uart_driver_install(CTRL_UART, 1024, 0, 0, NULL, 0) != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"console uart install failed\"}");
        return;
    }
    xTaskCreate(reader_task, "probe_rx", 3072, NULL, 5, NULL);
#if SOC_USB_SERIAL_JTAG_SUPPORTED   /* native USB console */
    /* Additive and allowed to fail quietly: UART0 above stays required,
     * this is the read half a native-USB-only board (NM-EPD-420,
     * TRMNL-OG-75) needs to be interactive at all - PROBING.md 3.3 has why
     * nothing else installs this driver today and why checking first is
     * free. */
    usb_serial_jtag_driver_config_t usb_cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    if (usb_serial_jtag_is_driver_installed()
        || usb_serial_jtag_driver_install(&usb_cfg) == ESP_OK) {
        xTaskCreate(reader_task_usb, "probe_rx_usb", 3072, NULL, 5, NULL);
    } else {
        probe_emitf("{\"t\":\"note\",\"msg\":\"native USB console input "
                    "unavailable - the port still shows output, but "
                    "commands must go over UART0\"}");
    }
#endif
    /* Discovery nests several frames deep - candidate scoring, then a stage,
     * then an ask - so this is sized for the whole chain rather than for the
     * loop itself. */
    xTaskCreate(interaction_task, "probe_ui", 10240, (void *) on_ready, 4, NULL);
}
/* @req end */
