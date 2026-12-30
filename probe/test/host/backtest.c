/* The console harness: the probe's console commands against a simulated board (truths.c).
 *   backtest console TRUTH NEEDLES CMD...   each run's transcript checked for the needles the Makefile names
 *   backtest golden TRUTH                   the console the page's hello and fingerprint sections draw (HW-34)
 *   backtest lcdtrace TRUTH CMD...          the esp_lcd calls those commands made, as text (HW-97)
 *   backtest serve TRUTH                    one console line per stdin line, each record on stdout as printed (WEB-34)
 * @req HW-79 @req HW-34 @req WEB-34 */
#define _GNU_SOURCE
#include <poll.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lcd_trace.h"
#include "panel_map.h"
#include "probe.h"
#include "sim.h"
#include "simop.h"
#include "truths.h"

static char s_notes[2048];
static int s_writes_before_consent = -1;   /* i2cbus_writes(-1) when expander.go was asked, else -1 */

/* SIM_AGAIN=N: the first N lamp.lit questions are answered "again" (HW-86).
 * SIM_ANSWERS=id=value,id=value: each entry answers the next question of that id once, in order (HW-111). */
static int s_again_left;
static char s_scripted[512];
static int s_scripted_used[24];

static int scripted_option(const char *id, const probe_option_t *list, size_t count)
{
    char *save, *copy = strdup(s_scripted);
    int found = -1, entry = 0;
    for (char *item = strtok_r(copy, ",", &save); item && found < 0; item = strtok_r(NULL, ",", &save), entry++) {
        char *value = strchr(item, '=');
        if (!value || strncmp(item, id, (size_t) (value - item)) || id[value - item] || s_scripted_used[entry]) {
            continue;
        }
        for (size_t at = 0; at < count; at++) {
            if (!strcmp(list[at].value, value + 1)) {
                found = (int) at;
                s_scripted_used[entry] = 1;
            }
        }
    }
    free(copy);
    return found;
}

static int again_hook(const char *id, const char *question, const void *options, size_t count, const char *honest, int index, int flags, int question_index)
{
    (void) question; (void) honest; (void) flags; (void) question_index;
    const probe_option_t *list = options;
    int scripted = scripted_option(id, list, count);
    if (scripted >= 0) {
        return scripted;
    }
    for (size_t at = 0; at < count && s_again_left > 0 && !strcmp(id, "lamp.lit"); at++) {
        if (!strcmp(list[at].value, "again")) {
            s_again_left--;
            return (int) at;
        }
    }
    return index;
}

static void again_from_environment(void)
{
    s_again_left = getenv("SIM_AGAIN") ? atoi(getenv("SIM_AGAIN")) : 0;
    snprintf(s_scripted, sizeof s_scripted, "%s", getenv("SIM_ANSWERS") ? getenv("SIM_ANSWERS") : "");
    memset(s_scripted_used, 0, sizeof s_scripted_used);
    op_ask_hook = s_again_left || s_scripted[0] ? again_hook : NULL;
}

static int ask_noting_writes(const char *id, const char *question, int ui, const void *options, size_t count, int timeout_ms)
{
    if (!strcmp(id, "expander.go")) {
        s_writes_before_consent = (int) i2cbus_writes(-1);
    }
    return sim_op_ask(id, question, ui, options, count, timeout_ms);
}

void sim_note(const char *what, const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    size_t used = strlen(s_notes);
    snprintf(s_notes + used, sizeof(s_notes) - used, "%s: %s; ", what, line);
}

static bool truth_by_id(const char *id, truth_t *out)
{
    return truth_rail_board(id, out) || truth_esp32p4_rail_board(id, out) || truth_i2c_case(id, out) || truth_expander_case(id, out)
           || truth_console_pins_case(id, out) || truth_fingerprint_profile(id, out);
}

static void setup(const truth_t *truth, void (*sink)(const char *line))
{
    world_reset(truth);
    op_cfg = (op_cfg_t) {.k = -1};
    op_reset();
    probe_emit_set(sink);
    probe_ask_set((probe_ask_fn) ask_noting_writes);
    probe_handoff_init();
    probe_console_start(NULL);
    sim_advance_us(1000);
}

