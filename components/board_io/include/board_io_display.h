/* @req HW-64. The display buses and controller drivers the panel and the probe both bring up. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "board_io.h"
#include "board_io_flush_cost.h"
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
#if BOARD_IO_WITH_IT8951
    int command_bits;                                 /* 0: 8; board_io_spi_command_bits() names the controller's */
#endif
    esp_lcd_panel_io_color_trans_done_cb_t on_done;   /* NULL: register later, or never */
#if BOARD_IO_WITH_SSD1677
    bool read_back;   /* @req HW-205: the controller answers over MOSI (3-wire), at most BOARD_IO_SPI_READ_HZ */
#endif
} board_io_spi_io_t;

/* @req HW-205. SSD2677 datasheet 1.0, tSCYCR >= 400 ns; Seeed's reference reads and drives its SSD2677 at 2 MHz. */
#define BOARD_IO_SPI_READ_HZ (2 * 1000 * 1000)
/* The rows whose driver reads its controller back: their io is opened with read_back. The SSD1677 row reads only when the
 * name leaves the part to the chip id; `controller` is read only then. */
static inline bool board_io_spi_io_reads_back(board_io_panel_kind_t kind, const char *controller)
{
#if BOARD_IO_WITH_SSD1677
    return kind == BOARD_IO_PANEL_SSD1677 && board_io_ssd1677_part(controller) == BOARD_IO_SSD1677_BY_CHIP_ID;
#else
    (void) kind, (void) controller;
    return false;
#endif
}

esp_err_t board_io_spi_bus_open(const board_io_spi_bus_t *bus);
void      board_io_spi_bus_close(void);
esp_err_t board_io_spi_io_open(const board_io_spi_io_t *config, esp_lcd_panel_io_handle_t *io);
/* @req HW-241. The command width a controller's SPI io takes: 16 for an IT8951, whose packets open with a 16-bit preamble, else 8. */
static inline int board_io_spi_command_bits(board_io_panel_kind_t kind)
{
    return BOARD_IO_WITH_IT8951 && kind == BOARD_IO_PANEL_IT8951 ? 16 : 8;
}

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

/* ---- a controller driver on an SPI, i80, QSPI or e-paper panel IO (HW-97) ---- */

typedef struct {
    esp_lcd_panel_io_handle_t io;
    int    reset_gpio;            /* -1 = none */
    bool   bgr;
    size_t buffer_pixels;         /* ILI9488's RGB666 staging buffer; 0 lets the driver choose */
    bool   quad;                  /* the IO is QSPI (HW-68) */
    int    busy_gpio;             /* e-paper: BUSY, required; reset_gpio is its RST */
    int    width, height;         /* e-paper: the glass, width a multiple of 8 */
    bool   colour;                /* e-paper: SSD1683 tri-colour (HW-46) */
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR   /* an image without the driver keeps main's layout and bytes */
    /* @req HW-251. A 4 bpp colour e-paper's table and second chip select come from its board id and controller name; two controllers
     * get an io without a chip select, on the first one's chip select, D/C line and clock. */
    const char *board, *controller;
    int    cs_gpio, dc_gpio, pclk_hz;
#endif
#if BOARD_IO_WITH_SSD1677
    board_io_ssd1677_part_t ssd1677_part;   /* @req HW-205: the SSD1677 row's part, from the controller name */
#endif
#if CONFIG_BOARD_IO_DRIVER_ILI9488_SPI
    bool                  serial;         /* the io is one-wire SPI (HW-283) */
#endif
} board_io_panel_args_t;

/* Says whether the io is one-wire SPI; nothing where no driver asks, so those images are unchanged. */
#if CONFIG_BOARD_IO_DRIVER_ILI9488_SPI
#define BOARD_IO_SAY_SERIAL(args, value) ((args).serial = (value))
#else
#define BOARD_IO_SAY_SERIAL(args, value) ((void) 0)
#endif

/* The clock of a one-wire SPI display that is not e-paper. */
static inline int board_io_spi_pclk_hz(board_io_panel_kind_t kind)
{
#if CONFIG_BOARD_IO_DRIVER_ILI9488_SPI
    if (kind == BOARD_IO_PANEL_ILI9488) {
        return BOARD_IO_SPI_ILI9488_PCLK_HZ;
    }
#endif
    (void) kind;
    return BOARD_IO_SPI_PCLK_HZ;
}

