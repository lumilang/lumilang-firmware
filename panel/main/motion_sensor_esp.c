/* @req DEV-44 @req HW-172. The BMI270 a `part=` entry or the board file names, on the touch pair leased from board_io
 * (HW-159), asked by the UI task on every pass. Its state is allocated when it is declared and answers: a panel without one
 * holds a pointer. */
#include "panel.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "board_io_motion.h"
#include "esp_log.h"
#include "i2c_part.h"
#include "panel_gesture.h"
#include "sdkconfig.h"

#if CONFIG_BOARD_IO_MOTION
typedef struct {
    i2c_part_t part;   /* first, as i2c_part_open() wants */
    board_io_motion_t motion;
} state_t;

static state_t *s_state;

static bool moved(bool resting, uint32_t now_milliseconds)
{
    uint32_t milligravity = board_io_motion_moved(&s_state->motion, resting, now_milliseconds);
    if (milligravity) ESP_LOGI("motion", "moved %u mg", (unsigned) milligravity);
    return milligravity != 0;
}

void motion_sensor_open(const panel_config_t *config)
{
    const char *parts = board_io_motion_parts(config->parts, panel_config_board_parts(config->id));
    if (!parts) return;
    state_t *state = i2c_part_open(sizeof *state, parts, BOARD_IO_PART_BMI270, true, config->touch_sda, config->touch_scl);
    if (!state) return;
    if (!board_io_motion_open(&state->motion, state->part.device)) {
        i2c_part_warn(state->part.part.address, "no BMI270 answers, or takes its configuration");
        i2c_part_close(&state->part);
        return;
    }
    s_state = state;
    panel_motion_set(moved);
    ESP_LOGI("motion", "BMI270 at 0x%02x: motion over %d mg lights a dimmed screen", state->part.part.address, BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY);
}
#else
void motion_sensor_open(const panel_config_t *config)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    const board_io_part_t *part = board_io_part_find(entries, board_io_part_parse(config->parts, entries), BOARD_IO_PART_BMI270);
    if (part) i2c_part_warn(part->address, "this image is built without the BMI270 driver");
}
#endif
#endif
