/* `bind` on a slider or arc, SPEC "Drag": a one-part drag on the control's axis that writes the key locally, every bound
 * node following in the same frame, nothing reported. Numbers come from a 200 px track on 16..30, 0.07 of the range to a
 * pixel, a step of 0.5, and a ring of 200 px over 0..100 from 135 degrees for 270. On the records build, the finger on
 * the glass through the rig. @req UI-141 */
#include <stdlib.h>

#include "lumilang_input.h"
#include "lumilang_records_rig.h"

static char got[320];
static int s_count;
static lumilang_report_t report;
static uint32_t s_boot;

static void on_value(const char *verb, const char *from, double value)
{
    (void) verb;
    (void) from;
    (void) value;
    s_count++;
}

/* A bar's value is not in its dump row: `raw` reads the key the bar reads, to two places. */
#define SHOWS \
    "{\"type\":\"bar\",\"id\":\"level\",\"height\":\"6mm\",\"value\":{\"$\":\"sp\",\"min\":16,\"max\":30}}," \
    "{\"type\":\"label\",\"id\":\"read\",\"text\":\"{sp}\"}," \
    "{\"type\":\"label\",\"id\":\"raw\",\"text\":\"{fixed(sp, 2)}\"}"
#define DOC(control) "{\"lumilang\":1,\"id\":\"bind\",\"root\":{\"type\":\"col\",\"children\":[" control "," SHOWS "]}}"
#define SLIDER(more) \
    "{\"type\":\"slider\",\"id\":\"ctl\",\"width\":200,\"height\":20,\"bind\":{\"$\":\"sp\",\"min\":16,\"max\":30,\"step\":0.5}" more "}"
#define ARC "{\"type\":\"arc\",\"id\":\"ctl\",\"width\":200,\"height\":200,\"bind\":{\"$\":\"sp\",\"min\":0,\"max\":100,\"step\":0.5}}"

static lumilang_dump_record_t control(void)
{
    lumilang_dump_record_t row = { 0 };
    rig_record("ctl", &row);
    return row;
}

static void boot_with(const char *doc, const char *state)
{
    world();
    rig_load(doc, state, &report);
    lumilang_dump_record_t row;
    check("setup: the document built", rig_record("ctl", &row), "no control is shown");
    listen_events(NULL, on_value);
    s_count = 0;
    s_boot = rig_now();
}

static void server(const char *doc, const char *state)
{
    lumilang_load(doc, state, &report);
    rig_run(rig_now() + 5);
}

/* Release sweeps run out. */
static void settle(void)
{
    rig_run(rig_now() + 1000);
}

/* The finger at (`x`, `y`) of the record `id`, down or lifted, `ms` after the boot; then a frame. */
static void finger_on(const char *id, bool down, int32_t x, int32_t y, uint32_t ms)
{
    lumilang_dump_record_t row;
    if (!rig_record(id, &row)) return;
    rig_finger(row.area.x1 + x, row.area.y1 + y, down, s_boot + ms);
    rig_run(rig_now());
}

static void finger(bool down, int32_t x, int32_t y, uint32_t ms)
{
    finger_on("ctl", down, x, y, ms);
}

/* The whole number a slider's dump row gives for its value. */
static int stands(void)
{
    lumilang_dump_record_t row = control();
    return row.text ? atoi(row.text) : -1;
}

static const char *raw(void)
{
    return rig_text("raw");
}

static const char *label_text(void)
{
    return rig_text("read");
}

static void reads_the_key(void)
{
    boot_with(DOC(SLIDER("")), "{\"sp\":21.5}");
    snprintf(got, sizeof got, "the key reads '%s'; want 21.50", raw());
    expect("bind reads a fractional key", !strcmp(raw(), "21.50"));
    server(DOC(SLIDER("")), "{\"sp\":22}");
    snprintf(got, sizeof got, "the slider stands at %d; want 22", stands());
    expect("and follows a server value when no finger holds it", stands() == 22);
}

