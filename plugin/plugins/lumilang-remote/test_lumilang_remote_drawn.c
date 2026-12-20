/* @req PWR-2
 * The core is told a document's hashes once it is built, never when it is only received.
 * Needs a second app: python3 plugin/host/harness.py test lumilang-remote --with launcher --with calculator
 */
#include "test_lumilang_remote_wake.h"

int main(void)
{
    start();
    if (!plug_find("calculator")) {
        hp_skip("needs a second app: run with --with launcher --with calculator");
        return hp_done("lumilang-remote wake, noted after the draw (plugin)");
    }
    hp_open("calculator");
    hp_set_quiet_ms(0);   /* a modal is up: the document may not take the front */
    fake_mqtt_deliver_retained(DOC_LEAF, PAGE);
    fake_mqtt_deliver_retained(STATE_LEAF, STATE);
    wake(1000);
    hp_check(hp_active_id() && !strcmp(hp_active_id(), "calculator"), "the app in use keeps the front");
    hp_eq_int(s_notes, 0, "a document received and not drawn is not noted");
    hp_open("lumilang-remote");
    wake(500);
    hp_check(s_notes > 0 && s_noted_document == 0x211f22eda90ee0b3ULL && s_noted_state == 0xe5255042cc4693f9ULL,
             "once it is built the core is told both hashes");
    return hp_done("lumilang-remote wake, noted after the draw (plugin)");
}
