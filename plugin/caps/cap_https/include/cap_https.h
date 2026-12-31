#pragma once
/*
 * Capability `https` — one request, one response: into a buffer the caller
 * already owns, or a piece at a time into a sink it supplies.
 *
 * No handle a plugin can hold across calls, no header enumeration. Plugins
 * here fetch a device description and post a SOAP envelope; anything larger
 * than a caller's buffer is refused rather than quietly truncated, because a
 * truncated XML document parses to nonsense and nobody notices for a week.
 * The streaming entries below are for a caller that never holds the whole
 * answer.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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
 * Each failure has its own code, so a panel can say what to do next:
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
 *   ESP_ERR_INVALID_SIZE   the body does not fit in `cap - 1` bytes, its
 *                          length declared or not (chunked, ended by close).
 *   ESP_FAIL               the exchange broke after the headers, or the body
 *                          ended before its declared length or last chunk.
 * On every failure `buf` holds no body; `cap_https_why()` names the bytes.
 */
esp_err_t cap_https_get(const char *url, char *buf, size_t cap, size_t *out_len);

/* POST `body` with `content_type`, plus one extra header line (SOAPAction, in
 * practice) or NULL. Same buffer contract. */
esp_err_t cap_https_post(const char *url, const char *content_type,
                         const char *extra_header, const char *body,
                         char *buf, size_t cap, size_t *out_len);

/* ------------------------------------------------------------ streaming
 *
 * @req PLG-58, issue #456. Everything above refuses a response that does not
 * fit a caller's buffer, a bet on a size ceiling of an API this project does
 * not control (PLG-57). Here the response goes to a sink as it arrives, in
 * pieces no larger than this capability's read buffer, so a caller that only
 * looks at what streams past never sizes a buffer to a guess. The bytes stay
 * meaningless here: a caller wanting JSON fields feeds them to json-stream
 * (panel/components/json_stream), which knows nothing of this capability. */

/* One piece of the response body, in the order it arrived, with `ctx` as
 * handed to cap_https_get_stream()/post_stream(). `data`/`len` are valid
 * only for the duration of this call - copy out anything that needs to
 * outlive it, the same rule cap_https_why()'s string carries.
 *
 * Return `true` to keep receiving; `false` to stop the transfer right here.
 * Stopping this way is not a failure - it is how a caller that has already
 * found everything it needs (json_stream_feed() reporting every path
 * resolved, say) ends the fetch early rather than paying to receive bytes
 * nobody will look at - and cap_https_get_stream()/post_stream() answer
 * ESP_OK for it, the same as a transfer that ran to completion. A sink with
 * its own failure to report should record that itself (its own `ctx`) and
 * still return false; there is no way to tell "I stopped because I am done"
 * from "I stopped because something broke on my side" from out here, and
 * only the sink knows which one happened. */
typedef bool (*cap_https_sink_t)(const void *data, size_t len, void *ctx);

/* GET `url` into `sink` as the body arrives: cap_https_get()'s gate, budgets and codes, but no size is too large.
 * ESP_FAIL: the exchange broke after the headers, a body closed early included (issue #488), though the sink keeps
 * what arrived. */
esp_err_t cap_https_get_stream(const char *url, cap_https_sink_t sink, void *ctx);

/* POST, streamed the same way. Same arguments as cap_https_post() apart from
 * the buffer. */
esp_err_t cap_https_post_stream(const char *url, const char *content_type,
                                const char *extra_header, const char *body,
                                cap_https_sink_t sink, void *ctx);

/* ------------------------------------------------------- conditional GET
 *
 * @req PLG-58, for PLG-95's camera frames: a picture that has not changed
 * costs a 304 and no body. The rest of the contract is get_stream()'s. */

/* One connection left open after an answer, for the next request to the same scheme, host and port: no TCP connect and no
 * TLS handshake. Only in an image for boards with PSRAM: an open TLS connection holds memory a smaller board needs.
 * @req PLG-194 */
#if !defined(ESP_PLATFORM) || defined(CONFIG_SPIRAM)
#define CAP_HTTPS_KEEPS 1
#endif
typedef struct cap_https_kept cap_https_kept_t;

