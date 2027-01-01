/* @req HW-42 @req UI-100
 * A rotary encoder's contact changes read into clicks (knob.c): clean, bouncing, fast and reversing turns, for the three counts
 * of changes a click may have. The sequences are contact levels "ab" as an encoder gives them, written out by hand.
 * Part of test_keyscheme.c: the knob and the keys are one way in.
 */
#include "../main/knob.c"

static int knob_fails, knob_checks;

/* The clicks `levels` ("01 00 10 11"; "01~": within 5 ms of the change before) gives from rest at 11; the turns there and back apart in `*back`. */
static int clicks(int edges, const char *levels, int *back)
{
    knob_t knob;
    int there = 0, returned = 0;
    knob_start(&knob, edges, 3);
    for (const char *at = levels; *at; at += at[2] ? 3 : 2) {
        int found = knob_edge(&knob, (unsigned) ((at[0] - '0') << 1 | (at[1] - '0')), at[2] != '~');
        if (found > 0) there += found;
        else returned -= found;
    }
    if (back) *back = returned;
    return there;
}

static void check_clicks(const char *what, int edges, const char *levels, int there, int back)
{
    int returned, found = clicks(edges, levels, &returned);
    knob_checks++;
    bool good = found == there && returned == back;
    knob_fails += !good;
    printf("%s  %s%s", good ? "ok  " : "FAIL", what, good ? "\n" : ": ");
    if (!good) printf("%d clockwise and %d back, want %d and %d\n", found, returned, there, back);
}

#define THERE "01 00 10 11 "
#define RETURN  "10 00 01 11 "

static int test_knob(void)
{
    check_clicks("a click clockwise", 4, THERE, 1, 0);
    check_clicks("a click back", 4, RETURN, 0, 1);
    check_clicks("ten clicks are ten", 4, THERE THERE THERE THERE THERE THERE THERE THERE THERE THERE, 10, 0);
    check_clicks("three there, two back", 4, THERE THERE THERE RETURN RETURN, 3, 2);
    check_clicks("each contact bounces as it closes and opens", 4, "01 11 01 11 01 00 01 00 01 00 10 00 10 11 10 11 10 11 ", 1, 0);
    check_clicks("a bounce after the click's end", 4, THERE "10 11 10 11 ", 1, 0);
    check_clicks("a contact that only trembles at rest", 4, "01 11 01 11 10 11 10 11 ", 0, 0);
    check_clicks("turned half way and let back", 4, "01 00 01 11 ", 0, 0);
    check_clicks("turned three quarters and let back", 4, "01 00 10 00 01 11 ", 0, 0);
    check_clicks("reversed in the middle of the second click", 4, THERE "01 00 01 11 " RETURN, 1, 1);
    check_clicks("fast: one change missed in the click", 4, "01 10 11 ", 1, 0);
    check_clicks("fast: the click's end missed, two clicks at once", 4, "01 00 10 01 00 10 11 ", 2, 0);
    check_clicks("a click after a missed change is whole again", 4, "01 10 11 " THERE THERE, 3, 0);
    check_clicks("two changes a click: both rests count", 2, "01 00 10 11 01 00 ", 3, 0);
    check_clicks("two changes: back", 2, "10 00 01 11 ", 0, 2);
    check_clicks("two changes: bouncing", 2, "01 11 01 00 01 00 ", 1, 0);
    check_clicks("one change a click", 1, THERE, 4, 0);
    check_clicks("two switches: one clockwise, one back", 0, "01 11 01 11 10 11 ", 2, 1);
    check_clicks("two switches: each bounces as it closes and opens", 0, "01 11~01~11~01~11 01~11~10 11~10~11 ", 1, 1);
    check_clicks("a count no click has reads as four", 3, THERE THERE, 2, 0);
    check_clicks("an unstated count too", -1, THERE, 1, 0);
    printf("test_knob: %d checks, %d failed\n", knob_checks, knob_fails);
    return knob_fails;
}
