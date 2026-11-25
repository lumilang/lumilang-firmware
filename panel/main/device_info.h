/* @req DEV-28
 *
 * What a panel is made of, as one JSON object for the retained up/device:
 * chip, memory, the glass and how it is driven, touch, backlight, the loader slot. Static
 * facts only - what changes while it runs is up/health's and up/input's.
 * Pure and IDF-free so panel/test/test_device_info.c can build every board
 * class with plain cc; ctrl_channel.c fills the struct.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

/* Room for the longest object a real board can send: every string at its
 * 31-byte cut, every flag and section present (test_device_info.c).
 * A typical one is ~510; the transport's buffer matches it. */
#define DEVICE_INFO_MAX 1344   /* + EPD_CHECK_JSON_MAX and its key: an e-paper's check, @req HW-133 */

typedef struct {
    const char *board;      /* stored board id; NULL or "" when none is stored */
    const char *cfg;        /* where it came from: serial, page, mqtt, stored, none, bench */   // namecheck: ok the announce line's wire key
    /* chip */
    const char *target, *idf;
    int rev, cores, mhz;
    /* memory: sizes the chip reports, not the build's */
    unsigned flash_kb, psram_kb, pool_kb;
    const char *psram;      /* bus mode of a detected PSRAM: octal, hex (P4), quad; NULL: none */
    bool flash_emb, psram_emb;
    /* the glass */
    const char *ctrl, *bus; /* controller as stored; spi, i80, rgb, dsi, virtual */
    int w, h;               /* as mounted now */
    const char *render;     /* LVGL's colour format: rgb565, rgb565s, l8, i1 */
    const char *wire;       /* what the controller is sent: rgb565, rgb888, bw */
    int bits;               /* colour depth on the glass */
    bool bgr, swap_bytes, invert, swap_xy, mirror_x, mirror_y;   /* swap/mirror: the wiring */
    int rotation;           /* @req HW-70: degrees shown */
    const char *rotate_by;  /* controller, cpu, ppa, none; NULL: not up */
    const char *rotate_set; /* the choice as stored: auto, controller, cpu, ppa */
    const char *rotate_why; /* bus, ppa, controller: why it is not what the choice asked, NULL if it is */
    char rotate_modes[28];  /* the choices offered, "auto,controller,cpu,ppa" at most */
    int diag_mm, w_mm, h_mm, dpi, inset;
    int pixel_aspect;       /* @req HW-95: `pxa` as stored, 0 when none (said as 1000) */
    const char *dsi_copy;   /* @req HW-93: ppa, cpu or driver; NULL: not a DSI panel */
    const char *pixel_by, *pixel_why;   /* @req HW-95: off|stretch|ppa as it runs; why it is not what the line asked, NULL if it is */
    const char *shape;
    bool epd;               /* refresh class: e-paper, else instant */
    int epd_partials;       /* partial refreshes between full ones */
    const char *epd_check;  /* @req HW-133: epd_check_json()'s object; NULL or "" says none */
    const char *buf;        /* LVGL render mode: partial, full, direct */
    const char *buf_mem;    /* internal, psram */
    int bufs, buf_lines;
    int pclk_hz, rgb_bb;    /* rgb/dsi only */
    bool rgb_rst;
    /* touch: ctrl NULL or "" means no touch bus */
    const char *tctrl;
    bool touch;             /* a pointer device is registered */
    /* backlight */
    bool bl_pin, bl_dim;
    bool backlight_command;   /* @req HW-198. An emissive controller's own brightness, with no pin */
    /* @req OTA-15: what a chain table's loader slot holds (chainload, board-probe, empty); NULL off one */
    const char *loader, *loader_version;
} device_info_t;

/* capacitive / resistive and how many points, for a touch controller name
 * this tree drives; false for one it does not know. */
bool device_info_touch_kind(const char *ctrl, const char **kind, int *points);

/* The object into out; false when it does not fit, never a cut object. */
bool device_info_json(const device_info_t *d, char *out, size_t n);
