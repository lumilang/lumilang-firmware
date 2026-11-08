/* `bind` on a slider or arc, SPEC "Drag": a one-part drag on the control's axis that writes the key locally, every bound
 * node following in the same frame, nothing reported. Numbers come from a 200 px track on 16..30, 0.07 of the range to a
 * pixel, a step of 0.5, and a ring of 200 px over 0..100 from 135 degrees for 270. @req UI-141 */
#include <stdlib.h>

#include "lumilang_test_util.h"

int lumilang_drag_debug(lv_obj_t *object, char *out, size_t cap);

static char got[320];
static int s_count;

static void on_value(const char *verb, const char *from, double value)
{
    (void) verb;
    (void) from;
    (void) value;
    s_count++;
}

#define SHOWS \
    "{\"type\":\"bar\",\"id\":\"level\",\"height\":\"6mm\",\"value\":{\"$\":\"sp\",\"min\":16,\"max\":30}}," \
    "{\"type\":\"label\",\"id\":\"read\",\"text\":\"{sp}\"}," \
    "{\"type\":\"label\",\"id\":\"raw\",\"text\":\"{fixed(sp, 2)}\"}"
#define DOC(control) "{\"lumilang\":1,\"id\":\"bind\",\"root\":{\"type\":\"col\",\"children\":[" control "," SHOWS "]}}"
#define SLIDER(more) \
    "{\"type\":\"slider\",\"id\":\"ctl\",\"width\":200,\"height\":20,\"bind\":{\"$\":\"sp\",\"min\":16,\"max\":30,\"step\":0.5}" more "}"
#define ARC "{\"type\":\"arc\",\"id\":\"ctl\",\"width\":200,\"height\":200,\"bind\":{\"$\":\"sp\",\"min\":0,\"max\":100,\"step\":0.5}}"

static lv_obj_t *control(void)
{
    return by_id(lv_screen_active(), "ctl");
}

static void boot_with(const char *doc, const char *state)
{
    world();
    lumilang_report_t report;
    render_t built = render(doc, state, &report);
    check("setup: the document built", rebuilt(&built), "nothing was built");
    listen_events(NULL, on_value);
    s_count = 0;
}

static void server(const char *doc, const char *state)
{
    lumilang_report_t report;
    lumilang_load(doc, state, &report);
}

static void settle(void)
{
    for (int frame = 0; frame < lvmock_sweeps(); frame++) lvmock_sweep_to(frame, lvmock_sweep_end(frame));
}

static void finger(lv_event_code_t code, int32_t x, int32_t y, uint32_t ms)
{
    lvmock_tick(ms);
    lvmock_point(x, y);
    lvmock_fire(control(), code);
}

/* lvmock keeps a bound value in whole numbers: the `raw` label reads the key itself, to two places. */
static int level(void)
{
    return (int) lv_bar_get_value(by_id(lv_screen_active(), "level"));
}

static const char *raw(void)
{
    return lv_label_get_text(by_id(lv_screen_active(), "raw"));
}

static const char *label_text(void)
{
    return lv_label_get_text(by_id(lv_screen_active(), "read"));
}

static void reads_the_key(void)
{
    boot_with(DOC(SLIDER("")), "{\"sp\":21.5}");
    snprintf(got, sizeof got, "the key reads '%s'; want 21.50", raw());
    expect("bind reads a fractional key", !strcmp(raw(), "21.50"));
    server(DOC(SLIDER("")), "{\"sp\":22}");
    snprintf(got, sizeof got, "the slider stands at %d; want 22", (int) lv_slider_get_value(control()));
    expect("and follows a server value when no finger holds it", lv_slider_get_value(control()) == 22);
}

