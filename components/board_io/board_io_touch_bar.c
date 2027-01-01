/* @req HW-260. board_io_touch_bar.h's logic. */
#include "board_io_touch_bar.h"

enum {
    PRODUCT_NUMBER = 0x00, SYSTEM_STATUS = 0x10, SYSTEM_CONTROL = 0xC0,
    PRODUCT_RELEASE_USER_INTERFACE = 1106, PRODUCT_MOVEMENT_USER_INTERFACE = 1462,   /* order codes 00x and A0x */
    STATUS_RESET = 0x80, STATUS_CALIBRATION_ERROR = 0x40, STATUS_CALIBRATING = 0x20,
    STATUS_CHANNEL_0_TOUCH = 9,   /* channel n's touch bit is 9 + 2n */
    CONTROL_LOW_POWER = 0x10, CONTROL_EVENT_MODE = 0x80, CONTROL_RECALIBRATE = 0x04, CONTROL_SOFT_RESET = 0x02, CONTROL_ACKNOWLEDGE_RESET = 0x01,
    CALIBRATION_POLL_MILLISECONDS = 10,
};

/* The TRMNL X's three-zone bar as blocks of [first register, bytes, the bytes]: the values of usetrmnl/trmnl-firmware@5109f49b
 * lib/IQS323/IQS323_config_LP.h, in its order and System Control last. GPL-3.0, NOTICE. Not tried by us. */
static const uint8_t SETTINGS[] = {
    0x30, 20, 0x01, 0x04, 0x7F, 0x0C, 0x90, 0x13, 0xCF, 0x04, 0x0A, 0x03, 0x00, 0x00, 0x74, 0x17, 0x64, 0x00, 0x44, 0x64, 0xD9, 0x53,
    0x40, 20, 0x01, 0x01, 0x7F, 0x0C, 0x90, 0x13, 0xCF, 0x01, 0x0A, 0x03, 0x00, 0x00, 0xC4, 0x12, 0x64, 0x00, 0x47, 0x5E, 0xD6, 0x53,
    0x50, 20, 0x01, 0x02, 0x7F, 0x0C, 0x90, 0x13, 0xCF, 0x02, 0x0A, 0x03, 0x00, 0x00, 0x74, 0x17, 0x64, 0x00, 0x44, 0x5C, 0xA2, 0x4B,
    0x60, 8, 0x00, 0x00, 0x14, 0x44, 0x1B, 0x00, 0xC8, 0x00,
    0x70, 8, 0x00, 0x00, 0x14, 0x44, 0x1A, 0x00, 0xC8, 0x00,
    0x80, 8, 0x00, 0x00, 0x14, 0x44, 0x1A, 0x00, 0xC8, 0x00,
    0x90, 18, 0x0B, 0x00, 0x00, 0x14, 0xC8, 0x00, 0x00, 0x08, 0x07, 0x00, 0x52, 0x05, 0x30, 0x04, 0x72, 0x04, 0xB4, 0x04,
    0xA0, 14, 0x09, 0x00, 0x32, 0x00, 0x5E, 0x01, 0xF4, 0x01, 0x58, 0x02, 0x90, 0x01, 0xF4, 0x01,
    0xB0, 10, 0x02, 0x01, 0x0C, 0x0C, 0x00, 0x00, 0x02, 0x01, 0x14, 0x00,
    0xD0, 10, 0x00, 0x00, 0xC8, 0x00, 0x75, 0x75, 0x02, 0x18, 0x08, 0x0A,   /* events: touch only */
    SYSTEM_CONTROL, 12, CONTROL_LOW_POWER, 0x00, 0x10, 0x00, 0x3C, 0x00, 0x64, 0x00, 0xB8, 0x0B, 0xD0, 0x07,
};

/* Events Enable (datasheet appendix A, register 0xD3): bit 1 is the touch event, the one event that opens a window. It is the only
 * setting written for a bar without values of its maker. The datasheet gives no value for a bar's electrodes, ATI base or target, filters or thresholds, so those
 * stay as the chip starts them. */
static const uint8_t EVENTS_ENABLE = 0xD3, TOUCH_EVENT[2] = {0x02, 0x00};