static void finger_writes_the_key(void)
{
    boot_with(DOC(SLIDER("")), "{\"sp\":20}");
    finger(true, 50, 5, 1000);
    finger(true, 103, 5, 1020);   /* 16 + 14 x 0.515 = 23.21 */
    snprintf(got, sizeof got, "key '%s', slider %d, label '%s'; want 23.21, 23, '23'", raw(), stands(), label_text());
    expect("a finger writes the key and every bound node follows in the same frame: continuous",
           !strcmp(raw(), "23.21") && stands() == 23);
    expect("and a bound label reads the value a release would land on", !strcmp(label_text(), "23"));
    finger(true, 105, 5, 1040);   /* 23.35 snaps to 23.5 */
    snprintf(got, sizeof got, "label '%s'; want '23.5'", label_text());
    expect("a step of 0.5 reads in halves", !strcmp(label_text(), "23.5"));
    finger(false, 105, 5, 1060);
    settle();
    snprintf(got, sizeof got, "key '%s', label '%s'; want 23.50 and 23.5", raw(), label_text());
    expect("a release lands on the step", !strcmp(raw(), "23.50") && !strcmp(label_text(), "23.5"));
    snprintf(got, sizeof got, "%d reports", s_count);
    expect("bind never reaches the outside by itself", s_count == 0);
}

static void a_server_value_waits_for_the_finger(void)
{
    boot_with(DOC(SLIDER("")), "{\"sp\":20}");
    finger(true, 50, 5, 1000);
    finger(true, 105, 5, 1020);
    server(DOC(SLIDER("")), "{\"sp\":17}");
    snprintf(got, sizeof got, "key '%s'; want 23.35", raw());
    expect("a server value for a key the finger holds is kept back", !strcmp(raw(), "23.35"));
    finger(false, 105, 5, 1040);
    settle();
    server(DOC(SLIDER("")), "{\"sp\":18}");
    snprintf(got, sizeof got, "key '%s'; want 23.50", raw());
    expect("after the lift the local value is pending: the server's other value does not move it", !strcmp(raw(), "23.50"));
}

static void a_tap_sets_where_it_lands(void)
{
    boot_with(DOC(SLIDER("")), "{\"sp\":20}");
    finger(true, 150, 5, 1000);   /* 26.5: no slop passed */
    finger(false, 150, 5, 1040);
    settle();
    snprintf(got, sizeof got, "key '%s'; want 26.50", raw());
    expect("a tap on the track sets the value where it landed", !strcmp(raw(), "26.50"));
}

static void a_tall_slider_rises(void)
{
    boot_with(DOC("{\"type\":\"slider\",\"id\":\"ctl\",\"width\":20,\"height\":200,\"bind\":{\"$\":\"sp\",\"min\":16,\"max\":30,\"step\":0.5}}"),
              "{\"sp\":20}");
    lumilang_dump_record_t box = control();
    finger(true, 5, 150, 1000);
    finger(true, 5, 50, 1020);   /* a quarter from the top */
    snprintf(got, sizeof got, "key '%s', y1 %d y2 %d; want 26.50", raw(), (int) box.area.y1, (int) box.area.y2);
    expect("a slider taller than wide runs bottom to top", !strcmp(raw(), "26.50"));
    finger(false, 5, 50, 1040);   /* else the next boot's press continues this touch */
}

