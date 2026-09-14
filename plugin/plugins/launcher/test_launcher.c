/* @req PLG-9
 * @req PLG-49
 *
 * The home screen's tiles, and what it offers from the board's storage.
 *
 *     python3 plugin/host/harness.py test launcher
 *
 * The host tier cannot compose a module host (wasm-host embeds a build
 * product), so this pins the "nothing here can run stored bytes" side;
 * plugin/test/test_qemu.py's storedapp case pins the tile, the tap and the
 * removal with wasm-host composed in.
 */
#include <string.h>

#include "fakes.h"
#include "hostplug.h"

static bool has(const char *needle)
{
    const char *d = hp_doc();
    return d && strstr(d, needle);
}

int main(void)
{
    hp_boot();

    hp_home();
    hp_check(has("\"id\":\"home_title\""), "home screen drawn");
    hp_check(!has("open_launcher"), "home is not a tile on itself");

    fake_plugins_provide_defaults();
    fake_plugins_hold("probe", "1", 512);
    hp_home();
    hp_check(!has("open_probe"),
             "no stored tile when no app in the set can run stored bytes");

    return hp_done("launcher");
}