static bool read_word(const board_io_touch_bar_t *bar, uint8_t register_address, uint16_t *value)
{
    uint8_t data[2];
    if (!bar->io.read(bar->io.context, register_address, data, sizeof data)) {
        return false;
    }
    *value = (uint16_t) (data[0] | data[1] << 8);
    return true;
}

static bool control(const board_io_touch_bar_t *bar, uint8_t bits)
{
    const uint8_t data[2] = {bits, 0};
    return bar->io.write(bar->io.context, SYSTEM_CONTROL, data, sizeof data);
}

static bool write_settings(const board_io_touch_bar_t *bar)
{
    for (size_t at = 0; at < sizeof SETTINGS; at += 2 + SETTINGS[at + 1]) {
        if (!bar->io.write(bar->io.context, SETTINGS[at], &SETTINGS[at + 2], SETTINGS[at + 1])) {
            return false;
        }
    }
    return true;
}

/* Settings revert at any reset, so a reset is made when the chip shows none, and acknowledged once they are written. */
static bool reset_and_configure(const board_io_touch_bar_t *bar, bool maker_settings)
{
    uint16_t status = 0;
    if (!read_word(bar, SYSTEM_STATUS, &status)) {
        return false;
    }
    if (!(status & STATUS_RESET)) {
        if (!control(bar, CONTROL_LOW_POWER | CONTROL_SOFT_RESET)) {
            return false;
        }
        bar->io.wait(bar->io.context, BOARD_IO_TOUCH_BAR_RESET_MILLISECONDS);
        if (!read_word(bar, SYSTEM_STATUS, &status) || !(status & STATUS_RESET)) {
            return false;
        }
    }
    return (maker_settings ? write_settings(bar) : bar->io.write(bar->io.context, EVENTS_ENABLE, TOUCH_EVENT, sizeof TOUCH_EVENT))
        && control(bar, CONTROL_LOW_POWER | CONTROL_ACKNOWLEDGE_RESET);
}

/* A chip whose reset is acknowledged opens no window while it calibrates (datasheet 8.4), so a read that fails is a poll more. */
static bool calibrate(const board_io_touch_bar_t *bar)
{
    uint16_t status = STATUS_CALIBRATING;
    if (!control(bar, CONTROL_LOW_POWER | CONTROL_RECALIBRATE)) {
        return false;
    }
    for (uint32_t waited = 0; status & STATUS_CALIBRATING; waited += CALIBRATION_POLL_MILLISECONDS) {
        if (waited >= BOARD_IO_TOUCH_BAR_CALIBRATION_MILLISECONDS) {
            return false;
        }
        bar->io.wait(bar->io.context, CALIBRATION_POLL_MILLISECONDS);
        if (!read_word(bar, SYSTEM_STATUS, &status)) {
            status = STATUS_CALIBRATING;
        }
    }
    return !(status & (STATUS_CALIBRATION_ERROR | STATUS_RESET));
}

bool board_io_touch_bar_start(board_io_touch_bar_t *bar, const board_io_registers_t *io, const uint8_t channels[BOARD_IO_TOUCH_BAR_ZONES],
                              bool maker_settings)
{
    uint16_t product = 0;
    *bar = (board_io_touch_bar_t) {.io = *io, .channel = {channels[0], channels[1], channels[2]}};
    return read_word(bar, PRODUCT_NUMBER, &product)
        && (product == PRODUCT_RELEASE_USER_INTERFACE || product == PRODUCT_MOVEMENT_USER_INTERFACE) && reset_and_configure(bar, maker_settings)
        && calibrate(bar) && control(bar, CONTROL_LOW_POWER | CONTROL_EVENT_MODE) && board_io_touch_bar_update(bar);
}

bool board_io_touch_bar_update(board_io_touch_bar_t *bar)
{
    uint16_t status = 0;
    if (!read_word(bar, SYSTEM_STATUS, &status) || (status & STATUS_RESET)) {
        bar->held = 0;
        return false;
    }
    bar->held = 0;
    for (int key = 0; key < BOARD_IO_TOUCH_BAR_ZONES; key++) {
        bar->held |= (uint8_t) ((status >> (STATUS_CHANNEL_0_TOUCH + 2 * bar->channel[key]) & 1u) << key);
    }
    return true;
}
