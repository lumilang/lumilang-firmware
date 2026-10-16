/* @req PROV-1 */
#include "boot_screen.h"

boot_screen_t boot_screen_choose(bool configured, bool have_credentials)
{
    if (!configured) {
        return BOOT_NEEDS_CONFIG;
    }
    return have_credentials ? BOOT_CONNECT : BOOT_OWN_SCREEN;
}