/* Every `|`-separated needle is in `text`; each one missing is printed. */
static bool needles_in(const char *text, const char *id, const char *needles)
{
    bool everything = true;
    for (const char *at = needles; *at; at += strcspn(at, "|"), at += (*at == '|')) {
        char needle[256];
        snprintf(needle, sizeof needle, "%.*s", (int) strcspn(at, "|"), at);
        if (!strstr(text, needle)) {
            printf("  %-4s transcript lacks %s\n", id, needle);
            everything = false;
        }
    }
    return everything;
}

static jmp_buf *s_reset_target;

void simulated_board_reset(void)
{
    if (s_reset_target) {
        longjmp(*s_reset_target, 1);
    }
}

/* The data bytes written after an address byte, per address, as `0x38:1,0x20:2`; "none" for no byte. */
static void writes_text(char *out, size_t size)
{
    size_t used = 0;
    snprintf(out, size, "none");
    for (int address = 0; address < 128 && used + 12 < size; address++) {
        if (i2cbus_writes(address)) {
            used += (size_t) snprintf(out + used, size - used, "%s0x%02X:%u", used ? "," : "", address, i2cbus_writes(address));
        }
    }
}

/* @req HW-117. Pins still holding a pull when the commands end. */
static int pulls_left(void)
{
    int count = 0;
    for (int gpio = 0; gpio < 49; gpio++) {
        count += g_gpio.pull[gpio] != GP_NONE;
    }
    return count;
}

/* One console command; a board reset under it ends it there and runs what the probe runs at boot. @req HW-84 */
static void dispatch_until_reset(const char *command)
{
    jmp_buf target;
    s_reset_target = &target;
    if (setjmp(target)) {
        s_reset_target = NULL;
        i2cbus_reset();
        i2c_buses_reset();
        probe_emitf("{\"t\":\"sim\",\"msg\":\"the board reset\"}");
        probe_expander_boot();
        return;
    }
    probe_console_dispatch(command, NULL);
    i2c_buses_note();   /* a bus a command leaves up, a panel's expander among them */
    s_reset_target = NULL;
}

/* One JSON string field of a record, up to its closing quote; empty when absent. */
static void record_field(const char *record, const char *key, char *out, size_t size)
{
    char opening[24];
    snprintf(opening, sizeof opening, "\"%s\":\"", key);
    const char *at = strstr(record, opening);
    at = at ? at + strlen(opening) : "";
    snprintf(out, size, "%.*s", (int) strcspn(at, "\""), at);
}

/* @req WEB-111. A record on stdout as the probe prints it. At an open question what the glass shows goes to stderr, for the person
 * at the desk and never for the page; the answer comes back over stdin like any other line. */
static void serve_sink(const char *line)
{
    char id[64], question[256], value[64];
    sim_op_sink(line);
    printf("%s\n", line);
    record_field(line, "id", id, sizeof id);
    if (!strncmp(line, "{\"t\":\"ask\"", 10) && strstr(line, "\"opts\":[")) {
        record_field(line, "q", question, sizeof question);
        scene_t scene = world_look(2000);
        fprintf(stderr, "@@SEEN %s %s\n", id, op_answer(id, question, &scene, NULL, 0));
    } else if (!strncmp(line, "{\"t\":\"answer\"", 13)) {
        record_field(line, "value", value, sizeof value);
        op_answered(id, value);
        fprintf(stderr, "@@CLOSED %s\n", id);
    }
}

#define CONSOLE_LINE_KEPT 95   /* console.c's PROBE_LINE_MAX less its terminator: the reader drops the rest of a line */
#define TYPED_POLL_MS 20

static char s_typed[8192];
static size_t s_typed_used;
static bool s_typed_ended;

