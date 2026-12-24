/* @req PLG-185. A user's LD2410 radar on the UART the board lends plugins: presence and the target's distance reach the
 * server as readings, and the RADAR verb reads or changes the gates and hold the radar stores. */
#include "plug.h"
#include "cap_control.h"
#include "cap_reading.h"
#include "cap_uart.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>

#include "ld2410.h"

#define PLUGIN_ID "ld2410-presence"
#define POLL_MS 100u      /* the radar reports about ten times a second; the ring holds several frames meanwhile */
#define SILENT_MS 3000    /* no frame this long: the radar is gone and its readings are dropped; above two unanswered steps */
_Static_assert(SILENT_MS > 2 * LD2410_REPLY_MS, "an exchange that waits out a step and its close is no silence");
#define READS_PER_TICK 8  /* a bound on one tick's work: 8 x 64 bytes, the grant's whole ring */

/* A request from the control task to the UI task, in one word so it is read whole: pending, write, gates, hold. */
#define REQUEST_PENDING (1u << 31)
#define REQUEST_WRITE (1u << 30)
static volatile uint32_t s_request;

static int32_t s_port;   /* the open handle, or the code cap_uart_open() refused with */
static ld2410_parser_t s_parser;
static ld2410_setup_t s_setup;
static ld2410_target_t s_target;
static int64_t s_frame_ms;   /* when the last report frame arrived */
static uint32_t s_frames;
static bool s_reporting;     /* the readings hold values from a frame */

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static void send(const uint8_t *bytes, size_t length)
{
    if (length && cap_uart_write(s_port, bytes, length, 0) != (int32_t) length) {
        printf("%s: the port took only part of a command\n", PLUGIN_ID);   /* the exchange then times out and closes */
    }
}

static void report(const ld2410_target_t *target)
{
    cap_reading_set("presence", target->state != 0);
    if (target->state) cap_reading_set("distance_cm", target->detection_centimetres);
    else cap_reading_clear("distance_cm");
    s_reporting = true;
}

static void start_requested(int64_t now, uint8_t *out, size_t room)
{
    uint32_t request = s_request;
    if (!(request & REQUEST_PENDING) || ld2410_setup_busy(&s_setup)) return;
    s_request = 0;
    const ld2410_settings_t want = {(uint8_t) (request >> 16 & 0xFu), (uint8_t) (request >> 20 & 0xFu), (uint16_t) request};
    send(out, ld2410_setup_begin(&s_setup, request & REQUEST_WRITE ? &want : NULL, now, out, room));
}

static void tick(void)
{
    uint8_t bytes[64], out[LD2410_COMMAND_MAX];
    int64_t now = now_ms();
    for (int chunk = 0; chunk < READS_PER_TICK; chunk++) {
        int32_t got = cap_uart_read(s_port, bytes, sizeof bytes, 0);
        for (int32_t index = 0; index < got; index++) {
            ld2410_target_t target;
            ld2410_answer_t answer;
            ld2410_kind_t kind = ld2410_feed(&s_parser, bytes[index], &target, &answer);
            if (kind == LD2410_TARGET) {
                s_target = target;
                s_frames++;
                s_frame_ms = now;
                report(&target);
            } else if (kind == LD2410_ANSWER) {
                s_frame_ms = now;   /* the radar answers instead of reporting while it is configured */
                send(out, ld2410_setup_next(&s_setup, &answer, now, out, sizeof out));
            }
        }
        if (got < (int32_t) sizeof bytes) break;
    }
    send(out, ld2410_setup_next(&s_setup, NULL, now, out, sizeof out));
    start_requested(now, out, sizeof out);
    /* configuration mode stops the reports, so silence then is not a lost radar */
    if (s_reporting && !ld2410_setup_busy(&s_setup) && now - s_frame_ms > SILENT_MS) {
        cap_reading_clear("presence");
        cap_reading_clear("distance_cm");
        s_reporting = false;
    }
}

