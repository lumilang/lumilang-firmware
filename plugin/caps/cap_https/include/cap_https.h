#pragma once
/*
 * Capability `https` — one request, one response, into a buffer the caller
 * already owns.
 *
 * Two functions. No streaming, no chunk callbacks, no header enumeration, no
 * handle a plugin can hold across calls. Plugins here fetch a device
 * description and post a SOAP envelope; anything larger than a caller's buffer
 * is refused rather than quietly truncated, because a truncated XML document
 * parses to nonsense and nobody notices for a week.
 */
#include <stddef.h>

#include "esp_err.h"

/* GET `url`. Body is written to `buf` and the length reported in `out_len`.
 * ESP_ERR_INVALID_SIZE if the response does not fit. */
esp_err_t cap_https_get(const char *url, char *buf, size_t cap, size_t *out_len);

/* POST `body` with `content_type`, plus one extra header line (SOAPAction, in
 * practice) or NULL. Same buffer contract. */
esp_err_t cap_https_post(const char *url, const char *content_type,
                         const char *extra_header, const char *body,
                         char *buf, size_t cap, size_t *out_len);
