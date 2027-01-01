/* @req UI-100 @req UI-116 */
#include "keyscheme.h"
#include "knob.h"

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

ks_scheme_t ks_pick_knob(int n) { return n >= 0 && n <= 2 ? KS_KNOB : KS_NONE; }

/* Short and hold of each key, per scheme; the table is lumilang/SPEC.md 12 "Keys". */
static const ks_role_t ROLES[][KS_MAX_KEYS][2] = {
    [KS_SCAN]   = {{KR_NEXT, KR_ACT}},
    [KS_STEP]   = {{KR_NEXT, KR_PREV}, {KR_ACT, KR_BACK}},
    [KS_TRIO]   = {{KR_PREV, KR_JUMP_PREV}, {KR_NEXT, KR_JUMP_NEXT}, {KR_ACT, KR_BACK}},
    [KS_QUAD]   = {{KR_PREV, KR_JUMP_PREV}, {KR_NEXT, KR_JUMP_NEXT}, {KR_ACT, KR_NONE}, {KR_BACK, KR_HOME}},
    [KS_DPAD]   = {{KR_UP}, {KR_DOWN}, {KR_LEFT}, {KR_RIGHT}, {KR_ACT, KR_BACK}},
    [KS_DPAD_BACK] = {{KR_UP}, {KR_DOWN}, {KR_LEFT}, {KR_RIGHT}, {KR_ACT}, {KR_BACK, KR_HOME}},
    [KS_SYSTEM] = {{KR_BACK, KR_HOME}},
#if BOARD_KNOB
    [KS_KNOB]   = {{KR_ACT, KR_BACK}, {KR_BACK, KR_HOME}},
#endif
};

ks_role_t ks_role(ks_scheme_t s, int k, gkey_event_t e)
{
    if ((e != GKEY_SHORT && e != GKEY_LONG) || s <= KS_NONE || s > (BOARD_KNOB ? KS_KNOB : KS_SYSTEM) || k < 0 || k >= KS_MAX_KEYS) {
        return KR_NONE;
    }
    return ROLES[s][k][e == GKEY_LONG];
}

void ks_init(ks_t *s, ks_scheme_t scheme)
{
    *s = (ks_t) {.scheme = scheme, .owner = -1};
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

void key_hold_init(key_hold_t *machine, int key_count)
{
    *machine = (key_hold_t) {.need = key_count >= 2 ? 3u : 1u};
}

key_hold_event_t key_hold_feed(key_hold_t *machine, unsigned down, uint32_t now_ms)
{
    if ((down & machine->need) != machine->need) {
        key_hold_event_t event = machine->hinted && !machine->opened ? KEY_HOLD_CANCEL : KEY_HOLD_NONE;
        machine->counting = machine->hinted = machine->opened = false;
        return event;
    }
    if (!machine->counting) {
        machine->counting = true;
        machine->start_ms = now_ms;
        return KEY_HOLD_NONE;
    }
    if (machine->opened) return KEY_HOLD_NONE;
    if (now_ms - machine->start_ms >= KEY_HOLD_OPEN_MS) {
        machine->opened = true;
        return KEY_HOLD_OPEN;
    }
    if (!machine->hinted && now_ms - machine->start_ms >= KEY_HOLD_HINT_MS) {
        machine->hinted = true;
        return KEY_HOLD_HINT;
    }
    return KEY_HOLD_NONE;
}

bool key_hold_chording(const key_hold_t *machine, int key_index)
{
    return machine->need == 3u && machine->counting && (key_index == 0 || key_index == 1);
}
