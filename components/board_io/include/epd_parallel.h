/* @req HW-248. A raw parallel e-paper (no controller on the glass: the MCU clocks the source driver over the i80 bus and walks the
 * gates in software) as an esp_lcd panel that draws 16 greys. Every setting is the board's data; epd_parallel.c says how. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_types.h"

#define EPD_PARALLEL_ENABLES 4

/* A panel line that is not a GPIO of the MCU (an expander role or a shift register bit), set by the part that owns it. */
typedef enum { EPD_PARALLEL_LINE_START_VERTICAL, EPD_PARALLEL_LINE_LATCH } epd_parallel_line_t;
typedef esp_err_t (*epd_parallel_set_line_t)(void *context, epd_parallel_line_t line, int level);
/* The panel supplies beyond the GPIO enables (a PMIC's wake, rails, VCOM and power-good wait); on is called after the enables
 * rise, off before they fall. An error on the way up stops the refresh with every supply off. */
typedef esp_err_t (*epd_parallel_power_t)(void *context, bool on);

typedef struct {
    int width, height;              /* native: source columns (a multiple of 4) by gate rows */
    int bus_width;                  /* 8 or 16 data lines */
    int data[16];                   /* D0 first */
    int clock;                      /* XCL, the i80 write strobe */
    int data_command;               /* the GPIO the i80 bus drives as D/C and the panel never reads; -1 with clock_fix */
    int start_horizontal;           /* XSTL / SPH, the i80 chip select */
    int latch, gate_clock;          /* XLE, CKV */
    int start_vertical;             /* SPV; -1 when `line` sets it */
    int pclk_hz;
    int line_padding_clocks;        /* clocks sent after each row's pixels */
    bool mirror_x, mirror_y;
    bool slow_start_horizontal;     /* SPH driven in software around each row instead of as the bus's chip select */
    bool clock_fix;                 /* SPH on the D/C line behind one empty command word, for glass that drops the first clock */
    const uint8_t *matrix;          /* 16 greys by `passes` codes; NULL is EPD_WAVEFORM_GREY with 8 passes */
    int passes;
    int clear_frames;               /* darken then lighten frames of a full refresh; 0 is 8 */
    int enable[EPD_PARALLEL_ENABLES];   /* supply enables raised in this order, 100 us apart, lowered in reverse */
    int enables;
    epd_parallel_power_t power;     /* NULL: the enables are the whole supply */
    epd_parallel_set_line_t line;   /* needed when start_vertical or latch is -1 */
    void *context;
} epd_parallel_config_t;

/* draw_bitmap takes whole frames of 4-bit greys (0 black, 15 white; two pixels a byte, the first in the high nibble) and returns once the refresh has run with the supplies off. */
esp_err_t epd_parallel_new(const epd_parallel_config_t *config, esp_lcd_panel_handle_t *out);
