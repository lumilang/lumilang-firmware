/*
 * UI-106 - a text field and the system keyboard it opens: what it shows, what the keys type, what enter reports.
 *
 *     python3 panel/test/test_lumilang_input.py
 *
 * The keys are driven by role (lumilang_focus_key), the path a keypad board takes and one that needs no pointer:
 * the first key shows the ring on the first key of the page, act types the key under the ring.
 */
#include "lumilang_test_util.h"
#include "lumilang_dump.h"
#include "lumilang_keyboard_math.h"   /* the number parse, pure */

static char got[1024];
static lumilang_report_t rep;
static int s_texts;
static char s_text[260], s_verb[48], s_from[48];
static bool s_secret;
static int s_values, s_verbs;
static double s_value;

static void on_event(const lumilang_event_t *event)
{
    if (event->kind == LUMILANG_EVENT_VERB) {
        s_verbs++;
        snprintf(s_verb, sizeof s_verb, "%s", event->verb);
    }
    if (event->kind == LUMILANG_EVENT_VALUE) {
        s_values++;
        s_value = event->value;
        snprintf(s_verb, sizeof s_verb, "%s", event->verb);
    }
    if (event->kind != LUMILANG_EVENT_TEXT) return;
    s_texts++;
    snprintf(s_text, sizeof s_text, "%s", event->text);
    snprintf(s_verb, sizeof s_verb, "%s", event->verb);
    snprintf(s_from, sizeof s_from, "%s", event->from);
    s_secret = event->secret;
}

#define FIELD(kind, more) \
    "{\"lumilang\":1,\"id\":\"t\",\"root\":{\"type\":\"col\",\"children\":[" \
    "{\"type\":\"input\",\"id\":\"f\",\"kind\":\"" kind "\"" more ",\"on\":{\"submit\":\"f.set\"}}]}}"

static const char *shown(void)
{
    static char out[260];
    const char *text = lumilang_input_text(by_id(lv_screen_active(), "f"), out, sizeof out);
    return text ? text : "(no field)";
}

static void key(lumilang_key_role_t role, int times)
{
    while (times--) lumilang_focus_key(role);
}

/* Open the field's keyboard and show the ring on its first key. */
static void open_keys(void)
{
    lvmock_fire(by_id(lv_screen_active(), "f"), LV_EVENT_CLICKED);
    key(LUMILANG_KEY_NEXT, 1);
}

static void test_text(void)
{
    start("a bound value shows; the keys type after it; enter reports the text");
    s_texts = 0;
    render(FIELD("text", ",\"value\":{\"$\":\"name\"},\"max_length\":4"), "{\"name\":\"Ab\"}", &rep);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("the server's value", !strcmp(shown(), "Ab"));
    open_keys();
    expect("the keyboard is up", lumilang_keyboard_open());
    key(LUMILANG_KEY_ACT, 1);                       /* q */
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("q typed", !strcmp(shown(), "Abq"));
    lumilang_patch("{\"name\":\"Server\"}", &rep);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("a server change waits while someone types", !strcmp(shown(), "Abq"));
    key(LUMILANG_KEY_RIGHT, 1);
    key(LUMILANG_KEY_ACT, 2);                       /* w, then one past max_length 4 */
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("max_length refuses the fifth character", !strcmp(shown(), "Abqw"));
    key(LUMILANG_KEY_PREV, 2);                      /* from w: q, then wrap to enter */
    key(LUMILANG_KEY_ACT, 1);
    snprintf(got, sizeof got, "%d text(s), '%s' %s from %s, secret %d", s_texts, s_text, s_verb, s_from, s_secret);
    expect("one report with the text", s_texts == 1 && !strcmp(s_text, "Abqw") && !strcmp(s_verb, "f.set")
           && !strcmp(s_from, "f") && !s_secret);
    expect("the keyboard closes", !lumilang_keyboard_open());
    lumilang_patch("{\"name\":\"Ser\\u0001ver\"}", &rep);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("after enter the server's value shows again, a control character removed", !strcmp(shown(), "Serv"));
    passed();
}

