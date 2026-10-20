/* A panel map as the probe's bring-up takes it (display.c): a setup line the server sent, unpacked. The probe holds
 * no board table; which map to draw is the server's (SRV-36). @req HW-1 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define PIN_UNKNOWN (-1)  /* nobody has sourced it - do not drive */
#define PIN_NONE    (-2)  /* sourced, not wired - pass -1 to esp_lcd */
#define PIN_OFFCHIP (-3)  /* sourced, behind an IO expander - not a GPIO */

typedef enum { BUS_UNKNOWN, BUS_SPI, BUS_I80, BUS_RGB, BUS_DSI } probe_bus_t;

typedef struct probe_board_s {
    const char *id;
    const char *name;
    probe_bus_t bus;
    const char *controller;
    int width, height;
    /* Active area wins where stated; 0 and "" mean unstated and are announced, never assumed. */
    /* @req HW-11 */
    int width_mm, height_mm, diagonal_mm;
    const char *shape;
    /* SPI: sck mosi miso cs dc rst bl busy | I80: wr rd dc cs rst bl
     * RGB: de vsync hsync pclk bl - busy is EPD-only, -1 elsewhere. @req HW-23 */
    int sig[8];
    int data[16];
    int data_width;
    bool backlight_active_low;
    bool swap_xy, mirror_x, mirror_y;
    bool borrow;    /* @req HW-164. the map allowed the borrowed ILI9341 init */
    int rotation;   /* @req HW-70: degrees mounted turned */
    const char *touch_controller;
    const char *touch_addr;
    int touch[4];   /* sda scl int rst */
    int dsi[4];     /* @req HW-154. MIPI-DSI: lanes, Mbps a lane, LDO channel, LDO mV; sig is rst bl */
    int in_use[40]; /* every GPIO this board file accounts for */
    int in_use_n;
} probe_board_t;
