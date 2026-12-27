/* Whose press it was, over ctrl_channel.c's own lines and the real strokes. @req SEC-29 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "ctrl_guest.h"
#include "ctrl_stroke.h"

#define ESP_LOGW(...) (void) 0

typedef struct {
    bool down;
    int x, y;
} lumilang_sample_t;

static uint32_t s_now = 5000;
static uint32_t host_tick_get(void) { return s_now; }
static uint32_t host_tick_elaps(uint32_t since) { return s_now - since; }
void stroke_lock(void) {}
void stroke_unlock(void) {}

/* ctrl_guest.c's word on what lies in front, and the renderer's press. */
static bool s_guest_may = true;
static int s_cancelled;
bool ctrl_guest_may(void) { return s_guest_may; }
bool ctrl_guest_open(void) { return s_guest_may; }
static void lumilang_input_cancel(void) { s_cancelled++; }

/* Whose line it is, and what it starts: the recovery of a panel under test, a plugin's verb, a change of the log level. */
static bool s_guest;
static int s_controlled, s_dispatched, s_levels;
static void panel_agent_control_note(const char *line) { s_controlled += line[0] != '\0'; }
static bool cap_control_dispatch(const char *line) { s_dispatched++; return !strcmp(line, "PLUGIN'S OWN"); }
void ctrl_guest_log(bool guest) { s_levels += guest ? 1 : 100; }
ctrl_guest_word_t ctrl_guest_word(const char *line)
{
    return !strncmp(line, "TREE", 4) ? CTRL_GUEST_SCREEN : !strncmp(line, "DEBUG", 5) ? CTRL_GUEST_FREE : CTRL_GUEST_UNKNOWN;
}

#include "hand_press_cut.inc"

/* `reads` input reads, 20 ms apart, of a glass that is touched or not. */
static void reads(int count, bool touched)
{
    for (; count > 0; count--) {
        lumilang_sample_t sample = {.down = touched, .x = 50, .y = 50};
        s_now += 20;
        ctrl_read_cb(&sample);
    }
}

static bool by_hand(uint32_t age_least, uint32_t age_most)
{
    uint32_t age;
    return ctrl_hand_press(&age) && age >= age_least && age <= age_most;
}

static void lines(void)
{
    s_guest = true;
    assert(!strcmp(line_admit("TREE"), "TREE") && !strcmp(line_admit("DEBUG 4"), "DEBUG 4") && s_levels == 1);
    assert(!line_admit("REBOOT")[0] && !line_admit("PLUGIN'S OWN")[0] && s_dispatched == 2);
    s_guest_may = false;
    assert(!line_admit("TREE")[0] && line_admit("DEBUG 4")[0]);
    s_guest_may = true;
    assert(!s_controlled);                            /* an agent that goes quiet restarts nobody's panel */
    s_guest = false;
    assert(line_admit("TREE")[0] && line_admit("REBOOT")[0] && line_admit("DEBUG 4")[0] && s_controlled == 3 && s_levels == 102);
}

static void a_hand_ends_a_guests_strokes(void)
{
    s_guest_may = true;
    reads(60, false);
    for (int waiting = 0; waiting < 3; waiting++) {
        stroke_push_guest(STROKE_SWIPE, 5, 50, 6, 50, 65000, 65000);
    }
    reads(5, false);
    assert(ctrl_guest_pointer() && s_press.down);
    reads(5, true);                                   /* a finger lands on an agent's stroke of two minutes, with two more waiting */
    assert(by_hand(60, 100) && !ctrl_guest_pointer() && !ctrl_guest_press() && !stroke_guest_waits() && s_cancelled == 2);
    stroke_push_guest(STROKE_TAP, 50, 50, 0, 0, 0, 0);
    reads(5, true);                                   /* one that comes while it stays down changes nothing */
    assert(s_press.down && by_hand(160, 200) && !stroke_guest_waits() && s_cancelled == 2);
}

int main(void)
{
    lines();
    stroke_reset();
    reads(5, false);
    assert(!by_hand(0, UINT32_MAX));                  /* nobody pressed yet */
    reads(5, true);
    reads(2, false);
    assert(by_hand(100, 160));                        /* a finger, from where it landed */
    stroke_push(STROKE_TAP, 50, 50, 0, 0, 0, 0, true);
    reads(30, false);
    assert(!by_hand(0, UINT32_MAX));                  /* a verb's tap */
    reads(5, true);
    assert(by_hand(0, 120));
    stroke_push(STROKE_TAP, 50, 50, 0, 0, 0, 0, true);
    reads(30, true);                                  /* a verb's tap under a finger that stays down */
    assert(!by_hand(0, UINT32_MAX));
    reads(5, false);
    stroke_push(STROKE_DOWN, 50, 50, 0, 0, 0, 0, true);
    reads(3, false);
    reads(5, true);                                   /* a finger lands while a verb holds the pointer */
    stroke_push(STROKE_UP, 50, 50, 0, 0, 0, 0, true);
    reads(1, true);
    assert(!by_hand(0, UINT32_MAX));
    reads(20, false);
    ctrl_hand_key();
    assert(by_hand(0, 0));
    assert(!ctrl_guest_press());
    stroke_push_guest(STROKE_TAP, 50, 50, 0, 0, 0, 0);
    reads(2, false);
    assert(ctrl_guest_pointer() && ctrl_guest_press() && !by_hand(0, UINT32_MAX));
    reads(20, false);
    assert(!ctrl_guest_pointer() && ctrl_guest_press());   /* what its click sets off is still its */
    reads(60, false);
    assert(!ctrl_guest_press());
    stroke_push_guest(STROKE_DOWN, 50, 50, 0, 0, 0, 0);
    reads(3, false);
    s_guest_may = false;                              /* a sheet opens under its press */
    reads(1, false);
    assert(s_cancelled == 1 && !s_press.down && !stroke_guest_waits());
    stroke_push_guest(STROKE_TAP, 50, 50, 0, 0, 0, 0);
    reads(3, false);
    assert(!s_press.down && s_cancelled == 1);        /* and none lands on it */
    stroke_push(STROKE_TAP, 50, 50, 0, 0, 0, 0, true);
    reads(2, false);
    assert(s_press.down && !ctrl_guest_press());      /* the cable's goes on */
    reads(20, false);
    a_hand_ends_a_guests_strokes();
    puts("a press is by hand only when no verb had a part in it");
    return 0;
}
