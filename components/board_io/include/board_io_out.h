/* @req HW-172 @req DEV-42 @req HW-226. The setup line's `out=`: relays, RGB LEDs on GPIO and a WS2812 LED, each with a boot word, and a buzzer.
 * IDF-free, so plain cc tests it. */
#pragma once

#include <stdbool.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
/* `buzzer` items parse where the tone driver is linked (CONFIG_BOARD_IO_BUZZER) and on the host; elsewhere they refuse. */
#if !defined(ESP_PLATFORM) || defined(CONFIG_BOARD_IO_BUZZER)
#define BOARD_IO_OUT_BUZZER_LINKED 1
#else
#define BOARD_IO_OUT_BUZZER_LINKED 0
#endif
/* `ws2812` items parse where the WS2812 driver is linked (CONFIG_BOARD_IO_LED_STRIP) and on the host; elsewhere they refuse. */
#if !defined(ESP_PLATFORM) || defined(CONFIG_BOARD_IO_LED_STRIP)
#define BOARD_IO_OUT_WS2812_LINKED 1
#else
#define BOARD_IO_OUT_WS2812_LINKED 0
#endif
/* An LED of either kind; without the WS2812 driver only an RGB LED on GPIO is one. */
#if BOARD_IO_OUT_WS2812_LINKED
#define BOARD_IO_OUT_IS_LED(kind) ((kind) == BOARD_IO_OUT_RGB || (kind) == BOARD_IO_OUT_PIXEL)
#else
#define BOARD_IO_OUT_IS_LED(kind) ((kind) == BOARD_IO_OUT_RGB)
#endif

#define BOARD_IO_OUT_MAX 4
#define BOARD_IO_OUT_TEXT 96   /* four "rgb:48:48:48:1:abcdefgh", the commas and a terminator */
#define BOARD_IO_OUT_NAME 8    /* "relay4" or "buzzer" and a terminator */

/* BUZZER: `buzzer:G:L`, at most one a line, with no boot word: it always starts silent. PIXEL: one WS2812, `ws2812:G[:boot]`. */
typedef enum { BOARD_IO_OUT_RELAY, BOARD_IO_OUT_RGB, BOARD_IO_OUT_BUZZER, BOARD_IO_OUT_PIXEL } board_io_out_kind_t;
typedef enum { BOARD_IO_OUT_BOOT_OFF, BOARD_IO_OUT_BOOT_ON, BOARD_IO_OUT_BOOT_RESTORE } board_io_out_boot_t;

typedef struct {
    board_io_out_kind_t kind;
    int                 pins[3];       /* a relay's or a buzzer's one pin; an RGB LED's red, green and blue; a WS2812's data pin */
    int                 pin_count;
    int                 level;         /* the pin level that switches the output on; 1 for a WS2812 */
    board_io_out_boot_t boot;
    bool                boot_unknown;  /* the line's boot word was none of off, on, restore: read as off */
} board_io_out_t;

/* `relay:G:L`, `rgb:R:G:B:L`, `ws2812:G`, each with an optional `:boot`, comma apart: GPIO 0-48 without a leading zero, L 0 or 1, no GPIO twice,
 * at most BOARD_IO_OUT_MAX items and one LED. The boot word is the one tolerant part: off, on or restore, missing reads as off, any other word
 * of 1-8 letters, digits or underscores reads as off with boot_unknown set.
 * How many items, 0 for "", or -1 for anything else (entries then undefined). */
int board_io_out_parse(const char *text, board_io_out_t *entries);

/* The output's name for HA and the command topic: `led` for the LED entry, `buzzer` for the buzzer, `relay1` for the first relay. */
void board_io_out_name(const board_io_out_t *entries, int index, char name[BOARD_IO_OUT_NAME]);

/* The boot word that parses back to `boot`. */
const char *board_io_out_boot_word(board_io_out_boot_t boot);
