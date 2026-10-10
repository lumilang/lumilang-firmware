/* @req UI-100
 * @req HW-33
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
    ks_init(&s, 2, false);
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
    ks_init(&q, 4, false);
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

int main(void)
{
    test_tables();
    test_gestures();
    printf("test_keyscheme: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
