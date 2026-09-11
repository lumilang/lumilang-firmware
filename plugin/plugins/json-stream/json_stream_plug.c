/* @req PLG-59
 *
 * The plugin-composition glue for the `json-stream` library plugin - kept
 * separate from json_stream.c on purpose, so that file stays exactly what
 * its own header comment claims: usable by anything that hands it bytes,
 * with no dependency on this tree's plugin contract (`plug.h`) or its
 * `@@LIB` announce-on-init convention. Everything plugin-shaped lives here
 * instead, the same split upnp-av chose not to make (its `init()` sits in
 * `upnp_av.c` itself) but worth making here since json_stream.c's stated
 * purpose is to be equally at home outside this tree, not only in it.
 */
#include "plug.h"

#include <stdio.h>

static esp_err_t init(void)
{
    printf("@@LIB {\"id\":\"json-stream\"}\n");
    return ESP_OK;
}

const plug_api_t json_stream_plug_api = {
    .init = init,
};
