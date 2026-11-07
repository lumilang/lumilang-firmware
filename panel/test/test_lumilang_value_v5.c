/*
 * Value strings (FMT-29, V5.1): text outside braces, an expression inside, one program each. The ten values of the design's
 * EXAMPLES.md and its three nested ones, drawn: what a label shows, a box's width, a class picked, a flag.
 * @req FMT-29
 *
 *     python3 panel/test/test_lumilang_value_v5.py
 */
#include "lumilang_test_util.h"

static char got[512];

static const char *shown(const char *id)
{
    lv_obj_t *label = by_id(lv_screen_active(), id);
    while (label && lv_obj_get_child_count(label)) label = lv_obj_get_child(label, 0);
    return label ? lv_label_get_text(label) : "(none)";
}

static int32_t width_of(const char *id)
{
    lv_obj_t *node = by_id(lv_screen_active(), id);
    return node ? lv_obj_get_width(node) : -1;
}

static void label_is(const char *what, const char *text, const char *state, const char *want)
{
    char doc[512];
    lumilang_report_t report;
    snprintf(doc, sizeof doc, "{\"lumilang\":1,\"id\":\"v%u\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":%s}}", (unsigned) checks, text);
    render(doc, state, &report);
    snprintf(got, sizeof got, "shows \"%s\"", shown("l"));
    expect(what, !strcmp(shown("l"), want));
}

static void labels(void)
{
    world();
    label_is("1 thermostat: fixed() keeps one decimal", "\"Temp {fixed(temp, 1)} C\"", "{\"temp\":21.54}", "Temp 21.5 C");
    label_is("2 clock: pad() zero-fills", "\"{pad(floor(t / 60), 2)}:{pad(wrap(t, 60), 2)}\"", "{\"t\":125}", "02:05");
    label_is("7 a number and a percent sign", "\"Batt {level * 10}%\"", "{\"level\":7}", "Batt 70%");
    label_is("a text state shows as text", "\"Now {mode}\"", "{\"mode\":\"heat\"}", "Now heat");
    label_is("one brace is its own value", "\"{n}\"", "{\"n\":2.5}", "2.5");
    label_is("12 a quoted word and a count", "\"{level > 5 ? 'it\\\\'s {level}' : 'no'}\"", "{\"level\":7}", "it's 7");
    label_is("13 two-level pick with a unit", "\"{X > 5 ? '{X > 6 ? '{X}px' : ''}' : 'none'}\"", "{\"X\":7}", "7px");
    label_is("8 an escaped brace", "\"\\\\{literal}\"", "{}", "{literal}");
    label_is("an unclosed brace shows as written", "\"a { b\"", "{}", "a { b");
    /* an int state key is the float a cast gives (number_of_int): exact under 2^24, to nearest even past it */
    label_is("an int state of 255 is exact", "\"{a - 255}\"", "{\"a\":255}", "0");
    label_is("a negative int state is exact", "\"{a + 7}\"", "{\"a\":-7}", "0");
    label_is("2^24 + 1 rounds down to 2^24", "\"{a - 16777216}\"", "{\"a\":16777217}", "0");
    label_is("2^24 + 3 rounds to the even 2^24 + 4", "\"{a - 16777220}\"", "{\"a\":16777219}", "0");
    label_is("2^25 + 3 rounds to 2^25 + 4", "\"{a - 33554436}\"", "{\"a\":33554435}", "0");
    label_is("the smallest int32 is exact", "\"{a + 2147483648}\"", "{\"a\":-2147483648}", "0");
    label_is("the largest int32 rounds to 2^31", "\"{a - 2147483648}\"", "{\"a\":2147483647}", "0");
}

static void widths(void)
{
    lumilang_report_t report;
    world();
    render("{\"lumilang\":1,\"id\":\"w\",\"root\":{\"type\":\"col\",\"children\":["
           "{\"type\":\"box\",\"id\":\"a\",\"height\":8,\"width\":\"{w * 4px}\"},"
           "{\"type\":\"box\",\"id\":\"b\",\"height\":8,\"width\":40},"
           "{\"type\":\"box\",\"id\":\"c\",\"height\":8,\"width\":\"{w * 1mm}\"},"
           "{\"type\":\"box\",\"id\":\"d\",\"height\":8,\"width\":\"10mm\"},"
           "{\"type\":\"box\",\"id\":\"e\",\"height\":8,\"width\":\"{w * 4}\"},"
           "{\"type\":\"box\",\"id\":\"f\",\"height\":8,\"width\":\"{x > 0 ? '{x}px' : '1%'}\"}]}}",
           "{\"w\":10,\"x\":12}", &report);
    snprintf(got, sizeof got, "a %d b %d c %d d %d e %d f %d", (int) width_of("a"), (int) width_of("b"), (int) width_of("c"),
             (int) width_of("d"), (int) width_of("e"), (int) width_of("f"));
    expect("3 a width in px", width_of("a") == 40 && width_of("b") == 40);
    expect("6 a width in mm", width_of("c") == width_of("d") && width_of("d") > 0);
    expect("a bare number is px", width_of("e") == 40);
    expect("11 a text result goes through the width's own reader", width_of("f") == 12);
}

static void classes_and_flags(void)
{
    lumilang_report_t report;
    world();
    render("{\"lumilang\":1,\"id\":\"k\",\"classes\":{\"lit\":{\"width\":30},\"dim\":{\"width\":10}},"
           "\"root\":{\"type\":\"col\",\"children\":["
           "{\"type\":\"box\",\"id\":\"p\",\"height\":8,\"class\":\"{level > 3 ? 'lit' : 'dim'}\"},"
           "{\"type\":\"box\",\"id\":\"q\",\"height\":8,\"class\":\"{mode == 'heat' ? 'lit' : 'dim'}\"},"
           "{\"type\":\"box\",\"id\":\"r\",\"height\":8,\"width\":5,\"hidden\":\"{heating == 0}\"},"
           "{\"type\":\"box\",\"id\":\"s\",\"height\":8,\"width\":5,\"hidden\":\"{heating == 1}\"}]}}",
           "{\"level\":5,\"mode\":\"cool\",\"heating\":0}", &report);
    lv_obj_t *r = by_id(lv_screen_active(), "r"), *s = by_id(lv_screen_active(), "s");
    snprintf(got, sizeof got, "p %d q %d r %s s %s", (int) width_of("p"), (int) width_of("q"),
             r && lv_obj_has_flag(r, LV_OBJ_FLAG_HIDDEN) ? "hidden" : "shown", s && lv_obj_has_flag(s, LV_OBJ_FLAG_HIDDEN) ? "hidden" : "shown");
    expect("4 a pick between two classes", width_of("p") == 30);
    expect("5 a pick on a text state", width_of("q") == 10);
    expect("9 a hidden flag: a hidden node builds nothing", !r && s && !lv_obj_has_flag(s, LV_OBJ_FLAG_HIDDEN));
}

int main(void)
{
    (void) rebuilt;
    labels();
    widths();
    classes_and_flags();
    return tally();
}
