#pragma once
/*
 * A lumilang host test on the records build (LUMILANG_RECORDS=1) over the real host LVGL, the build every board runs once
 * the object path is gone: lumilang_cc.run(records=True) links it. A test asks what the document reports or reads, never
 * a record's layout in memory, which the deletion reshapes. Include it once, from exactly one .c file. @req UI-157
 */
#include <stdint.h>

#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lumilang_test_check.h"

/* A fresh display of `width` x `height`, LVGL started on the first call; a test's every boot. */
void rig_boot(int32_t width, int32_t height);

/* The world every test boots: 480 x 320 at 150 dpi, a rectangle with no insets, scale 1. */
static inline void world(void)
{
    rig_boot(480, 320);
    lumilang_set_dpi(150);
    lumilang_set_shape("rect");
    lumilang_set_scale(1.0f);
    lumilang_set_safe_inset(0);
    lumilang_set_bar_inset(0);
}
