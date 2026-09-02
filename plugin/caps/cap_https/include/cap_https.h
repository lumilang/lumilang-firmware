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

/* "A TCP connection to the host never completed."
 *
 * This is esp_http_client's ESP_ERR_HTTP_CONNECT, by value, declared here
 * instead of taken from esp_http_client.h - because a plugin that had to
 * include the HTTP client's header to read this capability's return code would
 * be reaching straight through the boundary the capability exists to be, and
 * would then be one #include away from the rest of that API. The value is
 * pinned to the client's with a _Static_assert in cap_https.c, so the two
 * cannot drift, and esp_err_to_name() still prints ESP_ERR_HTTP_CONNECT, which
 * is the string somebody debugging this will search for. */
#define CAP_HTTPS_ERR_NO_CONNECTION  0x7002

/* What went wrong, in measurements. Valid until the next call, "" after one
 * that succeeded, and never NULL.
 *
 * The split is deliberate: this returns numbers and mechanisms - "tcp ok, TLS
 * timed out at 12000ms, 88k block", "cert not trusted (0x8)", "no heap: 34k
 * free, 9k block" - and never the noun at the other end, because only the
 * caller knows whether that is the store or a speaker in the kitchen. The
 * caller writes the sentence; this supplies the part of it no caller can
 * find out for itself.
 *
 * One buffer for the image, because the runtime has one worker (PLG-31) and
 * so there is one request in flight at a time. */
const char *cap_https_why(void);

/* GET `url`. Body is written to `buf` and the length reported in `out_len`.
 *
 * The codes are distinguishable on purpose, because the panel that shows them
 * has to tell a person what to do next and "unreachable" is not an
 * instruction. esp_http_client answers ESP_ERR_HTTP_CONNECT for every one of
 * DNS, TCP, allocation, certificate and timeout; these are what it gets taken
 * apart into.
 *
 *   ESP_OK                 the body is in `buf`.
 *   ESP_ERR_INVALID_STATE  no network yet: no interface holds an address.
 *                          Passed straight through from cap_tcp_up(), and the
 *                          only one of these worth waiting through.
 *   ESP_ERR_NOT_FOUND      the host name does not resolve.
 *   CAP_HTTPS_ERR_NO_CONNECTION
 *                          a plain TCP connection to the host did not
 *                          complete either. Nothing above TCP was reached.
 *   ESP_ERR_TIMEOUT        TCP completed and the handshake ran out of time.
 *                          The budget is 12 s for https and 4 s for plain
 *                          http, because the difference between them is a
 *                          TLS handshake and nothing else.
 *   ESP_ERR_NO_MEM         TCP completed and the handshake could not
 *                          allocate.
 *   ESP_ERR_NOT_ALLOWED    the certificate was rejected - expired, or not
 *                          signed by anything in the bundle.
 *   ESP_ERR_INVALID_SIZE   the response does not fit in `cap`.
 *   ESP_FAIL               the exchange broke after the headers.
 */
esp_err_t cap_https_get(const char *url, char *buf, size_t cap, size_t *out_len);

/* POST `body` with `content_type`, plus one extra header line (SOAPAction, in
 * practice) or NULL. Same buffer contract. */
esp_err_t cap_https_post(const char *url, const char *content_type,
                         const char *extra_header, const char *body,
                         char *buf, size_t cap, size_t *out_len);
