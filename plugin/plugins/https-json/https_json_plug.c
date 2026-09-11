/* @req PLG-58 — plugin-composition glue only; see json_stream_plug.c's own
 * comment for why this is split from https_json.c. */
#include "plug.h"

#include <stdio.h>

static esp_err_t init(void)
{
    printf("@@LIB {\"id\":\"https-json\"}\n");
    return ESP_OK;
}

const plug_api_t https_json_plug_api = {
    .init = init,
};
