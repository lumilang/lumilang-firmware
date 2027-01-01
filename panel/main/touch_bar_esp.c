/* @req HW-260 @req HW-172. The IQS323 touch bar a `part=` entry or the board file names, on the touch pair leased from board_io
 * (HW-159): its three zones are panel_keys.c's keys, read on the key clock only when RDY is low. Only in an image built with
 * CONFIG_BOARD_IO_TOUCH_BAR; its state is allocated when it is declared and answers. */
#include "panel.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "sdkconfig.h"
#ifdef CONFIG_BOARD_IO_TOUCH_BAR
#include "board_io_id.h"
#include "board_io_touch_bar.h"
#include "esp_log.h"
#include "i2c_part.h"

#define RESTART_MILLISECONDS 5000   /* a bar that does not start again is asked at most this often */
#define RESTARTS_MAX 3              /* then it is left off until the panel restarts: each try blocks the key clock */

static const char *TAG = "touch_bar";

typedef struct {
    i2c_part_t part;   /* first, as i2c_part_open() wants */
    board_io_touch_bar_bus_t bus;
    board_io_touch_bar_t bar;
    uint8_t channels[BOARD_IO_TOUCH_BAR_ZONES];
    bool maker_settings;   /* the TRMNL X by its own id; `trmnl_x_datasheet` starts the bar with the touch event alone */
    bool running;
    uint8_t failed_restarts;
    uint32_t restarted_milliseconds;
} state_t;

static state_t *s_state;

int touch_bar_open(const panel_config_t *config)
{
    const char *parts = board_io_part_source(config->parts, panel_config_board_parts(config->id), BOARD_IO_PART_BIT(BOARD_IO_PART_IQS323));
    if (!parts) return 0;
    state_t *state = i2c_part_open(sizeof *state, parts, BOARD_IO_PART_IQS323, true, config->touch_sda, config->touch_scl);
    if (!state) return 0;
    state->bus = (board_io_touch_bar_bus_t) {state->part.device, state->part.part.pins[BOARD_IO_PART_INTERRUPT]};
    for (int key = 0; key < BOARD_IO_TOUCH_BAR_ZONES; key++) state->channels[key] = (uint8_t) state->part.part.values[key];
    state->maker_settings = board_io_id_equal("trmnl_x", config->id);
    if (!board_io_touch_bar_open(&state->bar, &state->bus, state->channels, state->maker_settings)) {
        i2c_part_warn(state->part.part.address, "no IQS323 answers, or its calibration fails");
        i2c_part_close(&state->part);
        return 0;
    }
    state->running = true;
    s_state = state;
    ESP_LOGI(TAG, "IQS323 at 0x%02x, RDY on GPIO %d: three zones are keys", state->part.part.address, state->bus.ready_pin);
    return BOARD_IO_TOUCH_BAR_ZONES;
}

/* A restart blocks the key clock for the reset and calibration, a second or more; the chip resets only after a fault. */
void touch_bar_poll(uint32_t now_milliseconds)
{
    state_t *state = s_state;
    if (state->running) {
        if (!board_io_touch_bar_ready(&state->bus) || board_io_touch_bar_update(&state->bar)) return;
        ESP_LOGW(TAG, "the bar reset or did not answer: starting it again");
        state->running = false;
        state->restarted_milliseconds = now_milliseconds - RESTART_MILLISECONDS;
    }
    if (state->failed_restarts >= RESTARTS_MAX || now_milliseconds - state->restarted_milliseconds < RESTART_MILLISECONDS) return;
    state->restarted_milliseconds = now_milliseconds;
    state->running = board_io_touch_bar_open(&state->bar, &state->bus, state->channels, state->maker_settings);
    state->failed_restarts = state->running ? 0 : (uint8_t) (state->failed_restarts + 1);
    if (!state->running) ESP_LOGE(TAG, "the bar does not start (%d of %d tries)", state->failed_restarts, RESTARTS_MAX);
}

bool touch_bar_held(int key)
{
    return s_state->bar.held >> key & 1u;
}
#endif
#endif