typedef esp_err_t (*board_io_panel_create_t)(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out);

enum { BOARD_IO_BUS_SPI = 1 << 0, BOARD_IO_BUS_I80 = 1 << 1, BOARD_IO_BUS_QSPI = 1 << 2, BOARD_IO_BUS_EPD = 1 << 3 };

/* One row of board_io_panel.c's table, present when its CONFIG_BOARD_IO_DRIVER_<FAMILY> switch is on. */
typedef struct {
    board_io_panel_kind_t   kind;
    unsigned                buses;   /* the BOARD_IO_BUS_* this family is driven on */
    board_io_panel_create_t create;
} board_io_panel_driver_t;

/* @req HW-152. What a panel is told once its driver exists, in the one order both firmwares use: reset, init, swap, window offset,
 * inversion, mirror, display on. A step left unset is not sent; the panel swaps before any pixel, since a portrait-native window
 * addressed as landscape puts every column past its end. */
typedef struct {
    bool set_swap_axes, swap_axes;
    int  gap_x, gap_y;                 /* both 0: none */
    bool set_invert, invert;
    bool set_mirror, mirror_x, mirror_y;
} board_io_screen_start_t;

/* Every step is attempted, the first error returned: the probe goes on past a driver that lacks one, the panel aborts on it. */
esp_err_t board_io_screen_start(esp_lcd_panel_handle_t panel, const board_io_screen_start_t *start);

/* @req HW-152. The panel's way to bring up an SPI, i80, QSPI or e-paper display: the driver for the controller (refused rather than
 * another controller's init), the bus and its IO at the panel's clock and queue depth, the driver, then board_io_screen_start.
 * The probe opens its own bus at the clock its ladder is on and does not call this. */
typedef enum { BOARD_IO_SCREEN_SPI = 1, BOARD_IO_SCREEN_I80, BOARD_IO_SCREEN_QSPI } board_io_screen_bus_t;

typedef struct {
    const char           *controller;
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
    const char           *board;          /* the board id, where a row keyed by it holds a fact (HW-251's second chip select) */
#endif
    board_io_screen_bus_t bus;
    int                   width, height;
    int                   signals[8];     /* the setup line's sig, in the order of its bus (board_io_golden/cases.tsv) */
    const int            *data;           /* i80: data_width pins */
    int                   data_width;
    int                   miso_fallback;  /* SPI: the pin an XPT2046's DOUT shares when the display has no MISO, else -1 */
    int                   busy_gpio;      /* e-paper */
    size_t                max_transfer;   /* the bus's largest single transfer, from the caller's draw buffer; an e-paper's is fixed here */
    size_t                buffer_pixels;  /* ILI9488's RGB666 staging buffer */
    bool                  bgr, colour;
    int                   gap_x, gap_y;
    bool                  invert;
} board_io_screen_config_t;

typedef struct {
    esp_lcd_panel_handle_t    panel;
    esp_lcd_panel_io_handle_t io;
    board_io_panel_kind_t     kind;
    bool                      epd;
} board_io_screen_t;

/* An e-paper controller (SSD1683, UC8179, IT8951, a 4 bpp colour family) on SPI. */
bool board_io_screen_is_epd(const char *controller, board_io_screen_bus_t bus);
/* NOT_SUPPORTED, said, for a controller with no driver here, a QSPI one without its own, or a bus this chip lacks. */
esp_err_t board_io_screen_open(const board_io_screen_config_t *config, board_io_screen_t *screen);

/* `kind`'s row, or NULL when this image carries no driver for it. */
const board_io_panel_driver_t *board_io_panel_driver(board_io_panel_kind_t kind);

/* board_io_lcd_choice() over the families this image carries; a fallthrough to a family it lacks is refused. */
board_io_lcd_choice_t board_io_lcd_choose(const char *controller, board_io_panel_kind_t *kind);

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
    bool bgr;                     /* an ST7701's colour order, sent after its init (HW-31) */
    int  bounce_lines;            /* already bounded by board_io_rgb_bounce_lines() */
    bool restart_vsync;           /* restart the GDMA every VSYNC (HW-31) */
    bool single_buffer;           /* one frame buffer, for a caller that draws in strips (the probe); else two */
} board_io_rgb_t;