static void an_arc_turns(void)
{
    boot_with("{\"lumilang\":1,\"id\":\"bind\",\"root\":{\"type\":\"col\",\"children\":[" ARC ","
              "{\"type\":\"label\",\"id\":\"raw\",\"text\":\"{fixed(sp, 2)}\"}]}}", "{\"sp\":10}");
    lumilang_dump_record_t box = control();
    snprintf(got, sizeof got, "clickable %d", box.clickable);
    expect("bind makes an arc adjustable", box.clickable);
    finger(true, 100, 2, 1000);    /* twelve o'clock: 135 of 270 degrees */
    finger(true, 190, 100, 1020);   /* three o'clock: 225 of 270 degrees, 83.33 */
    snprintf(got, sizeof got, "key '%s'; want 83.33", raw());
    expect("a finger on the ring writes the key by its angle", !strcmp(raw(), "83.33"));
    finger(false, 190, 100, 1040);
    settle();
    snprintf(got, sizeof got, "key '%s'; want 83.50", raw());
    expect("and lands on a fractional step", !strcmp(raw(), "83.50"));
}

static void refused_forms(void)
{
    world();
    rig_load(DOC("{\"type\":\"slider\",\"id\":\"ctl\",\"value\":{\"$\":\"sp\"},\"bind\":{\"$\":\"other\",\"min\":0,\"max\":100}}"),
             "{\"sp\":20,\"other\":50}", &report);
    snprintf(got, sizeof got, "drag node %d, ignored %d", control().drag, (int) report.ignored_props);
    expect("beside value, bind is ignored and counted: value reads", !control().drag && report.ignored_props > 0);
    rig_load(DOC("{\"type\":\"bar\",\"id\":\"ctl\",\"bind\":{\"$\":\"sp\",\"min\":0,\"max\":100}}"), "{\"sp\":20}", &report);
    snprintf(got, sizeof got, "drag node %d, ignored %d", control().drag, (int) report.ignored_props);
    expect("a bar takes no bind", !control().drag && report.ignored_props > 0);
}

/* The press writes the instance's key: the bar outside the component reads `a.gain`, its label shows it. */
static void a_scoped_instance_writes_its_own_key(void)
{
    world();
    rig_load("{\"lumilang\":1,\"id\":\"mix\",\"components\":{\"strip\":{\"root\":{\"type\":\"box\",\"width\":200,\"children\":["
             "{\"type\":\"slider\",\"id\":\"ctl\",\"width\":200,\"height\":20,\"bind\":{\"$\":\"gain\",\"min\":0,\"max\":100}}]}}},"
             "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"strip\",\"id\":\"a\"},"
             "{\"type\":\"bar\",\"id\":\"level\",\"height\":\"6mm\",\"value\":{\"$\":\"a.gain\",\"min\":0,\"max\":100}},"
             "{\"type\":\"label\",\"id\":\"gain\",\"text\":\"{a.gain + 0}\"}]}}", "{}", &report);
    s_boot = rig_now();
    finger_on("a.ctl", true, 50, 5, 1000);
    finger_on("a.ctl", true, 100, 5, 1020);   /* 50 of 0..100 */
    snprintf(got, sizeof got, "a.gain reads '%s'; want 50", rig_text("gain"));
    expect("an instance's bound key is composed in its scope", !strcmp(rig_text("gain"), "50"));
}

/* The keypad's path: act edits the focused slider, a key moves it one step, act commits. */
static void a_key_edit_writes_the_key(void)
{
    world();
    rig_keypad();
    rig_load(DOC(SLIDER("")), "{\"sp\":20}", &report);
    lumilang_focus_key(LUMILANG_KEY_NEXT);
    lumilang_focus_key(LUMILANG_KEY_ACT);
    lumilang_focus_key(LUMILANG_KEY_RIGHT);
    lumilang_focus_key(LUMILANG_KEY_ACT);
    rig_run(rig_now() + 5);
    snprintf(got, sizeof got, "key '%s'; want 20.50", raw());
    expect("a key's commit writes the bound key", !strcmp(raw(), "20.50"));
}

RUN_ALL(reads_the_key, finger_writes_the_key, a_server_value_waits_for_the_finger,
        a_tap_sets_where_it_lands, a_tall_slider_rises, an_arc_turns, refused_forms, a_scoped_instance_writes_its_own_key,
        a_key_edit_writes_the_key)