static void test_pin(void)
{
    start("a pin types from the number pad, keeps its leading zero, needs min_length");
    s_texts = 0;
    render(FIELD("pin", ",\"min_length\":3,\"max_length\":8"), NULL, &rep);
    open_keys();                                  /* ring on 1; the pad is 1-9, delete, 0, enter */
    key(LUMILANG_KEY_PREV, 2);                       /* 0 */
    key(LUMILANG_KEY_ACT, 1);
    key(LUMILANG_KEY_NEXT, 6);                       /* enter, 1, 2, 3, 4, 5: wraps through enter to 5 */
    key(LUMILANG_KEY_PREV, 1);                       /* 4 */
    key(LUMILANG_KEY_ACT, 1);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("the pin shows bullets", !strcmp(shown(), "\xe2\x80\xa2\xe2\x80\xa2"));
    key(LUMILANG_KEY_JUMP_NEXT, 2);                  /* 4 + 10, held at the last key: enter */
    key(LUMILANG_KEY_ACT, 1);
    expect("two digits are short of min_length 3: no report", s_texts == 0 && lumilang_keyboard_open());
    key(LUMILANG_KEY_PREV, 1);                       /* 0 */
    key(LUMILANG_KEY_ACT, 1);
    key(LUMILANG_KEY_NEXT, 1);
    key(LUMILANG_KEY_ACT, 1);
    snprintf(got, sizeof got, "%d text(s), '%s', secret %d, shows '%s'", s_texts, s_text, s_secret, shown());
    expect("'040' reported as text, a secret, the field wiped", s_texts == 1 && !strcmp(s_text, "040") && s_secret
           && !strcmp(shown(), ""));
    passed();
}

static void test_password(void)
{
    start("a password shows bullets, never takes a value, and back closes its keyboard");
    render(FIELD("password", ",\"placeholder\":\"Password\""), NULL, &rep);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("the placeholder while empty", !strcmp(shown(), "Password"));
    open_keys();
    key(LUMILANG_KEY_ACT, 3);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("three bullets", !strcmp(shown(), "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2"));
    expect("back closes the keyboard", lumilang_focus_back() && !lumilang_keyboard_open());
    expect("a second back is the system's", !lumilang_focus_back());
    passed();
}

static void test_language(void)
{
    start("a German keyboard is QWERTZ");
    lumilang_set_keyboard_language("de");
    render(FIELD("text", ""), NULL, &rep);
    open_keys();
    key(LUMILANG_KEY_RIGHT, 5);                      /* q w e r t z */
    key(LUMILANG_KEY_ACT, 1);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("z where y is in English", !strcmp(shown(), "z"));
    lumilang_focus_back();
    lumilang_set_keyboard_language("en");
    passed();
}

static lv_obj_t *keyboard_sheet(void)
{
    lv_obj_t *top = lv_layer_top(), *sheet = NULL;
    for (uint32_t index = 0; !sheet && index < lv_obj_get_child_count(top); index++)
        sheet = by_id(lv_obj_get_child(top, index), "sys_kb.sheet");
    return sheet;
}

static int keyboard_keys(void)
{
    return lumilang_keyboard_keys(keyboard_sheet());
}

/* The width of key `index` on the sheet, in px. */
static int32_t key_width(int index)
{
    lv_area_t area = { 0 };
    char name[32];
    return lumilang_keyboard_key(keyboard_sheet(), index, &area, name) ? lv_area_get_width(&area) : 0;
}

static void test_compact(void)
{
    start("a 49 mm wide panel types on a multi-tap pad");
    lvmock_boot(320, 240);
    lumilang_set_dpi(167);
    render(FIELD("text", ""), NULL, &rep);
    open_keys();
    snprintf(got, sizeof got, "%d keys", keyboard_keys());
    expect("four rows of four columns, space two wide", keyboard_keys() == 15);
    key(LUMILANG_KEY_RIGHT, 1);                      /* abc2 */
    key(LUMILANG_KEY_ACT, 2);
    key(LUMILANG_KEY_RIGHT, 1);                      /* def3 */
    key(LUMILANG_KEY_ACT, 1);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("two taps on abc are b, another key starts a new letter", !strcmp(shown(), "bd"));
    lumilang_focus_back();
    lvmock_boot(480, 480);
    lumilang_set_dpi(170);
    render(FIELD("text", ""), NULL, &rep);
    open_keys();
    snprintf(got, sizeof got, "%d keys", keyboard_keys());
    expect("72 mm wide: the full rows", keyboard_keys() > 30);
    lumilang_focus_back();
    passed();
}