/* Whether PSRAM holds the frame: `*needed` and `*available` in bytes. */
bool board_io_rgb_memory(const board_io_rgb_t *config, size_t *needed, size_t *available);

/* The panel alone: created, reset and started, the controller's init already sent by the caller. Any failure
 * leaves nothing created and returns its error. board_io_rgb_open() is the memory check, the init and this. */
esp_err_t board_io_rgb_panel_new(const board_io_rgb_t *config, esp_lcd_panel_handle_t *panel);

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
/* @req HW-90. With CONFIG_BOARD_IO_DSI_PANEL_ID: resets the glass on `reset_gpio` (-1: none) and asks `table`'s IDs over the
 * DSI command channel, each step bounded in time; board_io_panel_id_pick()'s answer and `*bus_failed`. */
const board_io_panel_id_t *board_io_dsi_identify(const board_io_panel_ids_t *table, int reset_gpio, bool *bus_failed);
/* The controller the last board_io_dsi_open() drove: the board's own, or the one its glass named (HW-90). */
const char *board_io_dsi_driven_controller(void);
/* @req HW-154. What the last open took, given back in reverse: the panel, the DBI channel, the bus, the LDO. The panel never calls it; the probe does between steps. */
void board_io_dsi_close(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t command_io);

/* Called once a flushed area is in the framebuffer; from an ISR, or from inside draw_bitmap where the CPU copied. */
typedef void (*board_io_dsi_copied_t)(void *context);

/* Diagnostic: PPA transactions of the copy in flight that have not reported (flush_watch). */
int board_io_dsi_parts_left(void);

/* @req HW-93. PPA job times since the last read (then cleared): count, slowest and 99th percentile (a power-of-two bound) in
 * microseconds; timeouts, stretched runs the guard sent to the CPU, PPA recoveries and the back-off now (0: none) in ms since boot. */
typedef struct {
    uint32_t jobs, max_us, p99_us, timeouts, guarded, recoveries, backoff_ms;
} board_io_ppa_stats_t;
void board_io_dsi_ppa_stats(board_io_ppa_stats_t *out);

/* @req HW-93. WORKAROUND(esp-idf#19096): dev-only PPA switches -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662.
 * `words` is empty (read) or guard=0|1 timeout=0|1 pace=0|1, stored for the next boot, and lose=N, for this boot: the next N jobs lose
 * their end event. `out` is JSON. False: refused. */
bool board_io_dsi_ppa_options(const char *words, char *out, size_t size);

/* @req HW-93. True once the PPA hung too often (or could not be reset): the CPU copies every flush until the next boot. */
bool board_io_dsi_ppa_dead(void);

/* @req HW-93. Frames the scan-out finished since the last read, those later than 30 ms after the one before, and the longest gap.
 * @req HW-182. Refreshes whose first copy waited for a frame end and the longest wait since the last read; waits that ran out since boot. */
typedef struct {
    uint32_t frames, late, gap_max_us;
    uint32_t gated, gate_wait_max_us, gate_timeouts;
} board_io_frame_stats_t;
void board_io_dsi_frame_stats(board_io_frame_stats_t *out);

/* @req HW-93. draw_bitmap's copy into the framebuffer, turned by board_io_dsi_copy_turn()'s degrees: by the PPA,
 * by the CPU where the PPA cannot be had or refuses, or where `allow_ppa` is false (no PPA client is taken). Returns "ppa" or "cpu". */
const char *board_io_dsi_copy_start(esp_lcd_panel_handle_t panel, board_io_dsi_copied_t copied, void *context, bool allow_ppa);

/* @req HW-182. A flush starts; `ends_refresh` is lv_display_flush_is_last(). A refresh's first copy waits for the scan-out's next
 * frame end (BOARD_IO_FRAME_GATE_TIMEOUT_US at most). */
void board_io_dsi_gate_flush(bool ends_refresh);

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
