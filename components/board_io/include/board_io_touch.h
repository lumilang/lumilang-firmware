/* @req HW-64. Capacitive touch controllers on I2C, opened the same way by the panel and the probe. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board_io.h"
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_lcd_touch.h"

typedef struct {
    /* The controller's frame, before the swap: esp_lcd_touch mirrors against these maxima, then swaps. */
    int      x_max, y_max;
    bool     swap_xy, mirror_x, mirror_y;
    int      reset_gpio, interrupt_gpio;   /* -1 = none; a GT911's INT selects its address during reset */
    uint16_t address;                      /* 0: the controller's default */
    uint32_t clock_hz;                     /* 0: the controller's default */
    int      timeout_ms;                   /* 0: the IO driver's default */
    uint16_t avoid_address;                /* @req HW-67: another part decodes it (a CH422G's 0x38); 0 none */
    void    *driver_data;                  /* the driver's own config (a GT911's address); NULL: none */
} board_io_touch_t;

/* @req HW-66. The CHSC6x as an esp_lcd_touch driver (board_io_chsc6x.c), at 0x2E. */
#define BOARD_IO_CHSC6X_ADDRESS 0x2E
esp_err_t board_io_touch_new_chsc6x(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config,
                                    esp_lcd_touch_handle_t *out);

/* @req HW-123. The id byte of an opened CST816-family part (board_io_cst816_variant, board_io_cst816_identified). */
esp_err_t board_io_cst816_read_id(esp_lcd_panel_io_handle_t io, uint8_t *id);

/* The 7-bit address a family's driver dials when the board names none. */
uint16_t board_io_touch_address(board_io_touch_kind_t kind);

/* A touch driver's constructor, as every esp_lcd_touch component spells it. */
typedef esp_err_t (*board_io_touch_create_t)(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config,
                                             esp_lcd_touch_handle_t *touch);

/* One driver, given its I2C framing and constructor, so a firmware links only the drivers it names; on failure
 * nothing is left open. `io` may be NULL. */
esp_err_t board_io_touch_attach(i2c_master_bus_handle_t bus, esp_lcd_panel_io_i2c_config_t io_config,
                                board_io_touch_create_t create, const board_io_touch_t *config,
                                esp_lcd_touch_handle_t *touch, esp_lcd_panel_io_handle_t *io);

/* One controller by family (every family's driver is linked); on failure nothing is left open. `io` may be NULL. */
esp_err_t board_io_touch_try(i2c_master_bus_handle_t bus, board_io_touch_kind_t kind, const board_io_touch_t *config,
                             esp_lcd_touch_handle_t *touch, esp_lcd_panel_io_handle_t *io);

/* @req HW-123. One family opened by name, as the probe's touch test does: `board_io_touch_try`, and a GT911 that is
 * silent at `config->address` (0: 0x5D) once more at the other of 0x14/0x5D with no reset and no INT, since its address
 * is latched by whatever INT did during a reset the board may not have. On failure nothing is left open. */
esp_err_t board_io_touch_open_kind(i2c_master_bus_handle_t bus, board_io_touch_kind_t kind, const board_io_touch_t *config,
                                   esp_lcd_touch_handle_t *touch, esp_lcd_panel_io_handle_t *io);

/* @req HW-123. The id an open part answers with, -1 when it has none or it was unreadable: a CST816's id register
 * byte, a GT911's 911. `identified`: 1 when it is the part `claimed` names, 0 when not, -1 for a family with no id. */
int board_io_touch_identity(board_io_touch_kind_t kind, esp_lcd_panel_io_handle_t io, const char *claimed, int *identified);

/* board_io_touch_tries()'s chain: the named controller first at `config->address` (a name is evidence, the
 * address is what answers), then the others, then a GT911 on its other address, where one with no INT can sit
 * after a cold start. Only the first attempt resets. `clock_hz`, the board's touch bus clock (0: each driver's
 * default), applies to every try. Each refusal is logged. The kind that answered, UNKNOWN when none did. */
board_io_touch_kind_t board_io_touch_open_any(i2c_master_bus_handle_t bus, board_io_touch_kind_t named,
                                              const board_io_touch_t *config, uint32_t clock_hz,
                                              esp_lcd_touch_handle_t *touch);