static void test_rebuild(void)
{
    start("a rebuild under the keyboard keeps the typing; a document without the field closes it");
    lvmock_defer_async(true);
    render(FIELD("text", ""), NULL, &rep);
    open_keys();
    key(LUMILANG_KEY_ACT, 2);
    render(FIELD("text", ",\"placeholder\":\"new\""), NULL, &rep);   /* new text: the document is built again */
    lvmock_run_async();
    snprintf(got, sizeof got, "shows '%s', keyboard %d", shown(), lumilang_keyboard_open());
    expect("the typing carried over, the keyboard still up", !strcmp(shown(), "qq") && lumilang_keyboard_open());
    key(LUMILANG_KEY_ACT, 1);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("the keys type into the rebuilt field", !strcmp(shown(), "qqq"));
    render("{\"lumilang\":1,\"id\":\"t\",\"root\":{\"type\":\"label\",\"text\":\"gone\"}}", NULL, &rep);
    lvmock_run_async();
    expect("no field to type into: the keyboard closed", !lumilang_keyboard_open());
    lvmock_defer_async(false);
    passed();
}

static void test_submit_set(void)
{
    start("enter's `set` hides the field it came from: the keyboard closes, nothing is left");
    lvmock_defer_async(true);
    render("{\"lumilang\":1,\"id\":\"t\",\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"input\",\"id\":\"f\","
           "\"hidden\":{\"expr\":\"open == 0\"},\"on\":{\"submit\":{\"set\":{\"open\":0}}}}]}}", "{\"open\":1}", &rep);
    open_keys();
    key(LUMILANG_KEY_ACT, 1);
    key(LUMILANG_KEY_PREV, 1);                       /* wraps to enter */
    key(LUMILANG_KEY_ACT, 1);
    lvmock_run_async();
    snprintf(got, sizeof got, "keyboard %d, field %p", lumilang_keyboard_open(), (void *) by_id(lv_screen_active(), "f"));
    expect("the field is gone and so is the keyboard", !lumilang_keyboard_open() && !by_id(lv_screen_active(), "f"));
    lvmock_defer_async(false);
    passed();
}

static void test_number(void)
{
    start("a number field types on the number pad, keeps its places and range, and reports a number (UI-107)");
    s_values = s_texts = 0;
    render(FIELD("number", ",\"value\":{\"$\":\"t\"},\"min\":-5,\"max\":30,\"decimals\":1"), "{\"t\":21.5}", &rep);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("the server's number with one place", !strcmp(shown(), "21.5"));
    open_keys();                                  /* 1 2 3 delete / 4 5 6 sign / 7 8 9 . / 0 enter */
    snprintf(got, sizeof got, "%d keys", keyboard_keys());
    expect("the pad has its sign and point keys", keyboard_keys() == 14);
    snprintf(got, sizeof got, "key 1 is %d px, 0 is %d px", (int) key_width(0), (int) key_width(12));
    expect("four columns across 480 px: a digit over 100 px, the 0 three of them", key_width(0) > 100 && key_width(12) > 3 * 100);
    key(LUMILANG_KEY_ACT, 1);                        /* 1: a second place */
    key(LUMILANG_KEY_NEXT, 3);
    key(LUMILANG_KEY_ACT, 1);                        /* delete */
    key(LUMILANG_KEY_NEXT, 5);
    key(LUMILANG_KEY_ACT, 2);                        /* 7, then 7 again: a second place */
    key(LUMILANG_KEY_NEXT, 3);
    key(LUMILANG_KEY_ACT, 1);                        /* . : a second point */
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("one place, one point", !strcmp(shown(), "21.7"));
    key(LUMILANG_KEY_PREV, 4);
    key(LUMILANG_KEY_ACT, 1);                        /* sign */
    key(LUMILANG_KEY_NEXT, 6);
    key(LUMILANG_KEY_ACT, 1);                        /* enter at -21.7 */
    snprintf(got, sizeof got, "shows '%s', %d value(s), keyboard %d", shown(), s_values, lumilang_keyboard_open());
    expect("-21.7 is below min -5: no report, the keyboard stays", !strcmp(shown(), "-21.7") && !s_values && lumilang_keyboard_open());
    key(LUMILANG_KEY_PREV, 6);
    key(LUMILANG_KEY_ACT, 1);                        /* sign off */
    key(LUMILANG_KEY_NEXT, 6);
    key(LUMILANG_KEY_ACT, 1);
    snprintf(got, sizeof got, "%d value(s) %g %s, %d text(s), keyboard %d", s_values, s_value, s_verb, s_texts, lumilang_keyboard_open());
    expect("21.7 reported once as a number, no text", s_values == 1 && s_value > 21.69 && s_value < 21.71 && !strcmp(s_verb, "f.set")
           && !s_texts && !lumilang_keyboard_open());
    render(FIELD("number", ""), NULL, &rep);
    open_keys();
    snprintf(got, sizeof got, "%d keys", keyboard_keys());
    expect("0 to 100 with no places: no sign, no point", keyboard_keys() == 12);
    lumilang_focus_back();
    passed();
}

