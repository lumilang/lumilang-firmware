/* @req DEV-42 @req HW-172 @req HW-226. The relays, the RGB or WS2812 LED and the buzzer a setup line's `out=` declares: boot policy, commands, the restore
 * rule and its coalesced NVS write. The decisions are pure logic over `panel_outputs_io_t`, so panel/test/test_panel_outputs.c
 * runs them with a fake pin driver and a fake NVS; panel_outputs_esp.c is the hardware half. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board_io_out.h"

#define PANEL_OUTPUTS_WRITE_INTERVAL_MS 60000   /* restore keeps its state in NVS at most this often */
#define PANEL_OUTPUTS_RELAY_INTERVAL_MS 500     /* a relay changes at most this often; the last command settles */
#define PANEL_OUTPUTS_PWM_HZ 5000               /* an RGB LED's PWM, over 4 kHz so a camera sees no flicker */
#define PANEL_OUTPUTS_PWM_FULL 256              /* the duty that holds the pin on: LEDC's 8-bit timer reaches 1 << 8 */
#define PANEL_OUTPUTS_REPORT_BYTES 640          /* four members and the counters always fit */
#define PANEL_OUTPUTS_TONE_HZ 2700              /* a buzzer command's tone when it names none */
#define PANEL_OUTPUTS_TONE_MS 200               /* and its length */
#define PANEL_OUTPUTS_TONE_MS_MAX 10000         /* the longest; a lost stop never leaves a buzzer sounding */

typedef enum {
    PANEL_OUTPUTS_CAUSE_POWER_ON,
    PANEL_OUTPUTS_CAUSE_DEEP_SLEEP,
    PANEL_OUTPUTS_CAUSE_PLANNED,   /* a restart the panel asked for: update, user, setup */
    PANEL_OUTPUTS_CAUSE_FAULT,     /* a panic, a watchdog, a brownout, the EN pin or anything else unknown */
} panel_outputs_cause_t;

/* esp_reset_reason() as an int, and whether panel_restart_planned() marked the restart. */
panel_outputs_cause_t panel_outputs_cause(int reset_reason, bool restart_planned);

typedef struct {
    bool    on;
    uint8_t red, green, blue, brightness;   /* an RGB LED's colour and brightness; a relay keeps only `on` */
} panel_outputs_state_t;

typedef enum { PANEL_OUTPUTS_START_OFF, PANEL_OUTPUTS_START_ON, PANEL_OUTPUTS_START_RESTORED } panel_outputs_start_t;
typedef enum {
    PANEL_OUTPUTS_WHY_NONE, PANEL_OUTPUTS_WHY_CRASH, PANEL_OUTPUTS_WHY_BATTERY, PANEL_OUTPUTS_WHY_BAD_POLICY
} panel_outputs_why_t;

typedef struct {
    void *context;
    void (*pin_level)(void *context, int pin, int level);        /* the level the pin drives; the pin may still be an input */
    void (*pin_output)(void *context, int pin);                  /* the pin turns to an output */
    bool (*pwm_attach)(void *context, int channel, int pin, uint32_t duty);   /* the pin becomes a PWM output at `duty` */
    void (*pwm_duty)(void *context, int channel, uint32_t duty);
    bool (*store_read)(void *context, void *bytes, size_t size);
    bool (*store_write)(void *context, const void *bytes, size_t size);
    bool (*battery_low)(void *context);                          /* a battery panel below its floor */
    void (*changed)(void *context);                              /* an output moved: say so */
#if BOARD_IO_OUT_BUZZER_LINKED
    bool (*sound)(void *context, int pin, int level, unsigned frequency);   /* the buzzer sounds `frequency`, or is silent for 0 */
#endif
#if BOARD_IO_OUT_WS2812_LINKED
    bool (*pixel_show)(void *context, int pin, const uint8_t colour[3]);   /* a WS2812 on `pin` shows red, green, blue */
#endif
} panel_outputs_io_t;

typedef struct {
    uint32_t retained, unknown_name, bad_command, rate_limited, bad_policy;
} panel_outputs_counters_t;

typedef struct {
    board_io_out_t        entry;
    char                  name[BOARD_IO_OUT_NAME];
    panel_outputs_state_t state;          /* what the pins show */
    panel_outputs_state_t target;         /* what was last commanded; differs from `state` while a relay waits out its interval */
    panel_outputs_state_t stored;         /* what the NVS image holds */
    int64_t               changed_ms;     /* a relay's last change */
    uint8_t               start, why;     /* panel_outputs_start_t and panel_outputs_why_t */
    int8_t                first_channel;  /* an RGB LED's first PWM channel */
#if BOARD_IO_OUT_BUZZER_LINKED
    uint16_t              frequency;      /* a buzzer's tone, and when it falls silent */
    int64_t               silent_ms;
#endif
} panel_outputs_output_t;

typedef struct {
    const panel_outputs_io_t *io;
    int                       count;
    panel_outputs_output_t    output[BOARD_IO_OUT_MAX];
    uint32_t                  signature;  /* the entries as the NVS image knows them; another line ignores the image */
    int64_t                   written_ms;
    panel_outputs_counters_t  counters;
} panel_outputs_t;

typedef enum {
    PANEL_OUTPUTS_APPLIED, PANEL_OUTPUTS_DEFERRED, PANEL_OUTPUTS_RETAINED, PANEL_OUTPUTS_UNKNOWN_NAME, PANEL_OUTPUTS_BAD
} panel_outputs_result_t;

/* Parse `text`, then bring every output to its boot state before anything else runs: levels set before the pins turn to
 * outputs. The count, or -1 when the line is refused (nothing is driven). `first_pwm_channel` is the first of the three
 * LEDC channels an RGB LED takes. */
int panel_outputs_start(panel_outputs_t *outputs, const panel_outputs_io_t *io, const char *text,
                        panel_outputs_cause_t cause, int first_pwm_channel, int64_t now_ms);

/* One command `{"on":true,"rgb":[r,g,b],"br":n}` for `name`; a buzzer's is `{"hz":n,"ms":n}`, which sounds once, and
 * `{"on":false}` silences it. A retained one is ignored, and so is one for a name the line
 * does not declare; a wrong type or a value out of range refuses it whole; each is counted. */
panel_outputs_result_t panel_outputs_command(panel_outputs_t *outputs, const char *name, const char *json, bool retained,
                                             int64_t now_ms);

/* Due work: a relay's settled command, the NVS write. Milliseconds until the next, or -1 when nothing waits. */
int64_t panel_outputs_poll(panel_outputs_t *outputs, int64_t now_ms);

/* Before a restart the panel planned: the commanded state is written now. */
void panel_outputs_flush(panel_outputs_t *outputs, int64_t now_ms);

/* The retained `up/out` document; its length, or -1 when it did not fit or no output is declared. */
int panel_outputs_report(const panel_outputs_t *outputs, char *out, size_t size);
