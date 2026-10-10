#pragma once
/* @req UI-100
 *
 * Which scheme a board's declared keys make, and what each key means in it: a pure function, no
 * LVGL, so panel/test/test_keyscheme.c asks every class of lumilang/SPEC.md 12 "Keys" in a millisecond.
 * The wiring is panel_keys.c; the focus the roles move is lumilang's.
 */
#include <stdbool.h>

#include "gesture.h"

#define KS_MAX_KEYS 6

typedef enum { KS_NONE, KS_SCAN, KS_STEP, KS_TRIO, KS_QUAD, KS_DPAD, KS_DPAD_BACK, KS_SYSTEM } ks_scheme_t;

typedef enum {
    KR_NONE, KR_NEXT, KR_PREV, KR_JUMP_NEXT, KR_JUMP_PREV, KR_ACT, KR_BACK, KR_HOME,
    KR_UP, KR_DOWN, KR_LEFT, KR_RIGHT,
} ks_role_t;

/* The scheme for `n` declared keys, in role-set order (boards/README.md); `touch` tells one key
 * apart: `system` on a touch board, `scan` on one without. KS_NONE for any count the table lacks. */
ks_scheme_t ks_pick(int n, bool touch);

/* What key `k` (0-based, role-set order) means on `e`; KR_NONE for DOWN and for a hold that means nothing. */
ks_role_t ks_role(ks_scheme_t s, int k, gkey_event_t e);

typedef struct {
    ks_scheme_t scheme;
    int8_t owner;       /* the key whose press is in progress, or -1: two keys down never combine */
} ks_t;

void ks_init(ks_t *s, int n, bool touch);
/* One sample of key `k`: its gkey event and `held`, gkey_t.held after that sample (the debounced level).
 * The first key down owns the gesture until it lifts; every other key's events are KR_NONE meanwhile. */
ks_role_t ks_feed(ks_t *s, int k, gkey_event_t e, bool held);