static void test_number_parse(void)
{
    start("a number field's text parses only as a number");
    double value = 0;
    expect("-12.5", keyboard_number_parse("-12.5", &value) && value == -12.5);
    expect(".5", keyboard_number_parse(".5", &value) && value == 0.5);
    expect("a lone sign, a lone point, two points", !keyboard_number_parse("-", &value) && !keyboard_number_parse(".", &value)
           && !keyboard_number_parse("1.2.3", &value) && !keyboard_number_parse("", &value));
    passed();
}

/* The P4 7B: 3 mm is 20 px across at 168.11 dpi and 21 down at 176.18; 20 on the mean. @req HW-95 */
static void test_key_reach(void)
{
    start("a press beside a key reaches it within 3 mm on each axis");
    keyboard_plan_t plan = {.count = 1, .keys = {{.x = 0, .y = 0, .w = 10, .h = 10}}};
    expect("21 px below its centre: 3 mm down", keyboard_key_at(&plan, 5, 26, 20, 21) == 0);
    expect("21 px right of it: past 3 mm across", keyboard_key_at(&plan, 26, 5, 20, 21) == -1);
    expect("square pixels: the circle it was", keyboard_key_at(&plan, 19, 19, 20, 20) == 0 && keyboard_key_at(&plan, 20, 20, 20, 20) == -1);
    passed();
}

#define MODES ",\"options\":[\"off\",{\"value\":\"heat\",\"label\":\"Heat\"},{\"value\":\"cool\",\"label\":\"Cool\"}]"

static void test_select(void)
{
    start("a select shows its value's label, lists its options, and a picked one reports its value (UI-109)");
    s_texts = 0;
    render(FIELD("select", MODES ",\"value\":{\"$\":\"m\"}"), "{\"m\":\"heat\"}", &rep);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("the label of the server's value", !strcmp(shown(), "Heat"));
    open_keys();
    snprintf(got, sizeof got, "%d keys", keyboard_keys());
    expect("one key per option", keyboard_keys() == 3);
    key(LUMILANG_KEY_ACT, 1);                        /* the ring's first key: off */
    snprintf(got, sizeof got, "%d text(s) '%s', keyboard %d, shows '%s'", s_texts, s_text, lumilang_keyboard_open(), shown());
    expect("the value reported once as text, the list closed", s_texts == 1 && !strcmp(s_text, "off") && !lumilang_keyboard_open()
           && !strcmp(shown(), "off"));
    lumilang_patch("{\"m\":\"cool\"}", &rep);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("the server's next value shows", !strcmp(shown(), "Cool"));
    lumilang_patch("{\"m\":\"auto\"}", &rep);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("a value no option has shows nothing chosen", !strcmp(shown(), ""));
    passed();
}

