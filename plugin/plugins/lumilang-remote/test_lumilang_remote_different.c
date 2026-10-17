/* @req PWR-2
 * A different state hash fetches both, and what arrives is kept as hashes of its exact bytes.
 */
#include "test_lumilang_remote_wake.h"

int main(void)
{
    s_known = true;
    start();
    fake_mqtt_deliver_retained(REV_LEAF, REV(8, PAGE_HASH, "0000000000000000"));
    wake(500);
    hp_eq_int(s_skips, 0, "a different hash is not a skip");
    hp_check(screen_subscribed(), "and the document and the state are subscribed");
    fake_mqtt_deliver_retained(DOC_LEAF, PAGE);
    fake_mqtt_deliver_retained(STATE_LEAF, STATE);
    wake(500);
    hp_check(s_notes > 0 && s_noted_document == 0xb1a61fcecc8f1583ULL && s_noted_state == 0xe5255042cc4693f9ULL,
             "the core is told the FNV-1a 64 of the document and of the state");
    hp_eq_int(s_noted_revision, 8, "with the counter of the revision that asked for them");
    return hp_done("lumilang-remote wake, different revision (plugin)");
}
