/* @req HW-31 @req HW-70 @req HW-89 @req HW-176 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board_io_orient.h"

/* One step of the ST7701 init: a command, its parameters, then a pause. */
typedef struct {
    uint8_t  cmd, n;
    uint8_t  d[16];
    uint16_t ms;
} st7701_op_t;

extern const st7701_op_t BOARD_IO_ST7701_INIT[];
extern const int BOARD_IO_ST7701_INIT_COUNT;

/* The three lines of the 3-wire bus and a millisecond wait; the host test
 * supplies its own. which: 0 cs, 1 sck, 2 sda. */
typedef struct st7701_port {
    void (*pin)(void *ctx, int which, int level);
    void (*wait_ms)(void *ctx, int ms);
    void *ctx;
} st7701_port_t;

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if defined(CONFIG_BOARD_IO_ST7701_MIXED_BUS) && CONFIG_BOARD_IO_ST7701_MIXED_BUS
#define BOARD_IO_ST7701_MIXED_BUS 1
#else
#define BOARD_IO_ST7701_MIXED_BUS 0
#endif

#if BOARD_IO_ST7701_MIXED_BUS
/* @req HW-201. Whether every init line (cs, sck, sda) is on a GPIO or on its expander pin (-1 or a NULL expander: none). */
static inline bool board_io_st7701_lines_wired(const int gpio[3], const int expander[3])
{
    for (int line = 0; line < 3; line++) {
        if ((!expander || expander[line] < 0) && gpio[line] < 0) {
            return false;
        }
    }
    return true;
}
#endif

/* True for a controller this file can initialise. */
bool board_io_st7701_wants(const char *controller);

/* @req HW-89. `board`'s own sequence and its length, or the Guition one above for any other board or NULL. */
const st7701_op_t *board_io_st7701_sequence(const char *board, int *count);

/* @req HW-176. The one op that blanks (`dark`: 0x28) or shows (0x29) the controller's frame memory on `board`, whose backlight
 * cannot be cut to true off; NULL for any other board or none. No wait follows either. */
const st7701_op_t *board_io_st7701_blank(const char *board, bool dark, int *count);

/* What the dark sequence leaves to its caller. */
typedef struct {
    void (*draw)(void *context, bool black);   /* black: a black frame; else the first frame of what is to be shown */
    void (*frame_wait)(void *context);         /* one frame time, so the glass has scanned what was drawn */
    void (*backlight)(void *context, bool lit);
    void *context;
} st7701_dark_t;

/* @req HW-176. `dark`: black frame, a frame time, display off over `port`, then the light out; else the first frame, a frame
 * time, display on, then the light. False and nothing done for a board without the flag or a NULL port: the caller then
 * switches the light alone. */
bool board_io_st7701_dark(const char *board, const st7701_port_t *port, const st7701_dark_t *hooks, bool dark);

/* `count` ops, as 9-bit words (D/C first, MSB first, sampled on SCK rising),
 * CS low around each command and its parameters. */
void board_io_st7701_send(const st7701_port_t *port, const st7701_op_t *steps, int count);

/* @req HW-31. `board`'s sequence over `port`, then MADCTL with the BGR bit when `bgr`; the ops sent. */
int board_io_st7701_send_init(const st7701_port_t *port, const char *board, bool bgr);

/* @req HW-70. `flip`'s mirrors over `port`: SDIR's SS in bank 0 for x, MADCTL's ML beside the BGR bit for y, ending in
 * the command set. False and nothing sent where `flip` swaps, which the controller cannot. */
bool board_io_st7701_mirror(const st7701_port_t *port, board_io_flip_t flip, bool bgr);

#ifdef ESP_PLATFORM
#include "esp_err.h"
/* pins: cs, sck, sda; board_io_st7701_send_init() over them. */
esp_err_t board_io_st7701_init(const int pins[3], const char *board, bool bgr);

/* @req HW-70. The GPIO bus board_io_st7701_init() last sent over, kept for runtime commands; NULL before one did. */
const st7701_port_t *board_io_st7701_gpio_port(void);
#endif
