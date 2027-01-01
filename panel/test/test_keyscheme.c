/* @req UI-100
 * @req HW-33
 * @req UI-116
 *
 * Which scheme a board's declared keys make, and what a short or a hold of each key means in it
 * (lumilang/SPEC.md 12 "Keys"), asked on a host. The expectations are the spec's table written out by hand, not
 * read from keyscheme.c.
 *
 *     cc -Wall -Wextra -Werror -o test_keyscheme test_keyscheme.c ../main/keyscheme.c ../main/gesture.c -I../main
 */
#include <stdio.h>
#include <string.h>

#include "keyscheme.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

#define N KR_NONE
#define NEXT KR_NEXT
#define PREV KR_PREV
#define J_N KR_JUMP_NEXT
#define J_P KR_JUMP_PREV
#define ACT KR_ACT
#define BACK KR_BACK
#define HOME KR_HOME

/* One row per key: its short, then its hold. */
static void table(const char *what, int nkeys, bool touch, ks_scheme_t want, const ks_role_t (*rows)[2])
{
    char m[96];
    ks_scheme_t s = ks_pick(nkeys, touch);
    snprintf(m, sizeof m, "%s: %d keys%s pick the scheme", what, nkeys, touch ? " and touch" : "");
    ok(s == want, m);
    for (int k = 0; k < nkeys; k++) {
        snprintf(m, sizeof m, "%s: key %d short", what, k);
        ok(ks_role(s, k, GKEY_SHORT) == rows[k][0], m);
        snprintf(m, sizeof m, "%s: key %d hold", what, k);
        ok(ks_role(s, k, GKEY_LONG) == rows[k][1], m);
        snprintf(m, sizeof m, "%s: key %d down is nothing", what, k);
        ok(ks_role(s, k, GKEY_DOWN) == N && ks_role(s, k, GKEY_NONE) == N, m);
    }
    ok(ks_role(s, nkeys, GKEY_SHORT) == N, "a key the board does not have means nothing");
}

static void test_tables(void)
{
    table("one key", 1, false, KS_SCAN, (ks_role_t[][2]){{NEXT, ACT}});
    table("touch board, one key", 1, true, KS_SYSTEM, (ks_role_t[][2]){{BACK, HOME}});
    /* NM-EPD-420: USER step, BOOT act */
    table("nm-epd-420", 2, false, KS_STEP, (ks_role_t[][2]){{NEXT, PREV}, {ACT, BACK}});
    /* TRMNL OG 7.5: K2 prev, K3 next, K4 act */
    table("trmnl-og-75", 3, false, KS_TRIO, (ks_role_t[][2]){{PREV, J_P}, {NEXT, J_N}, {ACT, BACK}});
    table("four keys", 4, false, KS_QUAD, (ks_role_t[][2]){{PREV, J_P}, {NEXT, J_N}, {ACT, N}, {BACK, HOME}});
    table("direction pad", 5, false, KS_DPAD,
          (ks_role_t[][2]){{KR_UP, N}, {KR_DOWN, N}, {KR_LEFT, N}, {KR_RIGHT, N}, {ACT, BACK}});
    ok(ks_pick_knob(0) == KS_KNOB && ks_pick_knob(1) == KS_KNOB && ks_pick_knob(2) == KS_KNOB && ks_pick_knob(3) == KS_NONE, "a knob stands with its press and a back key");
    ok(ks_role(KS_KNOB, 0, GKEY_SHORT) == ACT && ks_role(KS_KNOB, 0, GKEY_LONG) == BACK && ks_role(KS_KNOB, 1, GKEY_SHORT) == BACK, "its press acts, held it is back");
    table("direction pad with back", 6, false, KS_DPAD_BACK,
          (ks_role_t[][2]){{KR_UP, N}, {KR_DOWN, N}, {KR_LEFT, N}, {KR_RIGHT, N}, {ACT, N}, {BACK, HOME}});
    /* A touch board with two or more keys gets the full scheme; only the single key differs. */
    ok(ks_pick(2, true) == KS_STEP && ks_pick(3, true) == KS_TRIO && ks_pick(6, true) == KS_DPAD_BACK,
       "touch changes the scheme of one key only");
    ok(ks_pick(0, false) == KS_NONE && ks_pick(7, false) == KS_NONE && ks_pick(-1, false) == KS_NONE,
       "no key, or more than six, make no scheme");
    ok(ks_role(KS_NONE, 0, GKEY_SHORT) == N && ks_role((ks_scheme_t) 99, 0, GKEY_SHORT) == N
       && ks_role(KS_STEP, -1, GKEY_SHORT) == N, "out-of-range inputs mean nothing");
}

