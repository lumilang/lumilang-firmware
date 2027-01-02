/*
 * The console UART reader, and the bench's verbs that push a document, a
 * state or a theme in or stand for a condition: LUMILANG, APPSCRIPT, FSTATE, FTHEME, DTEST,
 * OTASIM and HOLDRAM. Every other verb is ctrl_channel.c's, on every backend. These stay behind PANEL_SIM because the
 * product already has their path, the server, and their buffers are most of
 * this file's .bss. QEMU has no touch controller, so the host drives the
 * pointer through this line protocol too. @req LAB-13 @req DEV-10
 */
#include "sim_control.h"
#include "control_hand.h"
#include "ctrl_channel.h"
#include "display_test.h"
#include "doc_guard.h"

#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_imath.h"
#include "ota_screen.h"
#include "plug_view.h"
#include "panel.h"
#include "panel_time.h"
#include "hex_text.h"
#include "esp_crt_bundle.h"
#include "plug.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "sim";

/* The console UART. Commands arrive here; logs go out the same way. */
#define CTRL_UART       UART_NUM_0
#define RX_BUF_SIZE     8192
/* The longest line the control channel can carry, from the target via plugc.
 * A device property, not a plugin's: the reader is core, and a reader too
 * small for a command carrying a payload would discard its tail rather than
 * fail - the silent-truncation class of bug this channel has produced once
 * already. 6144 is the floor, which is what a LumiLang document wants. */
#ifndef SIM_LINE_MAX
#define SIM_LINE_MAX    6144
#endif

/* PSRAM holds the console line and the document, so a bench with it takes the largest corpus document (200 KB minified) at no internal-RAM cost. */
#define CONSOLE_LINE_PSRAM_BYTES 262144
static char *s_doc;
static size_t s_line_max = SIM_LINE_MAX;
static char s_state_json[1024];
static volatile bool s_doc_ready;
#if PANEL_PYTHON
static char *s_script;   /* APPSCRIPT: what runs beside the next LUMILANG, as a Python app's. @req PLG-130 */
#endif
static char s_theme[1024];           /* a theme message, as dn/lumilang/theme carries it */
static volatile bool s_theme_ready;

/* Push a document in and render it, timing the build. The reply names what
 * was built - node count, size classes, and the properties and types it did
 * not understand - which is the report half of DEV-5; it does not name the
 * widgets themselves, which is the half that is not met.
 *
 * `ignored_props` is here because an old firmware does not REFUSE a document
 * written against a newer style vocabulary - it ignores the keys it has never
 * heard of and draws something plausible. A face styled with UI-26's arc keys
 * on an image built before them comes out as a grey default gauge that still
 * looks like a clock, and no picture and no widget tree says so. This counter
 * is the only thing that does, and the host render tier has always printed
 * it; without it here the one tier that actually boots could not ask.
 * @req DEV-2
 * @req DEV-5
 * @req UI-26 */
static void run_lumilang(void)
{
    s_doc_ready = false;
    lumilang_report_t r;
    /* The bench's push stands for a server's, so it meets the same guard (SEC-22). */
    uint64_t id = lumilang_fnv64(LUMILANG_FNV64_BASIS, s_doc, strlen(s_doc));
#if PANEL_PYTHON
    char *script = s_script;
    s_script = NULL;
    if (script) id = lumilang_fnv64(id, script, strlen(script));   /* the same screen with another script is another app */
#endif
    if (!doc_guard_admit(id)) {
        printf("@@LUMILANG {\"ok\":false,\"err\":\"barred\"}\n");
#if PANEL_PYTHON
        free(script);
#endif
        fflush(stdout);
        return;
    }
    int64_t t0 = esp_timer_get_time();
    esp_err_t err = lumilang_load(s_doc, s_state_json[0] ? s_state_json : NULL, &r);
    int64_t us = esp_timer_get_time() - t0;
    if (err == ESP_OK) doc_guard_rendered();
#if PANEL_PYTHON
    if (err == ESP_OK && script) lumilang_python_script(script, strlen(script));
    free(script);
#endif

    if (err != ESP_OK) {
        printf("@@LUMILANG {\"ok\":false,\"err\":\"%s\"}\n", esp_err_to_name(err));
        fflush(stdout);
        return;
    }
    printf("@@LUMILANG {\"ok\":true,\"nodes\":%d,\"build_us\":%lld,"
           "\"classes\":\"%s\",\"unknown_types\":%d,\"ignored_props\":%d,\"depth\":%d}\n",
           r.nodes, (long long) us, r.classes, r.unknown_types,
           r.ignored_props, r.depth);
    fflush(stdout);
}