/* The first whole line typed so far, cut and trimmed as console.c's feed_byte does. */
static bool typed_already(char *out, size_t size)
{
    char *newline = memchr(s_typed, '\n', s_typed_used);
    if (!newline) {
        return false;
    }
    size_t taken = (size_t) (newline - s_typed), kept = strcspn(s_typed, "\r\n");
    kept = kept > CONSOLE_LINE_KEPT ? CONSOLE_LINE_KEPT : kept;
    while (kept && s_typed[kept - 1] == ' ') {
        kept--;
    }
    snprintf(out, size, "%.*s", (int) kept, s_typed);
    s_typed_used -= taken + 1;
    memmove(s_typed, newline + 1, s_typed_used);
    return true;
}

/* Reads what the host sent within `milliseconds`; the board's clock moves with the wall's, so a question times out when it would. */
static void typed_wait(int milliseconds)
{
    struct pollfd input = {.fd = STDIN_FILENO, .events = POLLIN};
    if (poll(&input, 1, milliseconds) > 0) {
        ssize_t count = read(STDIN_FILENO, s_typed + s_typed_used, sizeof s_typed - s_typed_used);
        s_typed_ended = count <= 0;
        s_typed_used += count > 0 ? (size_t) count : 0;
    } else if (milliseconds) {
        sim_advance_us((uint64_t) milliseconds * 1000u);
    }
}

static bool typed_line(char *out, size_t size, uint32_t wait_ms)
{
    uint64_t deadline = sim_now_us() + (uint64_t) wait_ms * 1000u;
    typed_wait(0);
    while (!typed_already(out, size)) {
        if (s_typed_ended && wait_ms != portMAX_DELAY && sim_now_us() < deadline) {
            sim_advance_us(deadline - sim_now_us());   /* nobody left to answer: the question runs out */
        }
        if (s_typed_ended || sim_now_us() >= deadline) {
            return false;
        }
        typed_wait(TYPED_POLL_MS);
    }
    return true;
}

static int serve(void)
{
    char line[CONSOLE_LINE_KEPT + 1];
    probe_emit_set(serve_sink);
    probe_ask_set(NULL);   /* the firmware's own asker */
    sim_typed_line = typed_line;
    while (typed_line(line, sizeof line, portMAX_DELAY)) {
        dispatch_until_reset(line);
    }
    return 0;
}

/* The page's reading of a board (tools/fpflow.js begin() and collected()). */
static int golden(void)
{
    static const char *const PAGE[] = {"hello", "fingerprint silicon", "fingerprint pins", "fingerprint decay", "fingerprint i2c"};
    for (size_t step = 0; step < sizeof PAGE / sizeof PAGE[0]; step++) {
        dispatch_until_reset(PAGE[step]);
    }
    fputs(op_transcript(), stdout);
    return op_log.tx_truncated;
}

/* @req HW-97. The esp_lcd calls the commands made, as the golden streams hold them. */
static int trace(int argc, char **argv)
{
    for (int command = 3; command < argc; command++) {
        dispatch_until_reset(argv[command]);
    }
    fputs(lcd_trace_text(), stdout);
    return 0;
}

/* @req HW-112. Every expected display id row cites the datasheet it is printed in: document, version and page. */
static int id_rows(void)
{
    const char *sources[16];
    int count = probe_display_id_sources(sources, 16), cited = 0;
    for (int row = 0; row < count && row < 16; row++) {
        bool ok = sources[row] && strstr(sources[row], "datasheet") && strstr(sources[row], " V") && strstr(sources[row], " p.");
        cited += ok;
        if (!ok) {
            printf("display id row %d cites no datasheet, version and page: %s\n", row, sources[row] ? sources[row] : "(none)");
        }
    }
    printf("display id rows: %d of %d cited\n", cited, count);
    return count > 0 && cited == count ? 0 : 1;
}

typedef enum { RUN_USAGE, RUN_CONSOLE, RUN_GOLDEN, RUN_SERVE, RUN_TRACE } run_mode_t;

static run_mode_t run_mode(int argc, char **argv)
{
    if (argc >= 5 && !strcmp(argv[1], "console")) {
        return RUN_CONSOLE;
    }
    if (argc >= 4 && !strcmp(argv[1], "lcdtrace")) {
        return RUN_TRACE;
    }
    if (argc == 3 && !strcmp(argv[1], "golden")) {
        return RUN_GOLDEN;
    }
    return argc == 3 && !strcmp(argv[1], "serve") ? RUN_SERVE : RUN_USAGE;
}

