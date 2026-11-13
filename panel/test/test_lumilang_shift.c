/* UI-106: the keyboard's shift. Shift is "one capital, held for all" (SPEC, The keyboard is the device's), and a capital is
 * what Unicode makes of the letter: keyboard_upper() against the case table of U+0000..U+00FF generated from Unicode (a
 * letter with no capital in that block, like the sharp s and y-diaeresis, stays), then a shift tapped on the keys of the
 * records build. @req UI-106 */
#include "lumilang_records_rig.h"
#include "lumilang_input.h"
#include "lumilang_keyboard_math.h"

static char got[320];
static lumilang_report_t report;

/* Unicode's upper case for each character of U+0000..U+00FF that has a different one in that block: lower, capital. */
static const unsigned short CAPITALS[][2] = {
    {0x61, 0x41}, {0x62, 0x42}, {0x63, 0x43}, {0x64, 0x44}, {0x65, 0x45}, {0x66, 0x46}, {0x67, 0x47}, {0x68,
    0x48}, {0x69, 0x49}, {0x6A, 0x4A}, {0x6B, 0x4B}, {0x6C, 0x4C}, {0x6D, 0x4D}, {0x6E, 0x4E}, {0x6F, 0x4F},
    {0x70, 0x50}, {0x71, 0x51}, {0x72, 0x52}, {0x73, 0x53}, {0x74, 0x54}, {0x75, 0x55}, {0x76, 0x56}, {0x77,
    0x57}, {0x78, 0x58}, {0x79, 0x59}, {0x7A, 0x5A}, {0xE0, 0xC0}, {0xE1, 0xC1}, {0xE2, 0xC2}, {0xE3, 0xC3},
    {0xE4, 0xC4}, {0xE5, 0xC5}, {0xE6, 0xC6}, {0xE7, 0xC7}, {0xE8, 0xC8}, {0xE9, 0xC9}, {0xEA, 0xCA}, {0xEB,
    0xCB}, {0xEC, 0xCC}, {0xED, 0xCD}, {0xEE, 0xCE}, {0xEF, 0xCF}, {0xF0, 0xD0}, {0xF1, 0xD1}, {0xF2, 0xD2},
    {0xF3, 0xD3}, {0xF4, 0xD4}, {0xF5, 0xD5}, {0xF6, 0xD6}, {0xF8, 0xD8}, {0xF9, 0xD9}, {0xFA, 0xDA}, {0xFB,
    0xDB}, {0xFC, 0xDC}, {0xFD, 0xDD}, {0xFE, 0xDE}
};

static unsigned short capital_of(unsigned short code)
{
    for (unsigned index = 0; index < sizeof CAPITALS / sizeof *CAPITALS; index++)
        if (CAPITALS[index][0] == code) return CAPITALS[index][1];
    return code;
}

/* `code` in UTF-8, into `out`; the byte count. */
static unsigned utf8(unsigned short code, char out[3])
{
    if (code < 0x80) {
        out[0] = (char) code;
        return 1;
    }
    out[0] = (char) (0xC0 | code >> 6);
    out[1] = (char) (0x80 | (code & 0x3F));
    return 2;
}

static void every_latin_one_character(void)
{
    int wrong = 0;
    for (unsigned short code = 1; code < 0x100 && wrong < 3; code++) {
        char in[4] = { 0 }, want[4] = { 0 }, out[KEYBOARD_CHAR_MAX + 1];
        utf8(code, in);
        unsigned bytes = utf8(capital_of(code), want);
        keyboard_upper(in, out);
        if (strlen(out) != bytes || memcmp(out, want, bytes)) {
            snprintf(got, sizeof got, "U+%04X became %02X %02X (%zu byte(s)), Unicode says U+%04X", code, (unsigned char) out[0],
                     (unsigned char) out[1], strlen(out), capital_of(code));
            wrong++;
            check("every character of U+0001..U+00FF takes its Unicode capital, or stays", false, got);
        }
    }
    check("every character of U+0001..U+00FF takes its Unicode capital, or stays", !wrong, got);
}

static void other_characters_stay(void)
{
    static const char *const SAME[] = { "\xC4\x81", "\xC5\xBF", "\xE2\x82\xAC", "\xF0\x9F\x98\x80", "\xC2\xB5", "\xC3\x9F", "\xC3\xBF", "\xC3\xB7", "\xD0\xB0" };
    int wrong = 0;
    for (unsigned index = 0; index < sizeof SAME / sizeof *SAME; index++) {
        char out[KEYBOARD_CHAR_MAX + 1];
        keyboard_upper(SAME[index], out);
        if (strcmp(out, SAME[index])) {
            snprintf(got, sizeof got, "character %u changed to bytes starting %02X", index, (unsigned char) out[0]);
            wrong++;
        }
    }
    check("a character with no capital in the faces (euro, a with macron, sharp s, y-diaeresis, division sign, cyrillic a) stays", !wrong, got);
}