/* ---- real timings: gkey_feed's events into ks_feed ---- */

typedef struct {
    gkey_t g;
    bool down;
} sim_key_t;

static ks_role_t last_role[KS_MAX_KEYS];

static void run(ks_t *s, sim_key_t *k, int n, uint32_t from, uint32_t to)
{
    for (uint32_t t = from; t < to; t++) {
        for (int i = 0; i < n; i++) {
            gkey_event_t e = gkey_feed(&k[i].g, k[i].down, t);
            ks_role_t r = ks_feed(s, i, e, k[i].g.held);
            if (r != KR_NONE) last_role[i] = r;
        }
    }
}

static void clear(void) { memset(last_role, 0, sizeof last_role); }

static void test_gestures(void)
{
    ks_t s;
    sim_key_t k[2] = {0};
    ks_init(&s, ks_pick(2, false));
    gkey_init(&k[0].g, 0);
    gkey_init(&k[1].g, 0);
    run(&s, k, 2, 0, 100);   /* released once: armed */

    clear();
    k[0].down = true;
    run(&s, k, 2, 100, 300);
    ok(last_role[0] == KR_NONE, "a key held 200 ms has done nothing yet");
    k[0].down = false;
    run(&s, k, 2, 300, 400);
    ok(last_role[0] == KR_NEXT, "step released under 600 ms is next");

    clear();
    k[1].down = true;
    run(&s, k, 2, 400, 1000);
    ok(last_role[1] == KR_NONE, "act is not back at 500 ms");
    run(&s, k, 2, 1000, 1100);
    ok(last_role[1] == KR_BACK, "act held 600 ms is back, while still down");
    clear();
    k[1].down = false;
    run(&s, k, 2, 1100, 1300);
    ok(last_role[1] == KR_NONE, "and its release does nothing");

    /* Two keys never combine: the first down owns the gesture until it lifts. */
    clear();
    k[0].down = true;
    run(&s, k, 2, 1300, 1400);
    k[1].down = true;
    run(&s, k, 2, 1400, 2200);
    ok(last_role[0] == KR_PREV && last_role[1] == KR_NONE, "step held with act pressed on top: previous, and act is ignored");
    k[0].down = false;
    run(&s, k, 2, 2200, 2300);
    k[1].down = false;
    run(&s, k, 2, 2300, 2500);
    ok(last_role[1] == KR_NONE, "the ignored key does nothing on release either, though step lifted first");

    clear();
    k[1].down = true;
    run(&s, k, 2, 2500, 2600);
    k[1].down = false;
    run(&s, k, 2, 2600, 2700);
    ok(last_role[1] == KR_ACT, "and the next press is a fresh gesture");

    /* A key held across a hold that means nothing stays silent and still frees the owner. */
    ks_t q;
    sim_key_t kq[4] = {0};
    ks_init(&q, ks_pick(4, false));
    for (int i = 0; i < 4; i++) gkey_init(&kq[i].g, 0);
    clear();
    run(&q, kq, 4, 0, 100);
    kq[2].down = true;
    run(&q, kq, 4, 100, 1000);
    ok(last_role[2] == KR_NONE, "four keys: the act key's hold is unused");
    kq[2].down = false;
    kq[3].down = true;
    run(&q, kq, 4, 1000, 1100);
    kq[3].down = false;
    run(&q, kq, 4, 1100, 1200);
    ok(last_role[3] == KR_BACK && q.owner == -1, "and the back key works straight after");
}

/* ---- the settings hold (UI-116): real gkey debounce, key_hold_feed on the debounced levels ---- */