static void finger_writes_the_key(void)
{
    boot_with(DOC(SLIDER("")), "{\"sp\":20}");
    finger(LV_EVENT_PRESSED, 50, 5, 1000);
    finger(LV_EVENT_PRESSING, 103, 5, 1020);   /* 16 + 14 x 0.515 = 23.21 */
    snprintf(got, sizeof got, "key '%s', bar %d, slider %d, label '%s'; want 23.21, 23, 23, '23'", raw(), level(), (int) lv_slider_get_value(control()), label_text());
    expect("a finger writes the key and every bound node follows in the same frame: continuous",
           !strcmp(raw(), "23.21") && level() == 23 && lv_slider_get_value(control()) == 23);
    expect("and a bound label reads the value a release would land on", !strcmp(label_text(), "23"));
    finger(LV_EVENT_PRESSING, 105, 5, 1040);   /* 23.35 snaps to 23.5 */
    snprintf(got, sizeof got, "label '%s'; want '23.5'", label_text());
    expect("a step of 0.5 reads in halves", !strcmp(label_text(), "23.5"));
    finger(LV_EVENT_RELEASED, 105, 5, 1060);
    settle();
    snprintf(got, sizeof got, "key '%s', label '%s'; want 23.50 and 23.5", raw(), label_text());
    expect("a release lands on the step", !strcmp(raw(), "23.50") && !strcmp(label_text(), "23.5"));
    snprintf(got, sizeof got, "%d reports", s_count);
    expect("bind never reaches the outside by itself", s_count == 0);
}

static void a_server_value_waits_for_the_finger(void)
{
    boot_with(DOC(SLIDER("")), "{\"sp\":20}");
    finger(LV_EVENT_PRESSED, 50, 5, 1000);
    finger(LV_EVENT_PRESSING, 105, 5, 1020);
    server(DOC(SLIDER("")), "{\"sp\":17}");
    snprintf(got, sizeof got, "key '%s'; want 23.35", raw());
    expect("a server value for a key the finger holds is kept back", !strcmp(raw(), "23.35"));
    finger(LV_EVENT_RELEASED, 105, 5, 1040);
    settle();
    server(DOC(SLIDER("")), "{\"sp\":18}");
    snprintf(got, sizeof got, "key '%s'; want 23.50", raw());
    expect("after the lift the local value is pending: the server's other value does not move it", !strcmp(raw(), "23.50"));
}

static void a_tap_sets_where_it_lands(void)
{
    boot_with(DOC(SLIDER("")), "{\"sp\":20}");
    finger(LV_EVENT_PRESSED, 150, 5, 1000);   /* 26.5: no slop passed */
    finger(LV_EVENT_RELEASED, 150, 5, 1040);
    settle();
    snprintf(got, sizeof got, "key '%s'; want 26.50", raw());
    expect("a tap on the track sets the value where it landed", !strcmp(raw(), "26.50"));
}

static void a_tall_slider_rises(void)
{
    boot_with(DOC("{\"type\":\"slider\",\"id\":\"ctl\",\"width\":20,\"height\":200,\"bind\":{\"$\":\"sp\",\"min\":16,\"max\":30,\"step\":0.5}}"),
              "{\"sp\":20}");
    lv_area_t box;
    lv_obj_get_coords(control(), &box);
    finger(LV_EVENT_PRESSED, box.x1 + 5, box.y1 + 150, 1000);
    finger(LV_EVENT_PRESSING, box.x1 + 5, box.y1 + 50, 1020);   /* a quarter from the top */
    snprintf(got, sizeof got, "key '%s', y1 %d y2 %d; want 26.50", raw(), (int) box.y1, (int) box.y2);
    expect("a slider taller than wide runs bottom to top", !strcmp(raw(), "26.50"));
}

