/*
 * Value strings (FMT-29, V5.1): text outside braces, an expression inside, one program each. The ten values of the design's
 * EXAMPLES.md and its three nested ones, drawn on the records build: what a label shows, a box's width, a class
 * picked, a flag. @req FMT-29
 *
 *     python3 panel/test/test_lumilang_value_v5.py
 */
#include "lumilang_records_rig.h"

static char got[512];

static void label_is(const char *what, const char *text, const char *state, const char *want)
{
    char doc[512];
    lumilang_report_t report;
    snprintf(doc, sizeof doc, "{\"lumilang\":1,\"id\":\"v%u\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":%s}}", (unsigned) checks, text);
    rig_load(doc, state, &report);
    snprintf(got, sizeof got, "shows \"%s\"", rig_text("l"));
    expect(what, !strcmp(rig_text("l"), want));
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
    rig_load("{\"lumilang\":1,\"id\":\"w\",\"root\":{\"type\":\"col\",\"children\":["
           "{\"type\":\"box\",\"id\":\"a\",\"height\":8,\"width\":\"{w * 4px}\"},"
           "{\"type\":\"box\",\"id\":\"b\",\"height\":8,\"width\":40},"
           "{\"type\":\"box\",\"id\":\"c\",\"height\":8,\"width\":\"{w * 1mm}\"},"
           "{\"type\":\"box\",\"id\":\"d\",\"height\":8,\"width\":\"10mm\"},"
           "{\"type\":\"box\",\"id\":\"e\",\"height\":8,\"width\":\"{w * 4}\"},"
           "{\"type\":\"box\",\"id\":\"f\",\"height\":8,\"width\":\"{x > 0 ? '{x}px' : '1%'}\"}]}}",
           "{\"w\":10,\"x\":12}", &report);
    snprintf(got, sizeof got, "a %d b %d c %d d %d e %d f %d", (int) rig_width("a"), (int) rig_width("b"), (int) rig_width("c"),
             (int) rig_width("d"), (int) rig_width("e"), (int) rig_width("f"));
    expect("3 a width in px", rig_width("a") == 40 && rig_width("b") == 40);
    expect("6 a width in mm", rig_width("c") == rig_width("d") && rig_width("d") > 0);
    expect("a bare number is px", rig_width("e") == 40);
    expect("11 a text result goes through the width's own reader", rig_width("f") == 12);
}

static void classes_and_flags(void)
{
    lumilang_report_t report;
    world();
    rig_load("{\"lumilang\":1,\"id\":\"k\",\"classes\":{\"lit\":{\"width\":30},\"dim\":{\"width\":10}},"
           "\"root\":{\"type\":\"col\",\"children\":["
           "{\"type\":\"box\",\"id\":\"p\",\"height\":8,\"class\":\"{level > 3 ? 'lit' : 'dim'}\"},"
           "{\"type\":\"box\",\"id\":\"q\",\"height\":8,\"class\":\"{mode == 'heat' ? 'lit' : 'dim'}\"},"
           "{\"type\":\"box\",\"id\":\"r\",\"height\":8,\"width\":5,\"hidden\":\"{heating == 0}\"},"
           "{\"type\":\"box\",\"id\":\"s\",\"height\":8,\"width\":5,\"hidden\":\"{heating == 1}\"}]}}",
           "{\"level\":5,\"mode\":\"cool\",\"heating\":0}", &report);
    bool first_shown = rig_width("r") >= 0, second_shown = rig_width("s") >= 0;
    snprintf(got, sizeof got, "p %d q %d r %s s %s", (int) rig_width("p"), (int) rig_width("q"),
             first_shown ? "shown" : "not shown", second_shown ? "shown" : "not shown");
    expect("4 a pick between two classes", rig_width("p") == 30);
    expect("5 a pick on a text state", rig_width("q") == 10);
    expect("9 a hidden flag: a hidden node shows nothing, a shown one shows", !first_shown && second_shown);
}

int main(void)
{
    labels();
    widths();
    classes_and_flags();
    return tally();
}
