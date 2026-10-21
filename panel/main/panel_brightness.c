/* @req UI-120 */
#include "panel_brightness.h"

static bool level_ok(int level)
{
    return level >= PANEL_BRIGHTNESS_MIN && level <= PANEL_BRIGHTNESS_MAX;
}

static int shown_level(const panel_brightness_t *brightness)
{
    int share = brightness->level / PANEL_BRIGHTNESS_DIM_DIVISOR;
    return brightness->dim ? (share < PANEL_BRIGHTNESS_MIN ? PANEL_BRIGHTNESS_MIN : share) : brightness->level;
}

void panel_brightness_start(panel_brightness_t *brightness, const panel_brightness_io_t *io)
{
    int kept = io->stored(io->context);
    *brightness = (panel_brightness_t) {.io = io, .level = level_ok(kept) ? kept : PANEL_BRIGHTNESS_MAX, .noticed = true,
                                        .written_ms = -PANEL_BRIGHTNESS_WRITE_INTERVAL_MS, .noticed_ms = -PANEL_BRIGHTNESS_NOTICE_INTERVAL_MS};
    brightness->stored = brightness->level;
    io->show(io->context, shown_level(brightness));
}

bool panel_brightness_set(panel_brightness_t *brightness, int level)
{
    if (!level_ok(level)) {
        return false;
    }
    if (level != brightness->level) {
        brightness->level = level;
        brightness->noticed = false;
        brightness->io->show(brightness->io->context, shown_level(brightness));
    }
    return true;
}

void panel_brightness_dim(panel_brightness_t *brightness, bool dim)
{
    if (dim != brightness->dim) {
        brightness->dim = dim;
        brightness->io->show(brightness->io->context, shown_level(brightness));
    }
}

void panel_brightness_flush(panel_brightness_t *brightness, int64_t now_ms)
{
    if (brightness->level == brightness->stored) {
        return;
    }
    brightness->written_ms = now_ms;
    if (brightness->io->store(brightness->io->context, brightness->level)) {
        brightness->stored = brightness->level;
    }
}

/* The shorter of two waits; -1 stands for none. */
static int64_t wait_least(int64_t first, int64_t second)
{
    return first < 0 || (second >= 0 && second < first) ? second : first;
}

int64_t panel_brightness_poll(panel_brightness_t *brightness, int64_t now_ms)
{
    int64_t wait = -1;
    if (!brightness->noticed) {
        int64_t due = brightness->noticed_ms + PANEL_BRIGHTNESS_NOTICE_INTERVAL_MS;
        if (now_ms >= due) {
            brightness->noticed = true;
            brightness->noticed_ms = now_ms;
            brightness->io->changed(brightness->io->context);
        } else {
            wait = due - now_ms;
        }
    }
    if (brightness->level != brightness->stored) {
        int64_t due = brightness->written_ms + PANEL_BRIGHTNESS_WRITE_INTERVAL_MS;
        if (now_ms < due) {
            wait = wait_least(wait, due - now_ms);
        } else {
            panel_brightness_flush(brightness, now_ms);
            wait = brightness->level == brightness->stored ? wait : wait_least(wait, PANEL_BRIGHTNESS_WRITE_INTERVAL_MS);   /* a refused write is tried again */
        }
    }
    return wait;
}
