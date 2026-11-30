/* @req PWR-2 @req PLG-133
 * A revision cut short is no revision: both are fetched, and its counter is not taken.
 */
#include "test_lumilang_remote_wake.h"

int main(void)
{
    s_known = true;
    start();
    fake_mqtt_deliver_retained(REV_LEAF, "{\"r\":9,\"doc\":\"" PAGE_HASH "\",\"state\":\"" STATE_HASH "\"");
    wake(500);
    hp_eq_int(s_skips, 0, "a revision cut short is not a skip");
    hp_check(screen_subscribed(), "and the document and the state are subscribed");
    fake_mqtt_deliver_retained(DOC_LEAF, PAGE);
    fake_mqtt_deliver_retained(STATE_LEAF, STATE);
    wake(500);
    hp_check(s_notes > 0 && s_noted_revision != 9, "with no counter read out of it");
    return hp_done("lumilang-remote wake, revision cut short (plugin)");
}