static void test_segmented(void)
{
    start("a segmented field picks in place, with no list, and reports at once (UI-109)");
    s_texts = 0;
    render(FIELD("segmented", MODES ",\"value\":\"heat\""), NULL, &rep);
    lvmock_fire(by_id(lv_screen_active(), "f"), LV_EVENT_CLICKED);   /* no pointer: a key's act takes the next one */
    snprintf(got, sizeof got, "%d text(s) '%s', keyboard %d, shows '%s'", s_texts, s_text, lumilang_keyboard_open(), shown());
    expect("cool reported, no keyboard", s_texts == 1 && !strcmp(s_text, "cool") && !lumilang_keyboard_open() && !strcmp(shown(), "Cool"));
    passed();
}

static void test_multiselect(void)
{
    start("a multiselect ticks options in its list and reports the ticked values on OK (UI-110)");
    s_texts = 0;
    render(FIELD("multiselect", MODES ",\"value\":\"heat\""), NULL, &rep);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("the ticked label", !strcmp(shown(), "Heat"));
    open_keys();
    snprintf(got, sizeof got, "%d keys", keyboard_keys());
    expect("three options and OK", keyboard_keys() == 4);
    key(LUMILANG_KEY_ACT, 1);                        /* tick off */
    snprintf(got, sizeof got, "shows '%s', %d text(s)", shown(), s_texts);
    expect("ticked in the options' order, nothing sent yet", !strcmp(shown(), "off, Heat") && !s_texts && lumilang_keyboard_open());
    key(LUMILANG_KEY_NEXT, 1);
    key(LUMILANG_KEY_ACT, 1);                        /* untick heat */
    key(LUMILANG_KEY_NEXT, 2);
    key(LUMILANG_KEY_ACT, 1);                        /* OK */
    snprintf(got, sizeof got, "%d text(s) '%s', keyboard %d", s_texts, s_text, lumilang_keyboard_open());
    expect("the ticked values reported once, joined", s_texts == 1 && !strcmp(s_text, "off") && !lumilang_keyboard_open());
    passed();
}

static void test_pattern(void)
{
    start("a text field's pattern holds enter back until the text matches (UI-112)");
    s_texts = 0;
    render(FIELD("text", ",\"pattern\":\"email\""), NULL, &rep);
    open_keys();
    key(LUMILANG_KEY_ACT, 1);                        /* q */
    key(LUMILANG_KEY_PREV, 1);                       /* wraps to enter */
    key(LUMILANG_KEY_ACT, 1);
    snprintf(got, sizeof got, "%d text(s), keyboard %d", s_texts, lumilang_keyboard_open());
    expect("q is no e-mail address: nothing sent, the keyboard stays", !s_texts && lumilang_keyboard_open());
    lumilang_focus_back();
    expect("name@host.tld", keyboard_pattern_matches("ann@home.example", KEYBOARD_PATTERN_EMAIL)
           && !keyboard_pattern_matches("ann@home", KEYBOARD_PATTERN_EMAIL) && !keyboard_pattern_matches("@a.b", KEYBOARD_PATTERN_EMAIL)
           && !keyboard_pattern_matches("a@b..c", KEYBOARD_PATTERN_EMAIL) && !keyboard_pattern_matches("a b@c.d", KEYBOARD_PATTERN_EMAIL));
    expect("digits, hostname, hexadecimal", keyboard_pattern_matches("0420", KEYBOARD_PATTERN_DIGITS)
           && !keyboard_pattern_matches("4a", KEYBOARD_PATTERN_DIGITS) && keyboard_pattern_matches("nas-1.local", KEYBOARD_PATTERN_HOSTNAME)
           && !keyboard_pattern_matches("nas_1", KEYBOARD_PATTERN_HOSTNAME) && keyboard_pattern_matches("0aF9", KEYBOARD_PATTERN_HEX)
           && !keyboard_pattern_matches("0g", KEYBOARD_PATTERN_HEX));
    passed();
}