/* A server's theme onto the screen up, timed to the end of the redraw it
 * causes; "null" is a cleared retain. @req UI-61 */
static void run_theme(void)
{
    s_theme_ready = false;
    plug_doc_t *msg = NULL;
    plug_doc_err_t err = {0};
    if (strcmp(s_theme, "null")) {
        plug_doc_reader_t *r = plug_doc_read_begin();
        if (r) plug_doc_read(r, s_theme, strlen(s_theme));
        if (!r || !(msg = plug_doc_read_end(r, &err))) {
            printf("@@THEME {\"ok\":false,\"why\":\"%s\"}\n", err.why ? err.why : "no_memory");
            fflush(stdout);
            return;
        }
    }
    char *report = malloc(1536);
    if (!report) {
        plug_doc_free(msg);
        printf("@@THEME {\"ok\":false,\"why\":\"no_memory\"}\n");
        fflush(stdout);
        return;
    }
    int64_t t0 = esp_timer_get_time();
    lumilang_theme_view(msg, report, 1536);
    printf("@@THEME {\"ok\":true,\"us\":%lld,\"report\":%s}\n", (long long) (esp_timer_get_time() - t0), report);
    fflush(stdout);
    free(report);
}

/* The strong definition of the hook ctrl_channel.c declares weak. Reached only
 * on an image that carries this file, which is an image built for the bench. */
void sim_control_service(void)
{
    if (s_doc_ready) {
        run_lumilang();
    }
    if (s_theme_ready) {
        run_theme();
    }
}

/* Takes every free internal DMA block larger than `block` B and keeps it. */
static void take_larger(size_t block)
{
    for (size_t largest; (largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)) > block;) {
        while (largest > block && !heap_caps_malloc(largest, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)) largest -= largest / 64 + 4;
        if (largest <= block) return;   /* nothing above <block> could be taken */
    }
}

/* HOLDRAM <block> <holes>: stands for apps that hold internal RAM until the next restart, leaving about <holes> free
 * blocks of <block> B and none larger. @req OTA-23 */
