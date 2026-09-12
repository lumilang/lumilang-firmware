/* @req PLG-59
 *
 * The plugin-composition glue for the `samsung-proto` library plugin - kept
 * separate from samsung_proto.c for json_stream_plug.c's reason, which holds
 * here twice over: samsung_proto.c is compiled with `cc` by
 * plugin/test/test_samsung_proto.c and by the fuzz harness beside it, so it
 * may not depend on this tree's plugin contract or its `@@LIB` convention.
 * Everything plugin-shaped is here instead.
 */
#include "plug.h"

#include <stdio.h>

static esp_err_t init(void)
{
    printf("@@LIB {\"id\":\"samsung-proto\"}\n");
    return ESP_OK;
}

const plug_api_t samsung_proto_api = {
    .init = init,
};