static const char *result_name(ld2410_result_t result)
{
    static const char *const NAMES[] = {"idle", "busy", "read", "unchanged", "written", "failed"};
    return result < sizeof NAMES / sizeof NAMES[0] ? NAMES[result] : "?";
}

static void print_status(void)
{
    const ld2410_target_t target = s_target;
    printf("@@RADAR {\"port\":\"%s\",\"frames\":%lu,\"reporting\":%s,\"state\":%u,\"distance_cm\":%u,", cap_uart_error_name(s_port),
           (unsigned long) s_frames, s_reporting ? "true" : "false", target.state, target.detection_centimetres);
    printf("\"moving_cm\":%u,\"moving_energy\":%u,\"still_cm\":%u,\"still_energy\":%u,\"setup\":\"%s\"", target.moving_centimetres,
           target.moving_energy, target.still_centimetres, target.still_energy, result_name(s_setup.result));
    if (s_setup.have_known) {
        printf(",\"moving_gate\":%u,\"still_gate\":%u,\"hold_s\":%u", s_setup.have.moving_gate, s_setup.have.still_gate,
               s_setup.have.hold_seconds);
    }
    printf("}\n");
}

/* "SET <moving gate> <still gate> <hold s>" in range, as a request word; 0 when it is not. */
static uint32_t settings_request(const char *arguments)
{
    unsigned moving = 0, still = 0, hold = 0;
    char extra;
    if (sscanf(arguments, "SET %u %u %u %c", &moving, &still, &hold, &extra) != 3 || hold > 0xFFFFu) return 0;
    if (moving < LD2410_GATE_MIN || moving > LD2410_GATE_MAX || still < LD2410_GATE_MIN || still > LD2410_GATE_MAX) return 0;
    return REQUEST_PENDING | REQUEST_WRITE | still << 20 | moving << 16 | hold;
}

/* RADAR: the state. RADAR READ: ask the radar what it stores. RADAR SET <moving gate> <still gate> <hold s>: store it,
 * written only where the radar holds something else, since the radar keeps it across power loss. */
static bool verb(const char *line)
{
    if (strncmp(line, "RADAR", 5) != 0 || (line[5] != '\0' && line[5] != ' ')) return false;
    const char *arguments = line[5] ? line + 6 : "";
    uint32_t request = settings_request(arguments);
    if (!*arguments) {
        print_status();
    } else if (s_port <= 0) {
        printf("@@ERR RADAR port %s\n", cap_uart_error_name(s_port));
    } else if (s_request & REQUEST_PENDING || ld2410_setup_busy(&s_setup)) {
        printf("@@ERR RADAR busy\n");
    } else if (!strcmp(arguments, "READ")) {
        s_request = REQUEST_PENDING;
        printf("@@OK RADAR READ\n");
    } else if (request) {
        s_request = request;
        printf("@@OK RADAR SET\n");
    } else {
        printf("@@ERR RADAR wants READ or SET <moving gate %u-%u> <still gate %u-%u> <hold s 0-65535>\n", LD2410_GATE_MIN,
               LD2410_GATE_MAX, LD2410_GATE_MIN, LD2410_GATE_MAX);
    }
    return true;
}

static esp_err_t init(void)
{
    if (!cap_control_register("RADAR", verb)) return ESP_ERR_INVALID_STATE;
    const cap_uart_format_t format = {LD2410_BAUD, 8, 'N', 1};
    s_port = cap_uart_open(cap_uart_grant_for(PLUGIN_ID), &format);
    if (s_port <= 0) {
        printf("%s: no radar port: %s\n", PLUGIN_ID, cap_uart_error_name(s_port));   /* RADAR says it too */
        return ESP_OK;
    }
    plug_every(POLL_MS);
    return ESP_OK;
}

const plug_api_t ld2410_presence_api = {
    .init = init,
    .tick = tick,
};