static void hold_ram(const char *arguments)
{
    char *rest = NULL;
    size_t block = strtoul(arguments, &rest, 10);
    int holes = atoi(rest), made = 0;
    void *hole[32];
    for (; made < holes && made < 32; made++) {
        hole[made] = heap_caps_malloc(block, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        heap_caps_malloc(block, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);   /* held: keeps a hole from joining the next */
    }
    take_larger(block);
    while (made) heap_caps_free(hole[--made]);
    take_larger(block);   /* a hole beside a free fragment joins it */
    printf("@@HOLDRAM free=%u largest=%u\n", (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
           (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    fflush(stdout);
}

/* OTASIM begin|pct N|fail: an update's calls around its write, without one, so the bench measures the clear. @req OTA-14 */
static bool ota_step(const char *step)
{
    static bool claimed;   /* fail gives back only the claim begin took */
    if (!strcmp(step, "begin")) {
        if (claimed || !(claimed = panel_ota_claim())) return false;
        printf("@@OTASIM {\"cleared\":%s}\n", ota_screen_begin() ? "true" : "false");
    } else if (!strncmp(step, "pct ", 4) && claimed) {
        ota_screen_progress(atoi(step + 4));
        printf("@@OK OTASIM\n");
    } else if (!strcmp(step, "fail") && claimed) {
        ota_screen_failed("asked to fail from the console");
        panel_ota_release();
        claimed = false;
        printf("@@OK OTASIM\n");
    } else {
        return false;
    }
    fflush(stdout);
    return true;
}

/* The bench's finger: asked on the console task, read on the UI task, one at a time. */
enum { FINGER_NONE, FINGER_ASKED, FINGER_DOWN };
#define FINGER_MS 150
static struct { int32_t x, y; volatile int stage; uint32_t until; } s_finger;

bool sim_finger_read(lumilang_sample_t *sample)
{
    if (s_finger.stage == FINGER_ASKED) {
        s_finger.until = sample->ms + FINGER_MS;
        s_finger.stage = FINGER_DOWN;
    }
    if (s_finger.stage != FINGER_DOWN) return false;
    if ((int32_t) (sample->ms - s_finger.until) > 0) {
        s_finger.stage = FINGER_NONE;
        sample->x = s_finger.x;   /* a touch controller reports where the finger lifted: a release elsewhere is no click */
        sample->y = s_finger.y;
        printf("@@FINGEREND\n");
        fflush(stdout);
        return false;
    }
    *sample = (lumilang_sample_t) { .x = s_finger.x, .y = s_finger.y, .ms = sample->ms, .down = true };
    return true;
}

static bool finger_ask(const char *args)
{
    int x, y;
    if (sscanf(args, "%d %d", &x, &y) != 2) printf("@@ERR FINGER x y\n");
    else {
        s_finger.x = x, s_finger.y = y;
        s_finger.stage = FINGER_ASKED;
        printf("@@OK FINGER %d %d\n", x, y);
    }
    return true;
}

/* @req SEC-63 @req SEC-65. The conditions a test sets that a board never has: the hand rule on or off, a certificate
 * authority of the test's own among the public ones, and the clock set as though an answer had set it. None is
 * in a board image; test_bench_press_out.py holds their names out of each. */
static bool bench_verb(const char *line)
{
    if (strncmp(line, "HANDGATE", 8) == 0 && (line[8] == '\0' || line[8] == ' ')) {
        if (line[8] == ' ') hand_gate_set(line[9] == '1');
        printf("@@OK HANDGATE %d\n", hand_gate_on());
        return true;
    }
    if (strncmp(line, "TESTCA ", 7) == 0) {   /* the hex of a bundle in esp_crt_bundle's layout, kept for good */
        size_t hex = strlen(line + 7), bytes = hex / 2;
        uint8_t *bundle = malloc(bytes ? bytes : 1);
        bool good = bundle && hex_decode(line + 7, hex, bundle, bytes) && esp_crt_bundle_set(bundle, bytes) == ESP_OK;
        printf(good ? "@@OK TESTCA %u\n" : "@@ERR TESTCA\n", (unsigned) bytes);
        return true;
    }
#if PANEL_PYTHON
    if (strncmp(line, "APPSCRIPT ", 10) == 0) {
        size_t hex = strlen(line + 10), bytes = hex / 2;
        free(s_script);
        s_script = calloc(1, bytes + 1);
        bool good = s_script && hex_decode(line + 10, hex, (uint8_t *) s_script, bytes);
        printf(good ? "@@OK APPSCRIPT %u\n" : "@@ERR APPSCRIPT\n", (unsigned) bytes);
        return true;
    }
#endif
    if (strncmp(line, "CLOCKSET ", 9) == 0) {
        panel_time_bench_set(atoll(line + 9));
        printf("@@OK CLOCKSET\n");
        return true;
    }
    return false;
}

/* Likewise: the verbs offered before the plugin registry gets a look. */
bool sim_control_verb(const char *line)
{
    if (strncmp(line, "DTEST ", 6) == 0) {   /* @req UI-118: the bench starts a mode; a board image has no such verb */
        static const char *const NAMES[] = {"align", "motion", "colour", "burst", "ghost", "light", "off"};
        _Static_assert(sizeof(NAMES) / sizeof(NAMES[0]) == DISPLAY_TEST_MODES + 1, "a name for every mode, then off");
        for (int mode = 0; mode <= DISPLAY_TEST_MODES; mode++) {
            if (strcmp(line + 6, NAMES[mode]) == 0) {
                display_test_request((display_test_mode_t) mode);
                printf("@@OK DTEST\n");
                return true;
            }
        }
        printf("@@ERR DTEST align|motion|colour|burst|ghost|light|off\n");
        return true;
    }
    if (strncmp(line, "FINGER ", 7) == 0) return finger_ask(line + 7);   /* @req SEC-63 */
    if (bench_verb(line)) return true;
    if (strncmp(line, "OTASIM ", 7) == 0) {
        if (!ota_step(line + 7)) printf("@@ERR OTASIM begin|pct N|fail: begin while no update runs, the others after it\n");
        return true;
    }
    if (strncmp(line, "HOLDRAM ", 8) == 0) {
        hold_ram(line + 8);
        return true;
    }
    if (strncmp(line, "FSTATE ", 7) == 0) {
        snprintf(s_state_json, sizeof(s_state_json), "%s", line + 7);
        printf("@@OK FSTATE\n");
        return true;
    }
    if (strncmp(line, "FTHEME ", 7) == 0) {
        snprintf(s_theme, sizeof(s_theme), "%s", line + 7);
        s_theme_ready = true;
        return true;
    }
    if (strncmp(line, "LUMILANG ", 9) == 0) {
        snprintf(s_doc, s_line_max, "%s", line + 9);
        s_doc_ready = true;
        return true;
    }
    return false;
}

/* @req LAB-1 */
static void reader_task(void *arg)
{
    char *line = (char *) arg;
    size_t len = 0;

    for (;;) {
        uint8_t ch;
        int n = uart_read_bytes(CTRL_UART, &ch, 1, portMAX_DELAY);
        if (n != 1) {
            continue;
        }
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            if (len < s_line_max) {
                line[len] = '\0';
                if (!panel_setup_feed(line)) {   /* the door, never over MQTT */
                    ctrl_feed(line);
                }
            }
            len = 0;
        } else if (len < s_line_max - 1) {
            line[len++] = (char) ch;
        } else if (len == s_line_max - 1) {
            /* Dropping the rest in silence would deliver a shorter command
             * than was sent, which for a base64 payload is a shorter payload -
             * the exact failure a payload-carrying verb must not suffer. Say so,
             * and poison the line so it cannot be acted on. */
            printf("@@ERR line over %d characters, discarded\n", (int) s_line_max - 1);
            line[0] = '\0';
            len = s_line_max;   /* swallow the remainder until newline */
        }
    }
}

esp_err_t sim_control_init(void)
{
    /* Attach the driver to the console UART for RX. Log output keeps going
     * through the VFS path, so both directions share the one serial socket. */
    esp_err_t err = uart_driver_install(CTRL_UART, RX_BUF_SIZE, 0, 0, NULL, 0);
    if (err != ESP_OK) {
        return err;
    }

    /* 6 KB is comfortable for the harness verbs, which touch nothing deeper
     * than the widget tree. The network verbs call into lwIP on this stack -
     * getaddrinfo and connect() are not shallow - so a set carrying them gets
     * more. Measured the hard way: 6 KB overflowed on the first TCPOPEN. */
#ifdef PLUG_AGENT_NET
    const uint32_t stack = 10240;
#else
    const uint32_t stack = 6144;
#endif
    char *line = heap_caps_malloc(CONSOLE_LINE_PSRAM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (line) {
        s_doc = heap_caps_malloc(CONSOLE_LINE_PSRAM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_line_max = CONSOLE_LINE_PSRAM_BYTES;
    } else {
        line = malloc(SIM_LINE_MAX);
        s_doc = malloc(SIM_LINE_MAX);
    }
    if (!line || !s_doc) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(reader_task, "sim_ctrl", stack, line, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "console reader ready (LUMILANG/FSTATE, and every verb in "
                  "ctrl_channel.c)");
    return ESP_OK;
}
