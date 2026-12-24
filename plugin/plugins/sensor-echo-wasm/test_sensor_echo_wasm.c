/* @req PLG-104
 * @req PLG-105
 * @req PLG-184
 *
 * The shim, against the fake cap_wasm: it publishes plug_refresh, `i2c`, `uart` and `reading` and nothing else, shows the
 * module's document, and shows a stopped screen once the module traps. The module itself runs under the real WAMR
 * in plugin/test/test_peripherals_wasm.py.
 *
 *     python3 plugin/host/harness.py test sensor-echo-wasm
 */
#include <string.h>

#include "fakes.h"
#include "hostplug.h"

#define PLUGIN "sensor-echo-wasm"

int main(void)
{
    fake_reset_all();
    fake_wasm_answer("plug_init", 0);
    fake_wasm_text("plug_view", "{\"lumilang\":1,\"id\":\"sensor_echo\",\"root\":{\"type\":\"label\",\"id\":\"t\",\"text\":\"23.41 C\"}}");
    hp_boot();
    hp_open(PLUGIN);
    const char *doc = hp_doc();
    hp_check(doc && strstr(doc, "23.41 C"), "the module's document is on the glass (got %s)", doc ? doc : "(none)");
    hp_eq_int(fake_wasm_imports(), 1 + 6 + 7 + 1 + 1, "plug_refresh, six i2c, seven uart, one reading entry and cap_wasm_text");
    hp_eq_int(fake_wasm_open_apps(), 1, "the module is open while the app is in front");
    fake_wasm_trap("plug_tick");
    hp_tick();
    hp_open(PLUGIN);
    doc = hp_doc();
    hp_check(doc && strstr(doc, "sensor stopped"), "a trapped module shows the stopped screen (got %s)",
             doc ? doc : "(none)");
    hp_eq_int(fake_wasm_open_apps(), 0, "and its module, with the handles it held, is closed");
    return hp_done(PLUGIN);
}