/* The field's text as the glass shows it. */
static const char *shown(void)
{
    return rig_text("f");
}

static void key(lumilang_key_role_t role, int times)
{
    for (int turn = 0; turn < times; turn++) lumilang_focus_key(role);
}

/* A tap at (`x`, `y`): down, lifted 50 ms later. */
static void tap(int32_t x, int32_t y)
{
    rig_finger(x, y, true, rig_now() + 20);
    rig_finger(x, y, false, rig_now() + 50);
    rig_run(rig_now() + 5);
}

static void open_keys(void)
{
    if (lumilang_keyboard_open()) tap(0, 0);   /* the records keyboard outlives its screen: close it first */
    world();
    rig_boot(480, 480);
    lumilang_set_dpi(170);
    rig_load("{\"lumilang\":1,\"id\":\"t\",\"root\":{\"type\":\"col\",\"children\":["
             "{\"type\":\"input\",\"id\":\"f\",\"kind\":\"text\"}]}}", NULL, &report);
    lumilang_dump_record_t field;
    check("setup: the document built", rig_record("f", &field), "no field is shown");
    tap((field.area.x1 + field.area.x2) / 2, (field.area.y1 + field.area.y2) / 2);
    key(LUMILANG_KEY_NEXT, 1);   /* the ring on q */
}

static void shift_for_one_capital(void)
{
    open_keys();
    key(LUMILANG_KEY_DOWN, 2);   /* a, then shift */
    key(LUMILANG_KEY_ACT, 1);
    key(LUMILANG_KEY_RIGHT, 1);  /* z */
    key(LUMILANG_KEY_ACT, 2);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("shift is for one capital: the next letter, and the one after is small", !strcmp(shown(), "Zz"));
    open_keys();
    key(LUMILANG_KEY_DOWN, 2);
    key(LUMILANG_KEY_ACT, 2);    /* shift on, shift off */
    key(LUMILANG_KEY_RIGHT, 1);
    key(LUMILANG_KEY_ACT, 1);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("shift tapped again before a letter is off", !strcmp(shown(), "z"));
}

static void shift_on_the_accents(void)
{
    open_keys();
    key(LUMILANG_KEY_DOWN, 2);
    key(LUMILANG_KEY_ACT, 1);    /* shift on */
    key(LUMILANG_KEY_RIGHT, 1);  /* z */
    key(LUMILANG_KEY_DOWN, 1);   /* the accents key */
    key(LUMILANG_KEY_ACT, 1);    /* its page, the ring on the first accent */
    key(LUMILANG_KEY_ACT, 1);
    key(LUMILANG_KEY_RIGHT, 6);  /* e acute */
    key(LUMILANG_KEY_ACT, 1);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("shift carries to the accents page: a grave capital, then the next accent small", !strcmp(shown(), "\xC3\x80\xC3\xA9"));
}

/* A finger on the key called `name` for a long press, read every 20 ms as a touch panel does: the keyboard's shift is held. */
static void hold_key(const char *name)
{
    int32_t x, y;
    if (!rig_key(name, &x, &y)) return;
    uint32_t down = rig_now() + 20;
    for (uint32_t ms = down; ms <= down + 1000; ms += 20) rig_finger(x, y, true, ms);
    rig_finger(x, y, false, rig_now() + 20);
    rig_run(rig_now() + 5);
}

static void shift_held_for_all(void)
{
    open_keys();
    hold_key("shift");
    key(LUMILANG_KEY_ACT, 2);    /* q, q */
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("a held shift is for all: every letter is a capital until it is tapped", !strcmp(shown(), "QQ"));
    key(LUMILANG_KEY_DOWN, 2);   /* shift */
    key(LUMILANG_KEY_ACT, 1);
    key(LUMILANG_KEY_RIGHT, 1);  /* z */
    key(LUMILANG_KEY_ACT, 1);
    snprintf(got, sizeof got, "shows '%s'", shown());
    expect("and a tap on shift lets go of it", !strcmp(shown(), "QQz"));
}

RUN_ALL(every_latin_one_character, other_characters_stay, shift_for_one_capital, shift_on_the_accents, shift_held_for_all)
