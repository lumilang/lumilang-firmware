/* @req DEV-44 @req HW-172. The BMI270 or LSM6DS3TR-C a `part=` entry or the board file names, on the touch pair leased from
 * board_io (HW-159), asked by the UI task on every pass. Its state is allocated when it is declared and answers: a panel without
 * one holds a pointer. */
#include "panel.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "board_io_motion.h"
#include "esp_log.h"
#include "i2c_part.h"
#include "panel_gesture.h"
#include "sdkconfig.h"

#if !CONFIG_BOARD_IO_MOTION_BMI270
/* A BMI270 that `parts` declares, in an image built without its driver. */
static void warn_unbuilt(const char *parts)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    const board_io_part_t *part = board_io_part_find(entries, board_io_part_parse(parts, entries), BOARD_IO_PART_BMI270);
    if (part) i2c_part_warn(part->address, "this image is built without the BMI270 driver");
}
#endif

#if CONFIG_BOARD_IO_MOTION
typedef struct {
    i2c_part_t part;   /* first, as i2c_part_open() wants */
    board_io_motion_t motion;
} state_t;

static state_t *s_state;

static bool woken(uint32_t milligravity)
{
    if (milligravity) ESP_LOGI("motion", "moved %u mg", (unsigned) milligravity);
    return milligravity != 0;
}

#if CONFIG_BOARD_IO_MOTION_BMI270
static bool moved(bool resting, uint32_t now_milliseconds)
{
    return woken(board_io_motion_moved(&s_state->motion, resting, now_milliseconds));
}
#endif

#if CONFIG_BOARD_IO_MOTION_LSM6DS
static bool lsm6ds_moved(bool resting, uint32_t now_milliseconds)
{
    return woken(board_io_motion_lsm6ds_moved(&s_state->motion, resting, now_milliseconds));
}
#endif

/* The sensor of `chip` that `parts` names, started by `open` and polled by `poll`: its state, or NULL when `parts` names none
 * or it does not start (then `why` is logged). */
static state_t *sensor_open(const panel_config_t *config, const char *parts, board_io_part_chip_t chip, const char *why,
                            bool (*open)(board_io_motion_t *, i2c_master_dev_handle_t), wake_motion_poll_t poll)
{
    state_t *state = i2c_part_open(sizeof *state, parts, chip, true, config->touch_sda, config->touch_scl);
    if (!state) return NULL;
    if (!open(&state->motion, state->part.device)) {
        i2c_part_warn(state->part.part.address, why);
        i2c_part_close(&state->part);
        return NULL;
    }
    s_state = state;
    panel_motion_set(poll);
    return state;
}

void motion_sensor_open(const panel_config_t *config)
{
    const char *parts = board_io_part_source(config->parts, panel_config_board_parts(config->id), BOARD_IO_MOTION_CHIPS);
    if (!parts) return;
    const state_t *state;
#if CONFIG_BOARD_IO_MOTION_LSM6DS
    state = sensor_open(config, parts, BOARD_IO_PART_LSM6DS, "no LSM6DS3TR-C answers, or finishes its reset", board_io_motion_lsm6ds_open,
                        lsm6ds_moved);
    if (state) {
        ESP_LOGI("motion", "LSM6DS3TR-C at 0x%02x: motion over %d mg lights a dimmed screen", state->part.part.address, BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY);
    }
#endif
#if CONFIG_BOARD_IO_MOTION_BMI270
    state = sensor_open(config, parts, BOARD_IO_PART_BMI270, "no BMI270 answers, or takes its configuration", board_io_motion_open, moved);
    if (state) {
        ESP_LOGI("motion", "BMI270 at 0x%02x: motion over %d mg lights a dimmed screen", state->part.part.address, BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY);
    }
#else
    warn_unbuilt(parts);
#endif
}
#else
void motion_sensor_open(const panel_config_t *config)
{
    warn_unbuilt(config->parts);
}
#endif
#endif
