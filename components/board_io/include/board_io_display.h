/* @req HW-64. The display buses and controller drivers the panel and the probe both bring up. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "board_io.h"
#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "soc/soc_caps.h"

/* ---- SPI: SPI2_HOST, mode 0, 8-bit commands and parameters ---- */

typedef struct {
    int    sclk, mosi, miso;      /* -1 = not wired */
    size_t max_transfer;
} board_io_spi_bus_t;

typedef struct {
    int cs, dc;
    int pclk_hz, queue_depth;
    esp_lcd_panel_io_color_trans_done_cb_t on_done;   /* NULL: register later, or never */
} board_io_spi_io_t;

esp_err_t board_io_spi_bus_open(const board_io_spi_bus_t *bus);
void      board_io_spi_bus_close(void);
esp_err_t board_io_spi_io_open(const board_io_spi_io_t *config, esp_lcd_panel_io_handle_t *io);

/* ---- QSPI: SPI2_HOST four data lines, 32-bit commands (HW-68) ---- */

typedef struct {
    int    sclk;
    int    data[4];               /* D0..D3 */
    size_t max_transfer;
} board_io_qspi_bus_t;

typedef struct {
    int cs;
    int pclk_hz, spi_mode, queue_depth;
} board_io_qspi_io_t;

esp_err_t board_io_qspi_bus_open(const board_io_qspi_bus_t *bus);
esp_err_t board_io_qspi_io_open(const board_io_qspi_io_t *config, esp_lcd_panel_io_handle_t *io);
/* The SPI mode a QSPI controller samples in: 3 for the AXS15231B, else 0 (its drivers' own configs). */
int board_io_qspi_mode(board_io_panel_kind_t kind);
/* An AMOLED controller that takes only windows starting and ending on even pixels. */
bool board_io_even_windows(board_io_panel_kind_t kind);

/* ---- i80 (8080 parallel) ---- */

#if SOC_LCD_I80_SUPPORTED
typedef struct {
    int        wr, dc;
    const int *data;              /* data_width pins, D0 first */
    int        data_width;
    size_t     max_transfer;
} board_io_i80_bus_t;

typedef struct {
    int  cs;
    int  pclk_hz, queue_depth;
    bool dc_data_low;             /* D/C low marks data, high a command: the inverted wiring */
    bool pclk_neg, swap_bytes;
    esp_lcd_panel_io_color_trans_done_cb_t on_done;
} board_io_i80_io_t;

esp_err_t board_io_i80_bus_open(const board_io_i80_bus_t *config, esp_lcd_i80_bus_handle_t *bus);
esp_err_t board_io_i80_io_open(esp_lcd_i80_bus_handle_t bus, const board_io_i80_io_t *config,
                               esp_lcd_panel_io_handle_t *io);
#endif

/* ---- a controller driver on an SPI or i80 panel IO ---- */

typedef struct {
    esp_lcd_panel_io_handle_t io;
    int    reset_gpio;            /* -1 = none */
    bool   bgr;
    size_t buffer_pixels;         /* ILI9488's RGB666 staging buffer; 0 lets the driver choose */
    bool   quad;                  /* the IO is QSPI (HW-68) */
} board_io_panel_args_t;

typedef esp_err_t (*board_io_panel_create_t)(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out);

/* One driver an image carries. An image lists only the ones it links, so a driver it never
 * names costs it no flash. */
typedef struct {
    board_io_panel_kind_t   kind;
    board_io_panel_create_t create;
} board_io_panel_driver_t;

/* `kind`'s entry in `drivers`, or NULL when this image carries no driver for it. */
const board_io_panel_driver_t *board_io_panel_driver(const board_io_panel_driver_t *drivers, int count,
                                                     board_io_panel_kind_t kind);

esp_err_t board_io_create_ili9341(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out);
esp_err_t board_io_create_ili9488(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out);
/* The ILI9488's IPS init table: a white screen on that glass is the documented symptom of the other (LovyanGFX #863). */
esp_err_t board_io_create_ili9488_ips(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out);
esp_err_t board_io_create_st7789(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out);
esp_err_t board_io_create_st7796(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out);
esp_err_t board_io_create_gc9a01(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out);
esp_err_t board_io_create_st7735(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out);
/* @req HW-68. Each with its driver's own default init; no board's init override is known yet. */
esp_err_t board_io_create_axs15231b(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out);
esp_err_t board_io_create_sh8601(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out);
esp_err_t board_io_create_co5300(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out);