typedef struct {
    key_hold_t hold;
    sim_key_t key[3];
    int key_count;
    uint32_t hint_at, open_at, cancel_at;   /* 0 until the event came */
    int roles_act;                           /* how many times key 0's hold meant act */
    ks_t scheme;
} hold_rig_t;

static void rig_build(hold_rig_t *hold_rig, int key_count, bool already_down)
{
    *hold_rig = (hold_rig_t) {.key_count = key_count};
    key_hold_init(&hold_rig->hold, key_count);
    ks_init(&hold_rig->scheme, ks_pick(key_count, false));
    for (int key_index = 0; key_index < key_count; key_index++) {
        gkey_init(&hold_rig->key[key_index].g, 0);
        hold_rig->key[key_index].down = already_down;
    }
}

/* One read at `tick`, as panel_keys.c does it: all keys sampled, then the hold fed. */
static void read_at(hold_rig_t *hold_rig, uint32_t tick)
{
    unsigned mask = 0;
    for (int key_index = 0; key_index < hold_rig->key_count; key_index++) {
        gkey_event_t event = gkey_feed(&hold_rig->key[key_index].g, hold_rig->key[key_index].down, tick);
        if (ks_feed(&hold_rig->scheme, key_index, event, hold_rig->key[key_index].g.held) == KR_ACT) hold_rig->roles_act++;
        if (hold_rig->key[key_index].g.held) mask |= 1u << key_index;
    }
    key_hold_event_t hold_event = key_hold_feed(&hold_rig->hold, mask, tick);
    if (hold_event == KEY_HOLD_HINT) hold_rig->hint_at = tick;
    if (hold_event == KEY_HOLD_OPEN) hold_rig->open_at = tick;
    if (hold_event == KEY_HOLD_CANCEL) hold_rig->cancel_at = tick;
}

static void span(hold_rig_t *hold_rig, uint32_t from, uint32_t to)
{
    for (uint32_t tick = from; tick < to; tick += 5) read_at(hold_rig, tick);
}