#define LAYERED(dismiss) \
    "{\"lumilang\":1,\"id\":\"t\",\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"input\",\"id\":\"f\",\"on\":{\"submit\":\"f.set\"}}]}," \
    "\"layers\":[{\"id\":\"ask\",\"anchor\":\"center\",\"dismiss\":\"" dismiss "\",\"on\":{\"dismiss\":{\"emit\":\"ask.close\"}}," \
    "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"button\",\"id\":\"yes\",\"text\":\"Yes\",\"on\":{\"tap\":\"ask.yes\"}}]}}]}"

static void test_back(void)
{
    start("back dismisses a tap_outside layer as a tap on its scrim, and leaves any other to the app (UI-111)");
    s_verbs = 0;
    render(LAYERED("tap_outside"), NULL, &rep);
    snprintf(got, sizeof got, "%d verb(s) '%s'", s_verbs, s_verb);
    expect("a key board's back reports the layer's dismiss", lumilang_focus_back() && s_verbs == 1 && !strcmp(s_verb, "ask.close"));
    expect("a touch panel's back does the same", lumilang_back() && s_verbs == 2);
    render(LAYERED("button"), NULL, &rep);
    expect("a layer dismissed by its own button is not back's: the app's back", !lumilang_back() && s_verbs == 2);
    render(FIELD("text", ""), NULL, &rep);
    open_keys();
    expect("a touch panel's back closes the keyboard first", lumilang_back() && !lumilang_keyboard_open());
    expect("and with nothing up, back is the app's", !lumilang_back());
    passed();
}

#define STEPPER \
    "{\"lumilang\":1,\"id\":\"t\",\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"label\",\"id\":\"v\",\"text\":{\"$\":\"t\"}}," \
    "{\"type\":\"button\",\"id\":\"up\",\"text\":\"+\",\"on\":{\"tap\":{\"set\":{\"t\":{\"expr\":\"t + 1\"}}}," \
    "\"repeat\":{\"set\":{\"t\":{\"expr\":\"t + 1\"}}}}}]}}"

static const char *value_shown(void)
{
    return lv_label_get_text(by_id(lv_screen_active(), "v"));
}

/* Hold `up` for `ms`, LVGL's repeat every 100 ms from the long press at 400 ms, then let go. */
static void hold_up(uint32_t start, uint32_t ms)
{
    lv_obj_t *up = by_id(lv_screen_active(), "up");
    lvmock_tick(start);
    lvmock_fire(up, LV_EVENT_PRESSED);
    for (uint32_t at = 500; at <= ms; at += 100) {
        lvmock_tick(start + at);
        lvmock_fire(up, LV_EVENT_LONG_PRESSED_REPEAT);
    }
    lvmock_fire(up, LV_EVENT_CLICKED);
    lvmock_run_async();
}

static void test_repeat(void)
{
    start("a held stepper runs every 200 ms, its release is no extra tap, and a run stops at 50 (UI-108)");
    render(STEPPER, "{\"t\":0}", &rep);
    hold_up(1000, 1300);                          /* repeats at 500..1300 ms: through at 500, 700, 900, 1100, 1300 */
    snprintf(got, sizeof got, "shows '%s'", value_shown());
    expect("five steps in 1.3 s, none for the release", !strcmp(value_shown(), "5"));
    lvmock_tick(5000);
    lvmock_fire(by_id(lv_screen_active(), "up"), LV_EVENT_PRESSED);
    lvmock_fire(by_id(lv_screen_active(), "up"), LV_EVENT_CLICKED);
    lvmock_run_async();
    snprintf(got, sizeof got, "shows '%s'", value_shown());
    expect("a short press is one tap", !strcmp(value_shown(), "6"));
    hold_up(10000, 20500);                        /* 100 steps' worth of holding */
    snprintf(got, sizeof got, "shows '%s'", value_shown());
    expect("the run stops at 50 steps", !strcmp(value_shown(), "56"));
    passed();
}

static void setup(void)
{
    world();
    lvmock_boot(480, 480);
    lumilang_set_dpi(170);
    lumilang_on_event(on_event);
    (void) rebuilt;
}

RUN_ALL(setup, test_back, test_repeat, test_text, test_pin, test_password, test_language, test_compact, test_rebuild, test_submit_set,
        test_number, test_number_parse, test_key_reach, test_select, test_segmented,
        test_multiselect, test_pattern)
