/* UI-57: a drag reserves its keys at its press, those written before too, so it allocates nothing in the store as it
 * moves; a document that writes nothing holds no table, and the next document starts without the last one's. On the
 * records build, the finger on the glass through the rig. @req UI-57 */
#include <stdlib.h>

#include "lumilang_records_rig.h"

static char got[320];
static bool s_no_growth;   /* a full heap: no block already held can grow */

/* The host port allocates through this when a test defines it. */
void *cmp_heap_lumilang_realloc(void *block, size_t bytes);   // namecheck: ok lumilang_port_host.c calls this weak symbol
void *cmp_heap_lumilang_realloc(void *block, size_t bytes)   // namecheck: ok lumilang_port_host.c calls this weak symbol
{
    return s_no_growth && block ? NULL : realloc(block, bytes);
}

/* A track that drags `lv` and flags `held` while pressed, and a button whose tap writes three keys. */
static const char *const DOC =
    "{\"lumilang\":1,\"id\":\"local\",\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"box\",\"id\":\"track\",\"width\":200,\"height\":20,\"drag\":{\"x\":{\"set\":\"lv\",\"min\":0,\"max\":1000},"
    "\"pressed\":\"held\",\"start\":\"press\"}},"
    "{\"type\":\"button\",\"id\":\"go\",\"text\":\"go\",\"on\":{\"tap\":{\"set\":{\"a\":1,\"b\":2,\"c\":\"{lv + 1}\"}}}},"
    "{\"type\":\"label\",\"id\":\"shown\",\"text\":\"{lv + 0} {c + 0}\"}]}}";

/* The same drag after a tap has written its keys short; `NOTED` also writes a new key when the finger passes 500. */
#define WRITTEN_DOC(threshold_action) \
    "{\"lumilang\":1,\"id\":\"written\",\"root\":{\"type\":\"col\",\"children\":[" \
    "{\"type\":\"box\",\"id\":\"track\",\"width\":200,\"height\":20,\"drag\":{\"x\":{\"set\":\"lv\",\"min\":0,\"max\":1000," \
    "\"threshold\":500},\"pressed\":\"held\",\"past\":\"over\",\"start\":\"press\"}" threshold_action "}," \
    "{\"type\":\"button\",\"id\":\"first\",\"text\":\"first\",\"on\":{\"tap\":{\"set\":{\"lv\":1,\"held\":0,\"over\":0}}}}," \
    "{\"type\":\"button\",\"id\":\"go\",\"text\":\"go\",\"on\":{\"tap\":{\"set\":{\"c\":\"{lv + 1}\"}}}}," \
    "{\"type\":\"label\",\"id\":\"shown\",\"text\":\"{lv + 0} {c + 0}\"}]}}"
static const char *const WRITTEN = WRITTEN_DOC("");
static const char *const NOTED = WRITTEN_DOC(",\"on\":{\"threshold\":{\"set\":{\"note\":\"past half\"}}}");

static const char *const QUIET = "{\"lumilang\":1,\"id\":\"quiet\",\"root\":{\"type\":\"label\",\"id\":\"q\",\"text\":\"still\"}}";

static void reserved_at_press(void)
{
    world();
    lumilang_report_t report;
    rig_load(DOC, "{\"lv\":0}", &report);
    uint32_t start = rig_now();
    rig_finger_on("track", true, 10, 5, start + 100);
    unsigned pressed = lumilang_local_debug_allocations();
    for (int step = 1; step <= 5; step++) rig_finger_on("track", true, 10 + 30 * step, 5, start + 100 + 20 * (uint32_t) step);
    rig_finger_on("track", false, 160, 5, start + 300);
    unsigned lifted = lumilang_local_debug_allocations();
    lumilang_dump_record_t row;
    if (rig_record("go", &row)) rig_tap((row.area.x1 + row.area.x2) / 2, (row.area.y1 + row.area.y2) / 2);
    snprintf(got, sizeof got, "%u allocations from the press to the lift; the label reads '%s'", lifted - pressed, rig_text("shown"));
    expect("a drag reserves its keys at its press and allocates nothing as it moves; a tap after it still writes",
           lifted == pressed && strcmp(rig_text("shown"), "0 0") && strstr(rig_text("shown"), " ") != NULL);
}

static void tap(const char *id)
{
    lumilang_dump_record_t row;
    if (!rig_record(id, &row)) broke("no '%s' to tap", id);
    else rig_tap((row.area.x1 + row.area.x2) / 2, (row.area.y1 + row.area.y2) / 2);
}

/* The finger on the track of `doc` at x = 10 after "first" wrote the drag's keys; the tick of the press. */
static uint32_t press_written(const char *doc)
{
    world();
    lumilang_report_t report;
    rig_load(doc, "{\"lv\":0}", &report);
    tap("first");
    uint32_t start = rig_now() + 100;
    rig_finger_on("track", true, 10, 5, start);
    return start;
}

/* Moves to x = 185, the lift and the release's ease; the allocations of the store from the press to its end. */
static unsigned drag_on_from(uint32_t start)
{
    unsigned pressed = lumilang_local_debug_allocations();
    for (int step = 1; step <= 5; step++) rig_finger_on("track", true, 10 + 35 * step, 5, start + 20 * (uint32_t) step);
    rig_finger_on("track", false, 185, 5, start + 200);
    rig_run(start + 1500);
    return lumilang_local_debug_allocations() - pressed;
}

static void written_before(void)
{
    unsigned allocations = drag_on_from(press_written(WRITTEN));
    tap("go");
    snprintf(got, sizeof got, "%u allocations from the press on; the label reads '%s'", allocations, rig_text("shown"));
    expect("a drag over keys a tap wrote shorter allocates nothing as it moves",
           allocations == 0 && !strcmp(rig_text("shown"), "925 926"));
}

static void full_heap_mid_drag(void)
{
    uint32_t start = press_written(WRITTEN);
    s_no_growth = true;
    drag_on_from(start);
    s_no_growth = false;
    tap("go");
    snprintf(got, sizeof got, "the label reads '%s', '925 926' dragged", rig_text("shown"));
    expect("a heap that fills mid-drag loses none of the drag's longer values", !strcmp(rig_text("shown"), "925 926"));
}

/* A key another writer adds mid-drag sizes the store's text again: the drag's next, longer value still fits it. */
static void another_writer_mid_drag(void)
{
    uint32_t start = press_written(NOTED);
    rig_finger_on("track", true, 160, 5, start + 20);   /* past 500: `note` is written */
    unsigned crossed = lumilang_local_debug_allocations();
    rig_finger_on("track", true, 220, 5, start + 40);   /* 800 to 1000, one byte longer */
    unsigned after = lumilang_local_debug_allocations() - crossed;
    rig_finger_on("track", false, 220, 5, start + 200);
    rig_run(start + 1500);
    snprintf(got, sizeof got, "%u allocations after the other write; the label reads '%s'", after, rig_text("shown"));
    expect("after another write mid-drag, the drag's longer value still allocates nothing", after == 0 && strstr(rig_text("shown"), "1000 "));
}

static void quiet_document(void)
{
    world();
    lumilang_report_t report;
    rig_load(DOC, "{\"lv\":0}", &report);
    rig_load(QUIET, "{}", &report);
    snprintf(got, sizeof got, "%u slots", lumilang_local_debug_slots());
    expect("a document that writes nothing holds no table: the last one's went with it", lumilang_local_debug_slots() == 0);
}

RUN_ALL(reserved_at_press, written_before, full_heap_mid_drag, another_writer_mid_drag, quiet_document)