static void an_arc_turns(void)
{
    boot_with("{\"lumilang\":1,\"id\":\"bind\",\"root\":{\"type\":\"col\",\"children\":[" ARC ","
              "{\"type\":\"label\",\"id\":\"raw\",\"text\":\"{fixed(sp, 2)}\"}]}}", "{\"sp\":10}");
    lv_area_t box;
    lv_obj_get_coords(control(), &box);
    int32_t centre_x = box.x1 + 100, centre_y = box.y1 + 100;
    snprintf(got, sizeof got, "clickable %d", lv_obj_has_flag(control(), LV_OBJ_FLAG_CLICKABLE));
    expect("bind makes an arc adjustable", lv_obj_has_flag(control(), LV_OBJ_FLAG_CLICKABLE));
    finger(LV_EVENT_PRESSED, centre_x, box.y1 + 2, 1000);    /* twelve o'clock: 135 of 270 degrees */
    finger(LV_EVENT_PRESSING, centre_x + 90, centre_y, 1020);      /* three o'clock: 225 of 270 degrees, 83.33 */
    snprintf(got, sizeof got, "key '%s'; want 83.33", raw());
    expect("a finger on the ring writes the key by its angle", !strcmp(raw(), "83.33"));
    finger(LV_EVENT_RELEASED, centre_x + 90, centre_y, 1040);
    settle();
    snprintf(got, sizeof got, "key '%s'; want 83.50", raw());
    expect("and lands on a fractional step", !strcmp(raw(), "83.50"));
}

static void refused_forms(void)
{
    world();
    lumilang_report_t report;
    render(DOC("{\"type\":\"slider\",\"id\":\"ctl\",\"value\":{\"$\":\"sp\"},\"bind\":{\"$\":\"other\",\"min\":0,\"max\":100}}"), "{\"sp\":20,\"other\":50}", &report);
    snprintf(got, sizeof got, "drag node %d, ignored %d", lumilang_node_is_drag(control()), (int) report.ignored_props);
    expect("beside value, bind is ignored and counted: value reads", !lumilang_node_is_drag(control()) && report.ignored_props > 0);
    render(DOC("{\"type\":\"bar\",\"id\":\"ctl\",\"bind\":{\"$\":\"sp\",\"min\":0,\"max\":100}}"), "{\"sp\":20}", &report);
    snprintf(got, sizeof got, "drag node %d, ignored %d", lumilang_node_is_drag(control()), (int) report.ignored_props);
    expect("a bar takes no bind", !lumilang_node_is_drag(control()) && report.ignored_props > 0);
}

static void a_scoped_instance_writes_its_own_key(void)
{
    boot_with("{\"lumilang\":1,\"id\":\"mix\",\"components\":{\"strip\":{\"root\":{\"type\":\"box\",\"width\":200,\"children\":["
              "{\"type\":\"slider\",\"id\":\"ctl\",\"width\":200,\"height\":20,\"bind\":{\"$\":\"gain\",\"min\":0,\"max\":100}}]}}},"
              "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"strip\",\"id\":\"a\"},"
              "{\"type\":\"bar\",\"id\":\"level\",\"height\":\"6mm\",\"value\":{\"$\":\"a.gain\",\"min\":0,\"max\":100}}]}}", "{}");
    lv_obj_t *widget = by_id(lv_screen_active(), "a.ctl");
    char keys[64] = "";
    lumilang_drag_debug(widget, keys, sizeof keys);
    snprintf(got, sizeof got, "the press writes '%s'; want 'a.gain - -'", keys);
    expect("an instance's bound key is composed in its scope", !strcmp(keys, "a.gain - -"));
}

/* lvmock has no focus group: this is what edit_end()'s commit sends once the keys have moved the widget. */
static void a_key_edit_writes_the_key(void)
{
    boot_with(DOC(SLIDER("")), "{\"sp\":20}");
    lv_slider_set_value(control(), 21, LV_ANIM_OFF);
    lvmock_fire(control(), LV_EVENT_VALUE_CHANGED);
    snprintf(got, sizeof got, "key '%s'; want 21.00", raw());
    expect("a key's commit writes the bound key", !strcmp(raw(), "21.00"));
}

RUN_ALL(reads_the_key, finger_writes_the_key, a_server_value_waits_for_the_finger,
        a_tap_sets_where_it_lands, a_tall_slider_rises, an_arc_turns, refused_forms, a_scoped_instance_writes_its_own_key,
        a_key_edit_writes_the_key)
