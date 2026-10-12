#pragma once
/* @req UI-100
 *
 * Which scheme a board's declared keys make, and what each key means in it: a pure function, no
 * LVGL, so panel/test/test_keyscheme.c asks every class of lumilang/SPEC.md 12 "Keys" in a millisecond.
 * The wiring is panel_keys.c; the focus the roles move is lumilang's.
 */
#include <stdbool.h>

#include "lumilang_keys.h"
#include "gesture.h"

#define KS_MAX_KEYS 6

typedef enum { KS_NONE, KS_SCAN, KS_STEP, KS_TRIO, KS_QUAD, KS_DPAD, KS_DPAD_BACK, KS_SYSTEM } ks_scheme_t;

/* A key's role is the engine's (lumilang_keys.h): what lumilang_focus_key() takes. */
typedef lumilang_key_role_t ks_role_t;
#define KR_NONE LUMILANG_KEY_NONE
#define KR_NEXT LUMILANG_KEY_NEXT
#define KR_PREV LUMILANG_KEY_PREV
#define KR_JUMP_NEXT LUMILANG_KEY_JUMP_NEXT
#define KR_JUMP_PREV LUMILANG_KEY_JUMP_PREV
#define KR_ACT LUMILANG_KEY_ACT
#define KR_BACK LUMILANG_KEY_BACK
#define KR_HOME LUMILANG_KEY_HOME
#define KR_UP LUMILANG_KEY_UP
#define KR_DOWN LUMILANG_KEY_DOWN
#define KR_LEFT LUMILANG_KEY_LEFT
#define KR_RIGHT LUMILANG_KEY_RIGHT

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
