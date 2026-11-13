#pragma once
/*
 * The checks a lumilang host test reports through, whatever it links: the fake LVGL (lumilang_test_util.h) or the records
 * build on the real host LVGL (lumilang_records_rig.h). `static`, not a shared translation unit: each includer gets its
 * own `checks`/`fails`/`current`. Include it once, from exactly one .c file.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "lumilang.h"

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

/* One check, `what`: it passes when `ok`, else prints `why`. */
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