typedef struct {
#ifdef CAP_HTTPS_KEEPS
    cap_https_kept_t **kept;     /* in: NULL, or where the connection stays: used when it is for `url`'s origin, else closed
                                  * first. NULL in it after an error or an answer the server ended the connection with */
#endif
    const char *if_none_match;   /* in: sent as If-None-Match, or NULL */
    const char *address;         /* in: dotted IPv4 to connect to instead of resolving the host, or NULL */
    int         status;          /* out: the HTTP status, set before the first piece */
    int64_t     length;          /* out: Content-Length, -1 when the answer has none */
    char        etag[72];        /* out: the ETag as sent, "" when none or too long */
    int32_t     retry_after;     /* out: Retry-After in seconds, -1 when none or an HTTP date */
} cap_https_meta_t;

/* GET `url` into `sink`, filling `meta` before the first piece. A status
 * other than 2xx is ESP_OK with `meta->status` set and nothing handed to the
 * sink: what it means is the caller's to decide.
 *
 * With `meta->address` the name in `url` is not resolved: the connection goes
 * to that address and the name stays Host, SNI and certificate name, so a
 * second DNS answer cannot replace a checked one (SEC-23). ESP_ERR_INVALID_ARG
 * when `url` has no plain host[:port] to pin. */
esp_err_t cap_https_get_stream_meta(const char *url, cap_https_meta_t *meta,
                                    cap_https_sink_t sink, void *ctx);

#ifdef CAP_HTTPS_KEEPS
/* Whether `kept` (or NULL) is open for `url`'s origin. The fetch then connects nowhere new, or once more to the address it
 * was opened to, so its caller needs no new address check and `meta->address` is not read. */
bool cap_https_kept_for(const cap_https_kept_t *kept, const char *url);
/* Closes and frees it; NULL in `*kept` is allowed and stays. It may wait on the network: on a worker. */
void cap_https_kept_close(cap_https_kept_t **kept);
#endif

/* ---------------------------------------------- any method, headers, a body
 * @req NET-5. A redirect is returned as ESP_OK, never followed; the sink stops the transfer by returning false. */
#define CAP_HTTPS_REQUEST_HEADERS_MAX 8

typedef struct {
    const char *name;
    const char *value;
} cap_https_header_t;

typedef struct {
    const char               *method;        /* GET, POST, PUT, DELETE or HEAD, upper case */
    const char               *url;
    const cap_https_header_t *headers;       /* NULL when none */
    size_t                    header_count;  /* at most CAP_HTTPS_REQUEST_HEADERS_MAX */
    const void               *body;          /* NULL when none; any bytes; POST, PUT and DELETE only */
    size_t                    body_length;
    char                     *answer_headers;   /* the answer's header lines, "name: value\n" each, NUL-ended; NULL: not wanted */
    size_t                    answer_room;      /* its bytes; a line that does not fit is left out whole */
} cap_https_request_t;

typedef struct {
    int      status;           /* the HTTP status, set before the first piece; 0 until the headers arrive */
    int64_t  length;           /* Content-Length, -1 when the answer has none or is chunked */
    char     content_type[96]; /* Content-Type as sent, "" when none or too long */
} cap_https_reply_t;

/* Returns ESP_ERR_INVALID_ARG, with cap_https_why() saying which, for a method
 * outside the five, a body on GET or HEAD, more headers than the limit, a
 * header name that is not a token or a value with a line break in it, or one
 * of Host, Content-Length, Transfer-Encoding and Connection, which the client
 * owns. Otherwise the codes of cap_https_get(), except that there is no
 * ESP_ERR_INVALID_SIZE: any status, 4xx and 5xx included, is ESP_OK with
 * `reply->status` set and the body streamed. HEAD streams nothing. */
esp_err_t cap_https_request_stream(const cap_https_request_t *request, cap_https_reply_t *reply,
                                   cap_https_sink_t sink, void *sink_context);
#if PANEL_DEV_PYTHON

/* ------------------------------------------------- a streamed request body
 * @req DEV-49. Only in a PANEL_DEV_PYTHON image (the dev Python session's uploads). The body is pulled from
 * `source` a piece at a time and sent with chunked transfer coding; `request->body` is NULL. `source` answers the
 * bytes it wrote into `buffer` (at most `room`), 0 at the end, negative to abandon the request (ESP_FAIL).
 * POST, PUT and DELETE only; everything else is cap_https_request_stream()'s contract. */
typedef long (*cap_https_source_t)(void *buffer, size_t room, void *context);
esp_err_t cap_https_request_stream_from(const cap_https_request_t *request, cap_https_source_t source,
                                        void *source_context, cap_https_reply_t *reply,
                                        cap_https_sink_t sink, void *sink_context);
#endif
