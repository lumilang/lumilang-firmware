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

static char got[1024];
static lumilang_report_t rep;
static int s_texts;
static char s_text[260], s_verb[48], s_from[48];
static bool s_secret;

static void on_event(const lumilang_event_t *event)
{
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

static int keyboard_keys(void)
{
    lv_obj_t *top = lv_layer_top(), *sheet = NULL;
    for (uint32_t index = 0; !sheet && index < lv_obj_get_child_count(top); index++)
        sheet = by_id(lv_obj_get_child(top, index), "sys_kb.sheet");
    return lumilang_keyboard_keys(sheet);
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

static void setup(void)
{
    world();
    lvmock_boot(480, 480);
    lumilang_set_dpi(170);
    lumilang_on_event(on_event);
    (void) rebuilt;
}

RUN_ALL(setup, test_text, test_pin, test_password, test_language, test_compact, test_rebuild, test_submit_set)
