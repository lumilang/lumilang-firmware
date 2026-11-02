/* @req PLG-21
 *
 * One call that puts every double back to refusing, and the fixture root.
 *
 * Separate from the doubles so that a set which links two capabilities still
 * links: each reset is weak here, so the ones that are not in this image
 * resolve to a no-op instead of dragging the whole capability tree into a
 * test that asked for none of it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fakes.h"

#define WEAK __attribute__((weak))

WEAK void fake_control_reset(void) {}
WEAK void fake_tcp_reset(void)     {}
WEAK void fake_network_reset(void) {}
WEAK void fake_https_reset(void)   {}
WEAK void fake_store_reset(void)   {}
WEAK void fake_plugins_reset(void) {}
WEAK void fake_captime_reset(void) {}
WEAK void fake_ident_reset(void)   {}
WEAK void fake_keep_reset(void)    {}
WEAK void fake_ssdp_reset(void)    {}
WEAK void fake_tls_reset(void)     {}
WEAK void fake_wasm_reset(void)    {}
WEAK void fake_wol_reset(void)     {}
WEAK void fake_ws_reset(void)      {}
WEAK void fake_mqtt_reset(void)    {}
WEAK void fake_i2c_reset(void)     {}
WEAK void fake_uart_reset(void)    {}
WEAK void fake_ble_reset(void)     {}
WEAK void fake_neighbours_reset(void) {}

/* Where a fixture comes from. The harness sets FIXTURES so a test can name
 * `sonos/AVTransport.GetPositionInfo.xml` and not a path - captured responses
 * are the strongest evidence a plugin has and a test that has to spell out
 * where they live is a test that breaks when they move. */
static char s_root[512];

void fake_fixture_root(const char *dir)
{
    snprintf(s_root, sizeof(s_root), "%s", dir ? dir : "");
}

const char *fake_fixture_dir(void)
{
    if (s_root[0]) {
        return s_root;
    }
    const char *env = getenv("FIXTURES");
    return (env && *env) ? env : ".";
}

void fake_reset_all(void)
{
    fake_control_reset();
    fake_tcp_reset();
    fake_network_reset();
    fake_https_reset();
    fake_store_reset();
    fake_plugins_reset();
    fake_captime_reset();
    fake_ident_reset();
    fake_keep_reset();
    fake_ssdp_reset();
    fake_tls_reset();
    fake_wasm_reset();
    fake_wol_reset();
    fake_ws_reset();
    fake_mqtt_reset();
    fake_i2c_reset();
    fake_uart_reset();
    fake_ble_reset();
    fake_neighbours_reset();
}
