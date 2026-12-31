/* @req SEC-43 @req SEC-44 @req SEC-71. ai-panel's parts without a network: the check of a design against the shared cases, and the record
 * of a right that ends. Run by test_ai_panel.py: one case a line on stdin, "1 <document>" for a good one, "0 <document>" for one to refuse,
 * "- <document>" for one refused for what stands in a `_` member, which the panel's reader drops unread. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "design_gate.h"
#include "grant.h"

static int s_checks, s_failures;

#define CHECK(condition)                                                     \
    do {                                                                     \
        s_checks++;                                                          \
        if (!(condition)) {                                                  \
            s_failures++;                                                    \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);       \
        }                                                                    \
    } while (0)

static bool allowed(const char *text, size_t length, luminode_err_t *error)
{
    luminode_doc_t *design = luminode_parse_document_at(text, length, error, NULL);
    bool good = design && design_gate(design);
    luminode_free(design);
    return good;
}

static void check_designs(void)
{
    char *line = NULL;
    size_t room = 0;
    ssize_t length;
    while ((length = getline(&line, &room, stdin)) > 2) {
        length -= line[length - 1] == '\n';
        luminode_err_t error = LUMINODE_OK;
        bool good = allowed(line + 2, (size_t) length - 2, &error);
        /* A form of values the engine no longer reads (FMT-29) is refused here, whatever the service says of it. */
        bool right = line[0] == '-' || good == (line[0] == '1' && error != LUMINODE_E_OLD_FORM);
        if (!right) printf("case, %s: %.300s\n", luminode_strerror(error), line);
        CHECK(right);
    }
    free(line);
}

/* What the two sides cannot share as JSON text: a repeated member, which a parser hides, and a document cut short. */
static void check_text(void)
{
#define DESIGN(node) "{\"lumilang\":1,\"id\":\"d\",\"root\":" node "}"
    static const struct {
        const char *text;
        bool good;
    } CASES[] = {
        {DESIGN("{\"type\":\"box\"}"), true},
        {DESIGN("{\"type\":\"webview\",\"type\":\"box\"}"), false},
        {DESIGN("{\"type\":\"image\",\"src\":\"https://x.example/a\",\"src\":\"play\"}"), false},
        {DESIGN("{\"kind\":\"other\",\"type\":\"input\"}"), false},
        {DESIGN("{\"type\":\"image\",\"src\":\"pl\\u0000ay\"}"), false},
        {DESIGN("{\"type\":\"image\",\"\\u0073rc\":\"https://x.example/a\"}"), false},
        {DESIGN("{\"type\":\"label\",\"text\":\"{\\u0067.wifi}\"}"), false},
        {"{\"lumilang\":1,\"root\":{\"type\":\"box\"}", false},
        {DESIGN("{\"type\":\"box\"}") "{}", false},
        {"", false},
    };
    for (size_t index = 0; index < sizeof CASES / sizeof CASES[0]; index++) {
        luminode_err_t error;
        bool good = allowed(CASES[index].text, strlen(CASES[index].text), &error);
        if (good != CASES[index].good) printf("text: %s\n", CASES[index].text);
        CHECK(good == CASES[index].good);
    }
}

enum { DAY = 86400, NOW = 1798700000 };

static struct {
    char text[GRANT_TEXT];
    int writes;
    bool broken;
} s_storage;

static bool store(void *context, const grant_t *grant)
{
    (void) context;
    if (s_storage.broken) return false;
    grant_write(grant, s_storage.text);
    s_storage.writes++;
    return true;
}

static grant_state_t step(grant_t *grant, uint32_t now, uint32_t running) { return grant_step(grant, (grant_clock_t) {now, running}, store, NULL); }

static bool give(grant_t *grant, uint32_t now, uint32_t seconds, const grant_t *within) { return grant_give(grant, (grant_clock_t) {now, 100}, seconds, within, store, NULL); }

static void restart(grant_t *grant) { grant_read(grant, s_storage.text); }

