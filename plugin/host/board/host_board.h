#pragma once
/* @req PLG-30
 *
 * What the OS driver may ask the host board for.
 *
 * board.h is the seam the panel is behind, and this is the other side of it.
 * Everything the OS knows about its display it learns through board.h and
 * panel_display_start(); everything the harness knows about what was drawn it
 * learns here.
 */
#include <stdbool.h>
#include <stdint.h>

/* The framebuffer, w*h*3 (or *4, below), top row first - the same layout tier 2's
 * host_render.c keeps, so plugin/host/render/png_write.c writes both. NULL
 * before panel_display_start() has been called, which is a state a test can
 * assert on: an OS that draws before it has a panel has got its boot order
 * wrong. */
const uint8_t *host_board_rgb(void);
/* @req APP-14. Before the panel comes up: 4 bytes a pixel (R,G,B,0xff, a phone's bitmap), else 3 (RGB, the default). */
void host_board_set_frame_bytes(int bytes);
int host_board_width(void);
int host_board_height(void);

/* Whether the OS turned the backlight on, and how many times it changed its
 * mind. main.c's boot order says the panel comes up before Wi-Fi is thought
 * about, "because a board that shows nothing while it thinks about Wi-Fi
 * looks broken" - and this is the only place that claim is checkable without
 * a person looking at a board. */
int  host_board_backlight_changes(void);
bool host_board_backlight(void);
/* @req UI-120 @req HW-198. The backlight a scenario wires before boot (the panel's own rule decides whether it dims), and the level it was last told to show; 0 before any. */
void host_board_set_backlight(const char *controller, int pin, int rate, bool expander, bool active_low);
/* What the last level became on the wire: the 10-bit LEDC duty of a pin (inverted for active low), the 0x51 byte of an emissive controller, -1 for a switch. */
int  host_board_light_drive(void);
int  host_board_light_level(void);

/* @req UI-96. Under HOST_EPD=1, the pixels in the last frame that were
 * neither black nor white (epd_frame_pack()'s count); 0 otherwise. */
uint32_t host_board_epd_grey(void);

/* The shape the panel is, which no framebuffer can say and no panel_config_t
 * carries. Same argument as tier 2's --shape: 466x466 is a round AMOLED or a
 * square one and only a person knows which. */
void host_board_set_shape(const char *shape);

#if LUMILANG_DENSITY
/* @req DEV-19: device pixels per document pixel (1 or 2), before the panel comes up: the
 * framebuffer is then d x the size the OS is told it has. */
void host_board_set_density(int d);
#endif

/* Forget everything, for a driver that boots the OS more than once. */
void host_board_reset(void);

/* @req HW-33. Holds (or lets go of) the key on `gpio`, 0..63; panel_keys.c polls it through board.h. */
void host_board_key(int gpio, bool held);
void host_board_turn(int clicks);   /* the knob, clockwise above 0: each click its contact changes, bouncing, through knob.c */
