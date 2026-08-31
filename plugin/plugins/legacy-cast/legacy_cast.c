/*
 * A plugin pinned to an SSDP interface this firmware does not have.
 *
 * The tree publishes ssdp 1.3.0. This asks for ^2.0, so the composer refuses
 * any set containing it and says which side is wrong — the second of the two
 * failure modes that matter, and the one that is easy to get wrong quietly:
 * "the capability exists" is not the same as "the capability is the one this
 * plugin was written against".
 *
 * The source would compile against ssdp 1.x, which is precisely why the
 * version check has to be in the manifest and not in the compiler. A plugin
 * that builds against an interface it was not written for is a fleet-wide
 * fault waiting for the one device that takes the other branch.
 */
#include "cap_ssdp.h"
#include "plug.h"

static esp_err_t init(void)
{
    return cap_ssdp_search("urn:dial-multiscreen-org:service:dial:1", 500,
                           NULL, NULL);
}

const plug_api_t legacy_cast_api = {
    .init = init,
};
