/* @req UI-100 */
#include "keyscheme.h"

ks_scheme_t ks_pick(int n, bool touch)
{
    switch (n) {
    case 1: return touch ? KS_SYSTEM : KS_SCAN;
    case 2: return KS_STEP;
    case 3: return KS_TRIO;
    case 4: return KS_QUAD;
    case 5: return KS_DPAD;
    case 6: return KS_DPAD_BACK;
    default: return KS_NONE;
    }
}

/* Short and hold of each key, per scheme; the table is lumilang/SPEC.md 12 "Keys". */
static const ks_role_t ROLES[][KS_MAX_KEYS][2] = {
    [KS_SCAN]   = {{KR_NEXT, KR_ACT}},
    [KS_STEP]   = {{KR_NEXT, KR_PREV}, {KR_ACT, KR_BACK}},
    [KS_TRIO]   = {{KR_PREV, KR_JUMP_PREV}, {KR_NEXT, KR_JUMP_NEXT}, {KR_ACT, KR_BACK}},
    [KS_QUAD]   = {{KR_PREV, KR_JUMP_PREV}, {KR_NEXT, KR_JUMP_NEXT}, {KR_ACT, KR_NONE}, {KR_BACK, KR_HOME}},
    [KS_DPAD]   = {{KR_UP}, {KR_DOWN}, {KR_LEFT}, {KR_RIGHT}, {KR_ACT, KR_BACK}},
    [KS_DPAD_BACK] = {{KR_UP}, {KR_DOWN}, {KR_LEFT}, {KR_RIGHT}, {KR_ACT}, {KR_BACK, KR_HOME}},
    [KS_SYSTEM] = {{KR_BACK, KR_HOME}},
};

ks_role_t ks_role(ks_scheme_t s, int k, gkey_event_t e)
{
    if ((e != GKEY_SHORT && e != GKEY_LONG) || s <= KS_NONE || s > KS_SYSTEM || k < 0 || k >= KS_MAX_KEYS) {
        return KR_NONE;
    }
    return ROLES[s][k][e == GKEY_LONG];
}

void ks_init(ks_t *s, int n, bool touch)
{
    *s = (ks_t) {.scheme = ks_pick(n, touch), .owner = -1};
}

ks_role_t ks_feed(ks_t *s, int k, gkey_event_t e, bool held)
{
    ks_role_t r = KR_NONE;
    if (e == GKEY_DOWN && s->owner < 0) {
        s->owner = (int8_t) k;
    } else if (s->owner == k) {
        r = ks_role(s->scheme, k, e);
    }
    if (!held && s->owner == k) {
        s->owner = -1;
    }
    return r;
}