/* A record the page reads needs the build its chip calibrates with: bfp_adc.c picks the scheme at compile time. */
static bool built_for(const truth_t *truth)
{
#if CONFIG_IDF_TARGET_ESP32
    bool classic = true;
#else
    bool classic = false;
#endif
    if ((truth->chip == PL_CHIP_ESP32) == classic) {
        return true;
    }
    fprintf(stderr, "backtest: %s needs the %s build (make TARGET=%s)\n", truth->id, classic ? "esp32s3" : "esp32", classic ? "esp32s3" : "esp32");
    return false;
}

/* Each command against the truth, then the transcript and what the run did to the hardware, searched for the needles. */
static int console_run(int argc, char **argv)
{
    g_hal_drives = 0;
    again_from_environment();
    for (int command = 4; command < argc; command++) {
        dispatch_until_reset(argv[command]);
    }
    char *seen = NULL, written[160], edges[2048], driven[160], epd[640], asked[1024], ever[160], strong[160], pads[160], i2c[320];   /* the transcript and what the run did to the simulated hardware */
    writes_text(written, sizeof written);
    pin_edges_text(edges, sizeof edges);
    pins_left_driven_text(driven, sizeof driven);
    epd_text(epd, sizeof epd);
    asked_state_text(asked, sizeof asked);
    pins_ever_driven_text(ever, sizeof ever);
    pins_ever_strong_text(strong, sizeof strong);
    pads_off_default_text(pads, sizeof pads);
    i2c_drive_text(i2c, sizeof i2c);
    if (asprintf(&seen, "%s\nhal_drives=%u\ni2c_writes=%s\nwrites_before_consent=%d\npulls_left=%d\npin_edges=%s\npins_left_driven=%s\nepd_frames=%s\nasked_state=%s\npins_ever_driven=%s\npins_ever_strong=%s\npads_off_default=%s\nclock_bits_over=%d\nexpander_ops=%s\ntouch_i2c=%s\ni2c_ma=%s\n", op_transcript(), g_hal_drives,
                 written, s_writes_before_consent, pulls_left(), edges, driven, epd, asked, ever, strong, pads, clock_bits_over(), expander_operations_text(), touch_script_log(), i2c) < 0) {
        return 2;
    }
    bool ok = needles_in(seen, argv[2], argv[3]);
    bool asked_strong = false;
    for (int command = 4; command < argc; command++) {
        asked_strong = asked_strong || strstr(argv[command], "at=firmware");
    }
    if (pin_strong_unreserved() >= 0 && !asked_strong) {   /* @req HW-8: every case of every suite, whichever file drove the pin */
        printf("  %-4s drove %s above 5 mA with no picture at the panel's settings asked for\n", argv[2], strong);
        ok = false;
    }
    if (pin_i2c_strong() >= 0) {   /* @req HW-8: every case of every suite */
        printf("  %-4s used I2C above 10 mA: %s\n", argv[2], i2c);
        ok = false;
    }
    if (!ok) {
        fputs(seen, stdout);
    }
    free(seen);
    printf("console %s: %s\n", argv[2], ok ? "ok" : "FAILED");
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    truth_t truth;
    if (argc == 2 && !strcmp(argv[1], "idrows")) {
        return id_rows();
    }
    run_mode_t mode = run_mode(argc, argv);
    if (mode == RUN_USAGE || !truth_by_id(argv[2], &truth)) {
        fprintf(stderr, "usage: backtest console TRUTH NEEDLES CMD... | lcdtrace TRUTH CMD... | golden TRUTH | serve TRUTH | idrows\n");
        return 2;
    }
    if (mode != RUN_CONSOLE && mode != RUN_TRACE && !built_for(&truth)) {
        return 2;
    }
    setup(&truth, sim_op_sink);
    if (mode == RUN_TRACE) {
        return trace(argc, argv);
    }
    if (mode != RUN_CONSOLE) {
        return mode == RUN_SERVE ? serve() : golden();
    }
    return console_run(argc, argv);
}
