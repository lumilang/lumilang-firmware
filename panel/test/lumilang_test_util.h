#pragma once
/*
 * Shared harness for a lumilang host test built against real lumilang.c and the
 * faked LVGL (lvmock/): "did this rebuild or patch, and what does the
 * glass show now" - test_lumilang_dev3.c (DEV-3) and test_lumilang_repeat.c
 * (UI-47) both ask it the same way. Pulled out after copycheck (jscpd)
 * caught the second file duplicating the first's copy verbatim.
 *
 * `static`, not a shared translation unit: each includer gets its own
 * `checks`/`fails`/`current`, the same textual share lvmock/lv_mock.h
 * already is. Include it once, from exactly one .c file.
 */
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "lumilang_assets.h"
#include "lumilang_colors.h"
#include "lumilang_debug.h"
#include "lumilang_doc.h"
#include "lumilang_input.h"
#include "lumilang_test_check.h"
#include "lvmock/lv_mock.h"

static void world(void)
{
    lvmock_boot(480, 320);
    lumilang_set_dpi(150);
    lumilang_set_shape("rect");
    lumilang_set_scale(1.0f);
    lumilang_set_safe_inset(0);
    lumilang_set_bar_inset(0);
}

static lv_obj_t *by_id(lv_obj_t *o, const char *id)
{
    const char *u = lumilang_obj_id(o);
    if (u && !strcmp(u, id)) return o;
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *f = by_id(lv_obj_get_child(o, i), id);
        if (f) return f;
    }
    return NULL;
}

/* What a render did to the tree, which is the only thing this harness
 * measures. */
typedef struct {
    int  created;        /* widgets built by this render                 */
    int  screen_before;  /* the screen object's serial, either side      */
    int  screen_after;
} render_t;

static render_t render(const char *doc, const char *state, lumilang_report_t *rep)
{
    render_t r;
    r.screen_before = lvmock_serial(lv_screen_active());
    lvmock_trace_reset();
    lvmock_free_measured();
    if (lumilang_load(doc, state, rep) != ESP_OK) {
        /* Named, because "the setup broke" is only useful with the stage
         * in it: this says which of the fixture renders was refused. */
        broke("lumilang_load() refused a document this check depends on - "
              "doc \"%.60s%s\", state \"%s\". Nothing below this line "
              "means anything.",
              doc, strlen(doc) > 60 ? "..." : "", state ? state : "(none)");
    }
    r.created = lvmock_created();
    r.screen_after = lvmock_serial(lv_screen_active());
    return r;
}

static bool rebuilt(const render_t *r)
{
    return r->created > 0 || r->screen_after != r->screen_before;
}
