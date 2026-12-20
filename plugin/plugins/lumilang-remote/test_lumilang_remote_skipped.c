/* @req HA-95
 * @req PWR-2
 * A sleeper, awake, skips the state that repeats a patch it took, and still notes that state's hash for rev.
 */
#include "test_lumilang_remote_wake.h"

#define PATCH_LEAF "disp/" FAKE_IDENT_ID "/dn/lumilang/patch"

static uint64_t fnv1a64(const char *text)
{
    uint64_t hash = 14695981039346656037ULL;
    for (; *text; text++) hash = (hash ^ (uint8_t) *text) * 1099511628211ULL;
    return hash;
}

int main(void)
{
    s_known = false;
    start();
    hp_open("lumilang-remote");
    fake_mqtt_deliver_retained(STATE_LEAF, "{\"~r\":1,\"n\":\"one\"}");
    fake_mqtt_deliver_retained(DOC_LEAF, PAGE);
    wake(500);
    hp_eq_str(hp_state_str("n"), "one", "the replay is read whole");
    const char *repeat = "{\"~r\":2,\"n\":\"stale\"}";   /* a body the glass must not take, to show it is not read */
    fake_mqtt_deliver(PATCH_LEAF, "{\"~r\":2,\"n\":\"two\"}");
    fake_mqtt_deliver(STATE_LEAF, repeat);
    wake(500);
    hp_eq_str(hp_state_str("n"), "two", "the state after the patch is skipped");
    hp_check(s_notes > 0 && s_noted_document == 0x211f22eda90ee0b3ULL && s_noted_state == fnv1a64(repeat),
             "and the core is told its hash, as rev names it");
    return hp_done("lumilang-remote wake, a skipped state is noted (plugin)");
}
