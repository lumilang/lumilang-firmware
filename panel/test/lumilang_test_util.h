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
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_assets.h"
#include "lumilang_colors.h"
#include "lumilang_debug.h"
#include "lumilang_doc.h"
#include "lumilang_input.h"
#include "lvmock/lv_mock.h"

static int checks, fails;

/* The check in progress, or NULL between them - and it is cleared as each
 * one reports, not merely set as each one begins. That is load-bearing,
 * because every test using this harness renders its fixture BEFORE it
 * names what it is about to assert: a setup render that lumilang_load()
 * refuses reports with no check in progress, and a later broke() does not
 * blame the previous, already-kept promise. */
static const char *current;

static void start(const char *what)
{
    current = what;
    checks++;
}

static void broke(const char *fmt, ...)
{
    va_list ap;
    fails++;
    if (current) {
        printf("  FAIL  %s\n", current);
    } else {
        printf("  FAIL  setting up, before any check had started - the "
               "fixture broke, not a promise\n");
    }
    printf("        ");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    current = NULL;
}

static void passed(void)
{
    printf("  ok    %s\n", current);
    current = NULL;
}

/* One check, `what`: it passes when `ok`, else prints `why`. */
/* lumilang_on_event() split back into a verb and a value listener, as these tests were written against. */
static void (*s_test_on_verb)(const char *verb, const char *from);
static void (*s_test_on_value)(const char *verb, const char *from, double value);

static inline void test_event_split(const lumilang_event_t *event)
{
    if (event->kind == LUMILANG_EVENT_VALUE && s_test_on_value) s_test_on_value(event->verb, event->from, event->value);
    else if (event->kind == LUMILANG_EVENT_VERB && s_test_on_verb) s_test_on_verb(event->verb, event->from);
}

static inline void listen_events(void (*on_verb)(const char *, const char *),
                                 void (*on_value)(const char *, const char *, double))
{
    s_test_on_verb = on_verb;
    s_test_on_value = on_value;
    lumilang_on_event(on_verb || on_value ? test_event_split : NULL);
}

static inline void check(const char *what, bool ok, const char *why)
{
    start(what);
    if (ok) passed();
    else broke("%s", why);
}

/* `check` with the test's own `got` as the reason: each test declares it before its first use. */
#define expect(what, ok) check(what, ok, got)

/* A test's main: each listed check in order, then the tally. */
#define RUN_ALL(...) \
    int main(void) \
    { \
        void (*const all[])(void) = {__VA_ARGS__}; \
        for (unsigned i = 0; i < sizeof all / sizeof *all; i++) all[i](); \
        return tally(); \
    }

/* The tally line a test ends on, and the exit status it returns. */
static inline int tally(void)
{
    printf("%d check(s), %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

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
    const char *u = (const char *) lv_obj_get_user_data(o);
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
