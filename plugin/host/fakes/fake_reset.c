/* @req PLG-21
 *
 * One call that puts every fake back to refusing.
 *
 * Separate from the fakes so that a set which links only two capabilities
 * still links: each fake's reset is weak, and the ones that are not in this
 * image resolve to a no-op instead of dragging the whole capability tree into
 * a test that asked for none of it.
 */
#include "fakes.h"

#define WEAK __attribute__((weak))

WEAK void fake_control_reset(void) {}
WEAK void fake_tcp_reset(void)     {}
WEAK void fake_https_reset(void)   {}
WEAK void fake_store_reset(void)   {}
WEAK void fake_keep_reset(void)    {}
WEAK void fake_ssdp_reset(void)    {}
WEAK void fake_tls_reset(void)     {}
WEAK void fake_wasm_reset(void)    {}
WEAK void fake_wol_reset(void)     {}
WEAK void fake_ws_reset(void)      {}

void fake_reset_all(void)
{
    fake_control_reset();
    fake_tcp_reset();
    fake_https_reset();
    fake_store_reset();
    fake_keep_reset();
    fake_ssdp_reset();
    fake_tls_reset();
    fake_wasm_reset();
    fake_wol_reset();
    fake_ws_reset();
}
