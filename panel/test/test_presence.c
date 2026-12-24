/* @req DEV-71. A presence sensor on a GPIO: its wake= row, up/env's `presence` with its hold, and what it does to the display.
 *
 *     cc -Wall -Wextra -Werror -o test_presence test_presence.c ../main/presence.c ../components/reading/reading.c -I../components/reading/include ../main/wake_line.c \
 *        ../main/wake_source.c ../main/gesture.c ../../components/board_io/board_io_wake.c -I../main \
 *        -I../../components/board_io/include -I../../lumilang/engine -I../../lumilang/include && ./test_presence
 */
#include "presence.h"
#include "reading_check.h"

static void the_row_comes_from_the_wake_line(void)
{
    presence_t presence;
    ok(presence_find("act.g.0.l.u.od.c,pir.p.16.h.x.od.d", &presence), "a presence row is found after a key");
    ok(presence.pin == 16 && presence.active_level == WAKE_LEVEL_HIGH && presence.pull == WAKE_PULL_EXTERNAL
       && presence.action == WAKE_ACTION_DISPLAY_ON, "with its pin, level, the board's own pull and its action");
    ok(presence_find("pir.p.7.l.u.o.i", &presence) && presence.active_level == WAKE_LEVEL_LOW && presence.pull == WAKE_PULL_UP
       && presence.action == WAKE_ACTION_IGNORE, "an active-low sensor with a pull-up that only reports");
    ok(presence_find("pir.p.5.e.n.o.d", &presence) && presence.active_level == WAKE_LEVEL_HIGH, "an edge row reads high as someone there");
    ok(!presence_find("act.g.0.l.u.od.c", &presence), "a line without a presence row has no sensor");
    ok(!presence_find("", &presence) && !presence_find(NULL, &presence), "nor has an empty line");
    ok(!presence_find("pir.p.16.h.x.od", &presence), "a token that is not whole refuses the line");
}

static void presence_holds_after_the_last_motion(void)
{
    presence_t presence;
    presence_find("pir.p.16.h.x.od.d", &presence);
    presence_start(&presence, false, 1000);
    ok(!strcmp(env(), "{\"presence\":false}"), "configured with nobody there: false at once, never absent");

    unsigned step = presence_step(&presence, true, true, 2000);
    ok(step == (PRESENCE_CHANGED | PRESENCE_ARRIVED | PRESENCE_SENSED) && !strcmp(env(), "{\"presence\":true}"), "motion: true, at once");
    ok(presence_step(&presence, true, false, 3000) == PRESENCE_SENSED, "still sensed: nothing new to send");
    ok(presence_step(&presence, false, false, 4000) == 0, "the output falls: still present");
    ok(presence_step(&presence, false, false, 50000) == 0, "within the hold");
    ok(presence_step(&presence, false, true, 60000) == (PRESENCE_ARRIVED | PRESENCE_SENSED), "a pulse latched between passes restarts it");
    ok(presence_step(&presence, false, false, 60000 + PRESENCE_HOLD_MS - 1) == 0, "so the hold counts from it");
    ok(presence_step(&presence, false, false, 60000 + PRESENCE_HOLD_MS) == PRESENCE_CHANGED && !strcmp(env(), "{\"presence\":false}"),
       "a hold without motion: false");
    ok(presence_step(&presence, true, false, 200000) == (PRESENCE_CHANGED | PRESENCE_ARRIVED | PRESENCE_SENSED),
       "sensed without a latched edge still arrives");
    reading_release(presence.reading);

    presence_start(&presence, true, 0xFFFFF000u);
    ok(!strcmp(env(), "{\"presence\":true}"), "someone there at boot: true");
    ok(presence_step(&presence, false, false, 0xFFFFF000u + PRESENCE_HOLD_MS - 1) == 0, "and the hold is right across the 49-day wrap");
    ok(presence_step(&presence, false, false, 0xFFFFF000u + PRESENCE_HOLD_MS) == PRESENCE_CHANGED, "where it runs out");
    reading_release(presence.reading);
}

static void an_arrival_lights_a_dark_display(void)
{
    wake_t machine;
    wake_init(&machine, 60000, 180000, 0);
    ok(wake_tick(&machine, 200000) == PANEL_PRESENT_OFF, "nobody: the display goes out");
    presence_wake(&machine, PRESENCE_SENSED, WAKE_ACTION_DISPLAY_ON, 200000);
    ok(wake_state(&machine) == PANEL_PRESENT_OFF, "someone still sensed does not light a display put out");
    presence_wake(&machine, PRESENCE_ARRIVED | PRESENCE_SENSED, WAKE_ACTION_DISPLAY_ON, 201000);
    ok(wake_state(&machine) == PANEL_PRESENT_ACTIVE, "an arrival lights it");
    presence_wake(&machine, PRESENCE_SENSED, WAKE_ACTION_DISPLAY_ON, 250000);
    ok(wake_tick(&machine, 300000) == PANEL_PRESENT_ACTIVE, "someone moving keeps it lit");
    ok(wake_tick(&machine, 310000) == PANEL_PRESENT_DIM, "and it dims a minute after the last motion");
    presence_wake(&machine, 0, WAKE_ACTION_DISPLAY_ON, 311000);
    ok(wake_state(&machine) == PANEL_PRESENT_DIM, "nobody sensed changes nothing");

    wake_init(&machine, 60000, 180000, 0);
    wake_tick(&machine, 200000);
    presence_wake(&machine, PRESENCE_ARRIVED | PRESENCE_SENSED, WAKE_ACTION_IGNORE, 201000);
    ok(wake_state(&machine) == PANEL_PRESENT_OFF, "a row that says ignore only reports");
}

int main(void)
{
    the_row_comes_from_the_wake_line();
    presence_holds_after_the_last_motion();
    an_arrival_lights_a_dark_display();
    printf("presence: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