static void test_hold(void)
{
    hold_rig_t hold_rig;

    rig_build(&hold_rig, 1, false);
    span(&hold_rig, 0, 100);
    hold_rig.key[0].down = true;
    span(&hold_rig, 100, 12000);
    ok(hold_rig.hint_at >= 100 + GKEY_DEBOUNCE_MS + KEY_HOLD_HINT_MS && hold_rig.hint_at < 100 + GKEY_DEBOUNCE_MS + KEY_HOLD_HINT_MS + 30,
       "one key: the hint comes at 3 s after the debounced press");
    ok(hold_rig.open_at >= 100 + GKEY_DEBOUNCE_MS + KEY_HOLD_OPEN_MS && hold_rig.open_at < 100 + GKEY_DEBOUNCE_MS + KEY_HOLD_OPEN_MS + 30,
       "one key: the opening comes at 10 s");
    ok(hold_rig.cancel_at == 0, "an opening is not a cancel");
    uint32_t opened = hold_rig.open_at;
    span(&hold_rig, 12000, 30000);
    ok(hold_rig.open_at == opened, "held on, it opens once");
    hold_rig.key[0].down = false;
    span(&hold_rig, 30000, 30100);
    ok(hold_rig.cancel_at == 0, "lifting after the opening cancels nothing");

    rig_build(&hold_rig, 1, false);
    span(&hold_rig, 0, 100);
    hold_rig.key[0].down = true;
    span(&hold_rig, 100, 9900);
    hold_rig.key[0].down = false;
    span(&hold_rig, 9900, 10500);
    ok(hold_rig.open_at == 0 && hold_rig.hint_at && hold_rig.cancel_at, "released at 9.8 s: no opening, the hint is taken back");
    hold_rig.key[0].down = true;
    span(&hold_rig, 10500, 19000);
    ok(hold_rig.open_at == 0, "and the count starts again from the new press");

    rig_build(&hold_rig, 1, false);
    hold_rig.key[0].down = true;   /* down at reset: a strap, or the press that woke the board */
    span(&hold_rig, 0, 20000);
    ok(hold_rig.hint_at == 0 && hold_rig.open_at == 0, "a key down since boot is not a hold");
    hold_rig.key[0].down = false;
    span(&hold_rig, 20000, 20100);
    hold_rig.key[0].down = true;
    span(&hold_rig, 20100, 31000);
    ok(hold_rig.open_at != 0, "it counts once released and pressed again");

    rig_build(&hold_rig, 1, false);
    span(&hold_rig, 0, 100);
    hold_rig.key[0].down = true;
    span(&hold_rig, 100, 2500);
    read_at(&hold_rig, 5500);   /* a refresh kept the keypad unread for 3 s */
    ok(hold_rig.hint_at == 5500 && hold_rig.open_at == 0, "a read after a refresh shows the hint then");
    span(&hold_rig, 5505, 11000);
    ok(hold_rig.open_at >= 100 + GKEY_DEBOUNCE_MS + KEY_HOLD_OPEN_MS && hold_rig.open_at < 100 + GKEY_DEBOUNCE_MS + KEY_HOLD_OPEN_MS + 30,
       "and the opening still counts from the press, not from the refresh");
    rig_build(&hold_rig, 1, false);
    span(&hold_rig, 0, 100);
    hold_rig.key[0].down = true;
    span(&hold_rig, 100, 2500);
    read_at(&hold_rig, 11000);
    ok(hold_rig.open_at == 11000, "a read past 10 s opens at once");

    /* An app still gets the key's own hold on the way: scan acts at 600 ms. */
    rig_build(&hold_rig, 1, false);
    span(&hold_rig, 0, 100);
    hold_rig.key[0].down = true;
    span(&hold_rig, 100, 11000);
    ok(hold_rig.roles_act == 1 && hold_rig.open_at, "one key: its own hold acts once and the opening still comes");

    /* The chord: the first two keys. */
    rig_build(&hold_rig, 3, false);
    span(&hold_rig, 0, 100);
    hold_rig.key[0].down = true;
    span(&hold_rig, 100, 400);
    ok(!key_hold_chording(&hold_rig.hold, 0), "one key of a chord down is no chord");
    hold_rig.key[1].down = true;
    span(&hold_rig, 400, 1000);
    ok(key_hold_chording(&hold_rig.hold, 0) && key_hold_chording(&hold_rig.hold, 1) && !key_hold_chording(&hold_rig.hold, 2),
       "both down: their holds are muted, the third key's is not");
    span(&hold_rig, 1000, 12000);
    ok(hold_rig.open_at >= 400 + GKEY_DEBOUNCE_MS + KEY_HOLD_OPEN_MS && hold_rig.open_at < 400 + GKEY_DEBOUNCE_MS + KEY_HOLD_OPEN_MS + 30,
       "the chord counts from the second key down");

    rig_build(&hold_rig, 3, false);
    span(&hold_rig, 0, 100);
    hold_rig.key[0].down = true;
    span(&hold_rig, 100, 25000);
    ok(hold_rig.open_at == 0 && hold_rig.hint_at == 0, "one key of a chord held a long time opens nothing");
    hold_rig.key[2].down = false;
    hold_rig.key[1].down = true;
    span(&hold_rig, 25000, 28000);
    hold_rig.key[1].down = false;
    span(&hold_rig, 28000, 28100);
    ok(hold_rig.open_at == 0, "a key lifted at 3 s ends the count");
    hold_rig.key[1].down = true;
    span(&hold_rig, 28100, 36000);
    ok(hold_rig.open_at == 0, "put back, the count starts again");
    span(&hold_rig, 36000, 39000);
    ok(hold_rig.open_at != 0, "and ends 10 s after the put-back");

    key_hold_t one;
    key_hold_init(&one, 1);
    ok(!key_hold_chording(&one, 0), "a single key is no chord");
}

#include "test_knob.inc"

int main(void)
{
    test_tables();
    test_gestures();
    test_hold();
    printf("test_keyscheme: %d checks, %d failed\n", checks, fails);
    return test_knob() + fails ? 1 : 0;
}
