/* @req UI-120. The backlight level a person chose, 1-100: the dim share, the flash write coalesced to one a minute and the
 * notice of a move coalesced to two a second. Pure logic over `panel_brightness_io_t`, so panel/test/test_panel_brightness.c
 * runs it with a fake store; panel_backlight.c is the panel's one instance. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define PANEL_BRIGHTNESS_MIN 1
#define PANEL_BRIGHTNESS_MAX 100
#define PANEL_BRIGHTNESS_WRITE_INTERVAL_MS 60000   /* the level reaches flash at most this often; the last one wins */
#define PANEL_BRIGHTNESS_NOTICE_INTERVAL_MS 500    /* a drag is said at most this often, and its last level always */
#define PANEL_BRIGHTNESS_DIM_DIVISOR 3             /* a dim panel shows this fraction of the level */

typedef struct {
    void *context;
    int  (*stored)(void *context);                 /* the level flash holds, 0 for none */
    bool (*store)(void *context, int level);
    void (*show)(void *context, int level);        /* the light while on: the level, or its dim share */
    void (*changed)(void *context);                /* the person's level moved: say so */
} panel_brightness_io_t;

typedef struct {
    const panel_brightness_io_t *io;
    int     level;           /* the person's choice */
    int     stored;          /* what flash holds */
    int64_t written_ms;      /* when flash was last written, a minute before the start so the first write is at once */
    int64_t noticed_ms;
    bool    noticed;         /* `changed` has said the current level */
    bool    dim;
} panel_brightness_t;

/* The level flash holds if it is 1-100, else 100; shown at once. Nothing is written for it. */
void panel_brightness_start(panel_brightness_t *brightness, const panel_brightness_io_t *io);

/* A level from 1 to 100 becomes the person's and is shown; false for any other, and nothing moves. Flash and the notice wait for _poll(). */
bool panel_brightness_set(panel_brightness_t *brightness, int level);

/* The panel is dim (a third of the level, never below 1) or not; the level itself does not move. */
void panel_brightness_dim(panel_brightness_t *brightness, bool dim);

/* Says a moved level (`changed`) when the last notice is half a second old, and writes it to flash when it differs and the last
 * write is a minute old; either is at once the first time. Milliseconds until the next of them that waits, or -1 when none does. */
int64_t panel_brightness_poll(panel_brightness_t *brightness, int64_t now_ms);

/* The write now, whatever the interval: before a restart the panel planned. */
void panel_brightness_flush(panel_brightness_t *brightness, int64_t now_ms);