/* The six sync figures RGB and DPI timings name alike, in pixel clocks and lines. */
typedef struct {
    int hsync_pulse, hsync_back, hsync_front;
    int vsync_pulse, vsync_back, vsync_front;
} board_io_sync_t;

/* ---- RGB: the host restates every frame; an ST7701 gets its 3-wire init first ---- */

#if SOC_LCD_RGB_SUPPORTED
typedef struct {
    const char *controller;       /* as the board names it */
    int  width, height;
    int  pclk_hz;
    board_io_sync_t sync;
    bool hsync_idle_low, vsync_idle_low, de_idle_high, pclk_neg;
    int  de, vsync, hsync, pclk;
    const int *data;              /* 16 pins */
    const int *init_spi;          /* cs, sck, sda of the controller's init bus */
    const char *board;            /* board id: picks an ST7701 sequence (HW-89) */
    const struct st7701_port *init_port;   /* the init bus on expander pins; NULL: init_spi's GPIOs */
    int  bounce_lines;            /* already bounded by board_io_rgb_bounce_lines() */
    bool restart_vsync;           /* restart the GDMA every VSYNC (HW-31) */
} board_io_rgb_t;

/* Two PSRAM framebuffers, reset and init done. ESP_ERR_NO_MEM, said, when PSRAM cannot hold them. */
esp_err_t board_io_rgb_open(const board_io_rgb_t *config, esp_lcd_panel_handle_t *panel);
#endif

/* ---- MIPI-DSI (ESP32-P4) ---- */

#if SOC_MIPI_DSI_SUPPORTED
typedef struct {
    const char *controller;       /* as the board names it */
    const char *board;            /* board id: picks a measured init override */
    int  width, height;
    int  lanes, lane_mbps;
    int  ldo_channel, ldo_millivolts;   /* the PHY's on-chip LDO; channel 0 = none */
    int  pclk_hz;
    board_io_sync_t sync;
    int  reset_gpio;
    bool bgr;
} board_io_dsi_t;

/* LDO, DSI bus, DBI channel (*command_io, the panel's to keep), the controller's init and two cleared DPI
 * framebuffers. ESP_ERR_NOT_SUPPORTED, said, for a controller with no DSI driver here. */
esp_err_t board_io_dsi_open(const board_io_dsi_t *config, esp_lcd_panel_handle_t *panel,
                            esp_lcd_panel_io_handle_t *command_io);

/* Called once a flushed area is in the framebuffer; from an ISR, or from inside draw_bitmap where the CPU copied. */
typedef void (*board_io_dsi_copied_t)(void *context);

/* @req HW-93. draw_bitmap's copy into the framebuffer, turned by board_io_dsi_copy_turn()'s degrees: by the PPA,
 * by the CPU where the PPA cannot be had or refuses. Returns "ppa" or "cpu". */
const char *board_io_dsi_copy_start(esp_lcd_panel_handle_t panel, board_io_dsi_copied_t copied, void *context);

/* @req HW-93. Clockwise degrees (0, 90, 180, 270) the next copies turn; draw_bitmap is then given the landed area. */
esp_err_t board_io_dsi_copy_turn(int degrees);

/* @req HW-95. The PPA copy also squeezes, at every turn: logical strips of 16 lines (columns at 0 and 180, rows at 90 and
 * 270) land at starts[strip] (the glass's columns unturned, strips + 1 entries, the last the panel's width), scaled by
 * sixteenths[strip]/16. False, and nothing changes, without the PPA. */
bool board_io_dsi_copy_strips(const uint16_t *starts, const uint8_t *sixteenths, int strips);

/* @req HW-95. The logical lines of the area the next draw_bitmap copies (its own area is the glass's); width 0:
 * the copy does not squeeze. */
void board_io_dsi_copy_source(int logical_x, int logical_width);

/* @req HW-95. The next draw_bitmap's pixels are lines `stride` pixels long and the copy starts `offset` pixels into each
 * (a run of a stretched area's columns at 90 and 270); stride 0: the pixels are the landed area, packed. */
void board_io_dsi_copy_block(int stride, int offset);
#endif
