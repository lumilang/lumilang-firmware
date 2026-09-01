/* @req PLG-21
 *
 * The `control` capability's double, which is the capability.
 *
 * @double-uses-real plugin/caps/cap_control/cap_control.c
 *
 * There is no model here and there should not be. cap_control.c is a fixed
 * table, a prefix match and a vsnprintf into a 64-byte line; the only thing
 * in it that cannot exist on a host is net_console_log(), which it already
 * declares weak so that a set without a console links. The harness therefore
 * compiles that file unchanged and supplies the console
 * (plugin/host/core/host_console.c). Everything a test could get wrong about
 * this capability is behaviour the real code performs:
 *
 *   - the table holds 24 verbs and the 25th registration is refused;
 *   - a prefix already claimed is refused rather than resolved, because
 *     picking a winner would make behaviour depend on link order;
 *   - dispatch matches a prefix only when the next character is a space or
 *     the end of the line, so PINGER does not reach the PING handler;
 *   - a note longer than 63 characters is truncated, there and here.
 *
 * A hand-written model got two of those four wrong on the first attempt: it
 * allowed duplicate registrations and it dispatched on a bare strncmp, which
 * would have let a plugin's verb parsing pass on the host and misfire on the
 * panel.
 *
 * What is left in this file is the test-facing side only.
 */
#include "cap_control.h"

#include "fakes.h"

/* Reset is not offered, and its absence is the honest part: the real registry
 * has no way to unregister, so neither has this. A tier-1 test process boots
 * once, exactly as a panel does. */
void fake_control_reset(void)
{
    fake_control_forget_notes();
}

bool fake_control_feed(const char *line)
{
    return cap_control_dispatch(line);
}
