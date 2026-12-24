/* @req DEV-44 @req DEV-68 @req HW-172. The motion sensor a `part=` entry or the board file names, on its bus leased from
 * board_io (HW-159), asked by the UI task on every pass; how it is held and whether it is moved go into the reading table
 * (DEV-67), and up/env is sent at once when either changes. Its state is allocated when it is declared and answers: a panel
 * without one holds a pointer. */
#include "panel.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "board_io_motion.h"
#include "esp_log.h"
#include "i2c_part.h"
#include "panel_gesture.h"
#include "reading.h"
#include "sdkconfig.h"

#if CONFIG_BOARD_IO_MOTION
/* The motion sensors this image drives, by the chip a `part=` entry names. */
static const struct {
    board_io_part_chip_t chip;
    const char *name;
    bool (*open)(board_io_motion_t *motion, i2c_master_dev_handle_t device);
} SENSORS[] = {
#if CONFIG_BOARD_IO_MOTION_BMI270
    {BOARD_IO_PART_BMI270, "BMI270", board_io_motion_open},
#endif
#if CONFIG_BOARD_IO_MOTION_LSM6DS
    {BOARD_IO_PART_LSM6DS, "LSM6DS3TR-C", board_io_motion_lsm6ds_open},
#endif
#if CONFIG_BOARD_IO_MOTION_QMI8658
    {BOARD_IO_PART_QMI8658, "QMI8658", board_io_motion_qmi8658_open},
#endif
#if CONFIG_BOARD_IO_MOTION_ICM42670
    {BOARD_IO_PART_ICM42670, "ICM-42607-P", board_io_motion_icm42670_open},
#endif
#if CONFIG_BOARD_IO_MOTION_KXTJ3
    {BOARD_IO_PART_KXTJ3, "KXTJ3", board_io_motion_kxtj3_open},
#endif
#if CONFIG_BOARD_IO_MOTION_BMA530
    {BOARD_IO_PART_BMA530, "BMA530", board_io_motion_bma530_open},
#endif
};

typedef struct {
    i2c_part_t part;   /* first, as i2c_part_open() wants */
    board_io_motion_t motion;
    reading_t *moved, *orientation;
    int32_t moving, way;   /* what they hold */
    bool wired_wide;
} state_t;

_Static_assert(READING_PORTRAIT == (int) BOARD_IO_MOTION_PORTRAIT && READING_LANDSCAPE == (int) BOARD_IO_MOTION_LANDSCAPE
               && READING_PORTRAIT_FLIPPED == (int) BOARD_IO_MOTION_PORTRAIT_FLIPPED && READING_LANDSCAPE_FLIPPED == (int) BOARD_IO_MOTION_LANDSCAPE_FLIPPED
               && READING_FACE_UP == (int) BOARD_IO_MOTION_FACE_UP && READING_FACE_DOWN == (int) BOARD_IO_MOTION_FACE_DOWN,
               "board_io_motion names the ways up in the reading table's order");

static state_t *s_state;

static bool moved(bool resting, uint32_t now_milliseconds)
{
    state_t *state = s_state;
    uint32_t milligravity = board_io_motion_moved(&state->motion, now_milliseconds);
    if (milligravity && resting) ESP_LOGI("motion", "moved %u mg", (unsigned) milligravity);
    int32_t moving = board_io_motion_moving(&state->motion, now_milliseconds);
    board_io_motion_orientation_t way = board_io_motion_orientation(board_io_motion_facing(&state->motion), state->wired_wide);
    int32_t orientation = way == BOARD_IO_MOTION_UNKNOWN ? READING_NONE : (int32_t) way;
    if (moving != state->moving || orientation != state->way) {
        state->moving = moving;
        state->way = orientation;
        reading_store(state->moved, moving);
        reading_store(state->orientation, orientation);
        panel_gesture_notify();   /* the transport publishes up/env now */
    }
    return milligravity != 0 && resting;
}

void motion_sensor_open(const panel_config_t *config)
{
    const char *parts = board_io_part_source(config->parts, panel_config_board_parts(config->id), BOARD_IO_MOTION_CHIPS);
    if (!parts) return;
    state_t *state = NULL;
    size_t sensor = 0;
    for (; !state && sensor < sizeof SENSORS / sizeof SENSORS[0]; sensor++) {
        state = i2c_part_open(sizeof *state, parts, SENSORS[sensor].chip, true, config->touch_sda, config->touch_scl);
    }
    if (!state) return;
    const char *name = SENSORS[sensor - 1].name;
    if (!SENSORS[sensor - 1].open(&state->motion, state->part.device)) {
        i2c_part_warn(state->part.part.address, "the motion sensor does not answer as the chip named, or does not start");
        i2c_part_close(&state->part);
        return;
    }
    state->moved = reading_claim(&READING_MOVED);
    state->orientation = reading_claim(&READING_ORIENTATION);
    state->moving = state->way = READING_NONE;
    state->wired_wide = config->width > config->height;
    s_state = state;
    panel_motion_set(moved);
    ESP_LOGI("motion", "%s at 0x%02x: motion over %d mg lights a dimmed screen", name, state->part.part.address, BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY);
}
#endif
#endif