static void check_end_by_clock(void)
{
    grant_t grant = {0};
    CHECK(step(&grant, NOW, 0) == GRANT_ENDED);
    CHECK(!give(&grant, 0, DAY, NULL));                       /* no network time: nothing is given */
    CHECK(give(&grant, NOW, DAY, NULL) && grant.until == NOW + DAY);
    CHECK(step(&grant, NOW, 100) == GRANT_LIVE);
    CHECK(step(&grant, NOW + DAY - 1, 100 + DAY - 1) == GRANT_LIVE);
    CHECK(step(&grant, NOW + DAY, 100 + DAY) == GRANT_ENDED);
    CHECK(step(&grant, NOW, 100 + DAY) == GRANT_ENDED);     /* and stays so with the clock set back */
    restart(&grant);
    CHECK(step(&grant, NOW, 0) == GRANT_ENDED);
    grant_t access = {.until = NOW + DAY};
    CHECK(give(&grant, NOW, 7 * DAY, &access) && grant.until == NOW + DAY);   /* never past the access */
    access.until = NOW;
    CHECK(!give(&grant, NOW, DAY, &access));
    access = (grant_t) {0};                                /* ended while the question stood */
    CHECK(!give(&grant, NOW, DAY, &access) && grant.until == NOW + DAY);
}

static void check_powered_hours(void)
{
    grant_t grant = {0};
    CHECK(give(&grant, NOW, DAY, NULL) && grant.hours == 23);
    /* The clock stands still: the hours run out alone. */
    CHECK(step(&grant, NOW, 100 + DAY - 1) == GRANT_LIVE);
    CHECK(step(&grant, NOW, 100 + DAY) == GRANT_ENDED);
    /* Each start costs an hour, taken off before it is used. */
    CHECK(give(&grant, NOW, DAY, NULL));
    int starts = 0;
    for (restart(&grant); step(&grant, NOW + 60, 5) == GRANT_LIVE; restart(&grant)) starts++;
    CHECK(starts == 23);
    /* A step that comes late pays for every hour that passed. */
    CHECK(give(&grant, NOW, DAY, NULL) && step(&grant, NOW, 100 + 5 * 3600) == GRANT_LIVE && grant.hours == 18);
}

static void check_clock_and_storage(void)
{
    grant_t grant = {0};
    CHECK(give(&grant, NOW, DAY, NULL));
    CHECK(step(&grant, 0, 200) == GRANT_WAITS);             /* no network time */
    grant_seen(&grant, NOW + 5000);
    CHECK(step(&grant, NOW + 4000, 300) == GRANT_WAITS);     /* set back */
    CHECK(step(&grant, NOW + 4980, 300) == GRANT_LIVE);
    CHECK(step(&grant, NOW + 5000, 3800) == GRANT_LIVE);     /* stores the latest time with the hour */
    restart(&grant);
    CHECK(step(&grant, NOW + 4000, 0) == GRANT_WAITS);
    CHECK(step(&grant, NOW + 5100, 0) == GRANT_LIVE);
    s_storage.broken = true;
    CHECK(step(&grant, NOW + 5100, 3600) == GRANT_WAITS);    /* an hour that could not be paid is not used */
    CHECK(!give(&grant, NOW, DAY, NULL));
    CHECK(!grant_end(&grant, store, NULL) && grant.unsaved);
    CHECK(step(&grant, NOW, 3700) == GRANT_ENDED);
    s_storage.broken = false;
    CHECK(step(&grant, NOW, 3800) == GRANT_ENDED && !grant.unsaved);           /* the end reaches the storage once it works again */
    restart(&grant);
    CHECK(step(&grant, NOW, 0) == GRANT_ENDED);
}

static void check_stored_text(void)
{
    static const char *const NONE[] = {"", "x", "1.2", "1.2.3.4", "1.2.3x", "9999999999.2.3", "1.2.70000", "-1.2.3", "4294967296.2.3", "18446744073709551617.2.3", "1.2.3.", "1..3", " 1.2.3", "+1.2.3"};
    grant_t grant;
    for (size_t index = 0; index < sizeof NONE / sizeof NONE[0]; index++) {
        grant_read(&grant, NONE[index]);
        CHECK(!grant.until);
    }
    grant_read(&grant, "1798786400.1798700000.23");
    CHECK(grant.until == NOW + DAY && grant.latest == NOW && grant.hours == 23 && !grant.begun);
    char text[GRANT_TEXT];
    grant_write(&(grant_t) {UINT32_MAX, UINT32_MAX, UINT16_MAX, false, false, 0}, text);
    CHECK(!strcmp(text, "4294967295.4294967295.65535"));
}

int main(void)
{
    check_designs();
    check_text();
    check_end_by_clock();
    check_powered_hours();
    check_clock_and_storage();
    check_stored_text();
    printf("test_ai_panel: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures != 0;
}
