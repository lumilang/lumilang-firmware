/* @req PLG-54
 * @req PLG-58
 *
 * The `https` capability on the host, over libcurl.
 *
 * plugin/host/fakes/fake_cap_https.c states the bound this file exists to
 * remove: the fake answers whatever a test programmed and never opens a
 * socket, so a host run of a plugin that reaches `https` proves the plugin's
 * own logic and nothing about whether a real fetch would work. This one is
 * the answer for "does this actually reach a server, over real TLS, and
 * validate the certificate it gets" - which the fake cannot be asked at all.
 * `harness.py --https` picks between them, the same way `--wasm` picks
 * between the wasm double and WAMR, and for the same reason: a run that does
 * not say which it used is a run nobody can read.
 *
 * libcurl and not a hand-rolled client over raw sockets and mbedTLS: this
 * project's own CLAUDE.md is explicit that a mature, established tool is
 * preferred over one written for this, and libcurl is already the library
 * behind the `curl` this tree's own tooling rules require for every other
 * HTTP call (`GitHub operations go through gh, not hand-rolled API calls` -
 * the same argument one level down). It links against whatever TLS backend
 * the host's libcurl was built against - OpenSSL on every machine this has
 * been built on - and verifies the peer against that backend's trust store
 * by default. That is the same *kind* of trust decision cap_https.c makes
 * with esp_crt_bundle_attach() (trust a maintained root store, not a pinned
 * fingerprint - cap_ws.c's pin is a different capability answering a
 * different threat model, a peer with no publicly-issued certificate at
 * all), even though the bytes in the two bundles differ. Nothing here turns
 * CURLOPT_SSL_VERIFYPEER or CURLOPT_SSL_VERIFYHOST off, anywhere - that
 * would be a weaker trust decision than the one already shipped, which is
 * exactly what SEC-2 argues against.
 *
 * @mirrors plugin/caps/cap_https/cap_https.c and its own header
 *   cap_https_get/post    gated on cap_tcp_up() first, exactly like the
 *                          ESP-IDF implementation and the fake: an absent
 *                          link answers ESP_ERR_INVALID_STATE before a
 *                          request is even built
 *   ESP_ERR_INVALID_SIZE  a response of `cap` bytes or more is refused with
 *                          nothing written to the caller's buffer - the
 *                          write callback below stops accepting bytes the
 *                          instant the total would reach `cap`, which makes
 *                          libcurl abort the transfer, which is how this
 *                          file tells "the peer sent too much" apart from
 *                          "the write callback's own return value was a
 *                          bug": nothing else in this file ever returns
 *                          short from that callback
 *   distinguishable codes see classify() below. libcurl's CURLcode already
 *                          separates DNS, TCP-connect, TLS and certificate
 *                          failures from each other - the ESP-IDF
 *                          implementation earns that distinction the hard
 *                          way, by taking apart one ESP_ERR_HTTP_CONNECT
 *                          esp_http_client answers for all four, because
 *                          esp-tls does not expose it any other way. libcurl
 *                          does, so classify() is a lookup table, not a
 *                          second copy of cap_https.c's DNS/TCP probe.
 *
 * What is not mirrored: the four-second/twelve-second split between plain
 * and TLS requests. esp_http_client applies its timeout per phase (once to
 * connect, then to each read), which is what makes that split meaningful
 * there; CURLOPT_TIMEOUT_MS is one budget for the whole request, connect
 * through last byte, so splitting it the same way would not buy the same
 * thing. One budget, sized to the larger (TLS) figure, covers both - a
 * plain request that would have had 4 s on the device gets more slack here,
 * never less, which cannot turn a request that used to succeed into one
 * that times out.
 *
 * Also not mirrored: redirect handling. CURLOPT_FOLLOWLOCATION is 0L below,
 * so a 3xx comes back as ESP_OK with the redirect body, not the resource it
 * points to - esp_http_client follows up to 10 by default. Deliberate, not
 * yet reconciled.
 */
#include "cap_https.h"
#include "cap_https_lines.h"

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cap_tcp.h"
#include "../../caps/cap_https/retry_after.h"

#define CAP_HTTPS_HOST_TIMEOUT_MS 12000
/* A host test that moves megabytes through a loaded runner may name a longer whole-request budget (the 2 MB dev upload did,
 * and timed out at 12 s on main once); production values are the device's, this is only the host fake's. */
#define CAP_HTTPS_HOST_TIMEOUT_VARIABLE "CAP_HTTPS_HOST_TIMEOUT_MS"

static long host_timeout_ms(void)
{
    const char *named = getenv(CAP_HTTPS_HOST_TIMEOUT_VARIABLE);
    if (!named) return CAP_HTTPS_HOST_TIMEOUT_MS;
    char *rest = NULL;
    long ms = strtol(named, &rest, 10);
    if (rest != named && !*rest && ms > 0 && ms <= 600000) return ms;
    fprintf(stderr, "cap_https: %s=%s is not 1..600000 ms; the host fake keeps %d ms\n", CAP_HTTPS_HOST_TIMEOUT_VARIABLE, named,
            CAP_HTTPS_HOST_TIMEOUT_MS);
    return CAP_HTTPS_HOST_TIMEOUT_MS;
}

static char s_why[80];

const char *cap_https_why(void)
{
    return s_why;
}

/* The buffer the caller handed in, and where writing it stops. */
typedef struct {
    char   *buf;       /* NULL is valid: a caller may want only *out_len */
    size_t  cap;
    size_t  len;
    bool    oversize;  /* true once len would have reached cap */
} sink_t;

static size_t on_write(char *data, size_t n, size_t nmemb, void *user)
{
    sink_t *s = user;
    size_t total = n * nmemb;
    if (s->len + total >= s->cap) {
        /* `>=`, not `>`: a body of cap-1 bytes fits with its NUL terminator,
         * a body of cap does not - the same boundary
         * plugin/test/test_boundaries.py pins against the fake and the
         * ESP-IDF implementation both. Returning short here is what makes
         * curl_easy_perform() fail with CURLE_WRITE_ERROR; nothing is
         * copied into the caller's buffer once this fires. */
        s->oversize = true;
        return 0;
    }
    if (s->buf) {
        memcpy(s->buf + s->len, data, total);
    }
    s->len += total;
    return total;
}

/* What a CURLcode means, in the same vocabulary cap_https.h's callers
 * already read off the ESP-IDF implementation. libcurl's own code already
 * carries the distinction cap_https.c has to reconstruct with a DNS lookup
 * and a TCP probe, so this is a table, not a second classifier.
 *
 * `write_stopped`/`write_stopped_code` generalise what used to be a direct
 * `sink->oversize` read: a write callback returning short is CURLE_WRITE_ERROR
 * either way, but what it *means* differs by caller - the whole-buffer path
 * (on_write()) means "too large, refused"; the streaming path (on_write_stream())
 * means "the sink asked to stop", which is not a failure at all. Each caller
 * says which it was and what that should come back as, rather than this
 * function reaching into a struct shaped for only one of them. */
static esp_err_t classify(CURLcode rc, bool write_stopped,
                          esp_err_t write_stopped_code, CURL *cli)
{
    if (rc == CURLE_OK) {
        return ESP_OK;
    }
    if (rc == CURLE_WRITE_ERROR && write_stopped) {
        return write_stopped_code;
    }
    if (rc == CURLE_COULDNT_RESOLVE_HOST || rc == CURLE_COULDNT_RESOLVE_PROXY) {
        snprintf(s_why, sizeof(s_why), "name did not resolve");
        return ESP_ERR_NOT_FOUND;
    }
    if (rc == CURLE_COULDNT_CONNECT) {
        long os_errno = 0;
        curl_easy_getinfo(cli, CURLINFO_OS_ERRNO, &os_errno);
        snprintf(s_why, sizeof(s_why), "no tcp to host, errno %ld", os_errno);
        return CAP_HTTPS_ERR_NO_CONNECTION;
    }
    if (rc == CURLE_OPERATION_TIMEDOUT) {
        double ms = 0;
        curl_easy_getinfo(cli, CURLINFO_TOTAL_TIME, &ms);
        snprintf(s_why, sizeof(s_why), "timed out at %.0fms", ms * 1000);
        return ESP_ERR_TIMEOUT;
    }
    if (rc == CURLE_OUT_OF_MEMORY) {
        snprintf(s_why, sizeof(s_why), "no memory for the request");
        return ESP_ERR_NO_MEM;
    }
    if (rc == CURLE_PEER_FAILED_VERIFICATION || rc == CURLE_SSL_CACERT
        || rc == CURLE_SSL_CACERT_BADFILE || rc == CURLE_SSL_CERTPROBLEM
        || rc == CURLE_SSL_ISSUER_ERROR) {
        snprintf(s_why, sizeof(s_why), "%s", curl_easy_strerror(rc));
        return ESP_ERR_NOT_ALLOWED;
    }
    snprintf(s_why, sizeof(s_why), "%s", curl_easy_strerror(rc));
    return ESP_FAIL;
}

/* curl_slist_append() returns NULL on its own allocation failure without
 * freeing the list it was handed - assigning that straight back to a
 * `headers` variable would drop the only reference to whatever was already
 * built (the Content-Type node, on the second call) and leak it. Keep the
 * previous list on a failed append instead; the request still goes out
 * with one fewer header rather than leaking memory over it. Pulled out of
 * run() so the two-header special case (Content-Type, one extra line) is
 * not counted against the same function as the request it builds. */
static struct curl_slist *build_headers(const char *content_type,
                                        const char *extra_header)
{
    struct curl_slist *headers = NULL;
    if (content_type) {
        char line[80];
        snprintf(line, sizeof(line), "Content-Type: %s", content_type);
        struct curl_slist *next = curl_slist_append(headers, line);
        if (next) {
            headers = next;
        }
    }
    if (extra_header) {
        struct curl_slist *next = curl_slist_append(headers, extra_header);
        if (next) {
            headers = next;
        }
    }
    return headers;
}

/* Everything shared between the whole-buffer and streaming request paths:
 * URL, headers, timeout, TLS pinning, the protocol allowlist, and the POST
 * body. The one thing each caller still sets for itself is the write
 * callback and its WRITEDATA (on_write()/sink_t vs on_write_stream()/
 * stream_sink_t) - the one place the two paths actually differ. On
 * failure, `headers` and `cli` are already cleaned up; the caller just
 * returns what this handed back. */
static esp_err_t build_easy(CURL *cli, const char *method, const char *url,
                            struct curl_slist *headers, const char *body)
{
    curl_easy_setopt(cli, CURLOPT_URL, url);
    curl_easy_setopt(cli, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(cli, CURLOPT_TIMEOUT_MS, host_timeout_ms());
    curl_easy_setopt(cli, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(cli, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(cli, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(cli, CURLOPT_NOSIGNAL, 1L);
    /* `url` is not this project's own input - a plugin builds it (a store
     * manifest field, a discovered device's descriptor URL). Without this,
     * a URL of the wrong scheme would still be a "successful" request:
     * libcurl's own default protocol whitelist is everything it was built
     * with, which on a typical build includes file:// - so a plugin that
     * could get an attacker-influenced string into this parameter could
     * read local files through what is supposed to be a network
     * capability. cap_https.c's ESP-IDF backing cannot do this at all
     * (esp_http_client only speaks http/https); this keeps that same
     * restriction true on the host. CURLOPT_PROTOCOLS_STR (curl >= 7.85)
     * rather than the older CURLOPT_PROTOCOLS: the numeric form is
     * deprecated on this machine's libcurl and warns at compile time for
     * no behavior difference this file needs. */
    if (curl_easy_setopt(cli, CURLOPT_PROTOCOLS_STR, "http,https") != CURLE_OK) {
        /* CURLOPT_PROTOCOLS_STR itself is < 7.85 only, so a libcurl built
         * before that silently fails this call instead of restricting
         * anything - falling through would run the request under
         * libcurl's default allowlist, exactly the file:// exposure the
         * comment above exists to close. Fail closed instead. */
        snprintf(s_why, sizeof(s_why), "libcurl too old to restrict protocols");
        curl_slist_free_all(headers);
        curl_easy_cleanup(cli);
        return ESP_FAIL;
    }
    if (!strcmp(method, "POST")) {
        curl_easy_setopt(cli, CURLOPT_POST, 1L);
        curl_easy_setopt(cli, CURLOPT_POSTFIELDS, body ? body : "");
        curl_easy_setopt(cli, CURLOPT_POSTFIELDSIZE_LARGE,
                         (curl_off_t) (body ? strlen(body) : 0));
    }
    return ESP_OK;
}

/* `why` with the bytes for a body refused or cut short, and no part of one left in the caller's buffer. */
static void refusal_said(esp_err_t result, CURLcode transfer, const sink_t *sink)
{
    if (result == ESP_ERR_INVALID_SIZE) {
        snprintf(s_why, sizeof(s_why), "the answer is over %zu bytes", sink->cap - 1);
    } else if (transfer == CURLE_PARTIAL_FILE) {
        snprintf(s_why, sizeof(s_why), "the answer stopped part way, %zu bytes in", sink->len);
    }
    if (result != ESP_OK && result != ESP_ERR_INVALID_SIZE && sink->buf && sink->len) {
        sink->buf[0] = '\0';
    }
}

static esp_err_t run(const char *method, const char *url,
                     const char *content_type, const char *extra_header,
                     const char *body, char *buf, size_t cap, size_t *out_len)
{
    s_why[0] = '\0';
    esp_err_t up = cap_tcp_up();
    if (up != ESP_OK) {
        snprintf(s_why, sizeof(s_why), "%s",
                 up == ESP_ERR_INVALID_STATE ? "no interface holds an address"
                                             : "the IP stack would not start");
        return up;
    }
    if (!cap) {
        return ESP_ERR_INVALID_SIZE;
    }

    CURL *cli = curl_easy_init();
    if (!cli) {
        snprintf(s_why, sizeof(s_why), "no memory for a client");
        return ESP_ERR_NO_MEM;
    }

    struct curl_slist *headers = build_headers(content_type, extra_header);

    sink_t sink = { .buf = buf, .cap = cap };
    curl_easy_setopt(cli, CURLOPT_WRITEFUNCTION, on_write);
    curl_easy_setopt(cli, CURLOPT_WRITEDATA, &sink);
    esp_err_t built = build_easy(cli, method, url, headers, body);
    if (built != ESP_OK) {
        return built;
    }

    CURLcode rc = curl_easy_perform(cli);
    esp_err_t err = classify(rc, sink.oversize, ESP_ERR_INVALID_SIZE, cli);
    curl_slist_free_all(headers);
    curl_easy_cleanup(cli);
    refusal_said(err, rc, &sink);

    if (err == ESP_OK && buf) {
        buf[sink.len] = '\0';
    }
    if (err == ESP_OK && out_len) {
        *out_len = sink.len;
    }
    return err;
}

esp_err_t cap_https_get(const char *url, char *buf, size_t cap, size_t *out_len)
{
    return run("GET", url, NULL, NULL, NULL, buf, cap, out_len);
}

esp_err_t cap_https_post(const char *url, const char *content_type,
                         const char *extra_header, const char *body,
                         char *buf, size_t cap, size_t *out_len)
{
    return run("POST", url, content_type, extra_header, body, buf, cap,
               out_len);
}

/* @req PLG-58, issue #456.
 *
 * CURLOPT_WRITEFUNCTION is already how on_write() above receives the
 * response - a genuine streaming callback, called by libcurl once per piece
 * as it comes off the socket, not something reassembled from a buffer
 * afterward. The whole-buffer path just chose, until now, to copy every
 * piece into one caller buffer instead of handing each to something else.
 * This is the same callback mechanism pointed at the caller's own sink
 * instead. */
typedef struct {
    cap_https_sink_t sink;
    void             *ctx;
    bool             stopped;   /* the sink returned false */
    CURL             *cli;
    cap_https_meta_t *meta;     /* a conditional GET's, or NULL */
} stream_sink_t;

/* Status and length into `meta`, once; true when the body is the sink's. */
static bool meta_known(stream_sink_t *s)
{
    if (!s->meta) {
        return true;
    }
    if (!s->meta->status) {
        long status = 0;
        curl_off_t len = -1;
        curl_easy_getinfo(s->cli, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_getinfo(s->cli, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &len);
        s->meta->status = (int) status;
        s->meta->length = (int64_t) len;
    }
    return s->meta->status >= 200 && s->meta->status <= 299;
}

/* The value of header line `line` (`total` bytes) when it is `name` ("ETag:"), trimmed, its length in `*length`;
 * NULL when it is another header. */
static const char *header_value(const char *line, size_t total, const char *name, size_t *length)
{
    size_t key = strlen(name);
    if (total <= key || strncasecmp(line, name, key)) return NULL;
    const char *value = line + key;
    *length = total - key;
    while (*length && (*value == ' ' || *value == '\t')) { value++; (*length)--; }
    while (*length && (value[*length - 1] == '\r' || value[*length - 1] == '\n' || value[*length - 1] == ' ')) (*length)--;
    return value;
}

static size_t on_header_meta(char *line, size_t n, size_t nmemb, void *user)
{
    cap_https_meta_t *m = user;
    size_t total = n * nmemb, length;
    const char *value = header_value(line, total, "ETag:", &length);
    if (value && length < sizeof(m->etag)) {
        memcpy(m->etag, value, length);
        m->etag[length] = '\0';
    }
    if ((value = header_value(line, total, "Retry-After:", &length))) {
        m->retry_after = cap_https_retry_after(value);   /* trimmed: the CRLF after it ends the digits */
    }
    return total;
}

static size_t on_write_stream(char *data, size_t n, size_t nmemb, void *user)
{
    stream_sink_t *s = user;
    size_t total = n * nmemb;
    if (!meta_known(s)) {
        return total;   /* not a 2xx: read past, the sink never sees it */
    }
    if (!s->sink(data, total, s->ctx)) {
        /* Returning short here is what makes curl_easy_perform() answer
         * CURLE_WRITE_ERROR, same mechanism on_write()'s oversize path uses
         * - classify() is told below which meaning this one carries. */
        s->stopped = true;
        return 0;
    }
    return total;
}

/* An address and a libcurl handle; NULL, why said and *failed set, without either. */
static CURL *client_up(esp_err_t *failed)
{
    esp_err_t up = cap_tcp_up();
    if (up != ESP_OK) {
        snprintf(s_why, sizeof(s_why), "%s", up == ESP_ERR_INVALID_STATE ? "no interface holds an address" : "the IP stack would not start");
        *failed = up;
        return NULL;
    }
    CURL *cli = curl_easy_init();
    if (!cli) {
        snprintf(s_why, sizeof(s_why), "no memory for a client");
        *failed = ESP_ERR_NO_MEM;
    }
    return cli;
}

static esp_err_t run_stream(const char *method, const char *url,
                            const char *content_type, const char *extra_header,
                            const char *body, cap_https_meta_t *meta,
                            cap_https_sink_t sink, void *ctx)
{
    s_why[0] = '\0';
    esp_err_t failed = ESP_OK;
    CURL *cli = client_up(&failed);
    if (!cli) {
        return failed;
    }

    struct curl_slist *headers = build_headers(content_type, extra_header);

    stream_sink_t stream = { .sink = sink, .ctx = ctx, .cli = cli, .meta = meta };
    curl_easy_setopt(cli, CURLOPT_WRITEFUNCTION, on_write_stream);
    curl_easy_setopt(cli, CURLOPT_WRITEDATA, &stream);
    if (meta) {
        curl_easy_setopt(cli, CURLOPT_HEADERFUNCTION, on_header_meta);
        curl_easy_setopt(cli, CURLOPT_HEADERDATA, meta);
    }
    esp_err_t built = build_easy(cli, method, url, headers, body);
    if (built != ESP_OK) {
        return built;
    }
    struct curl_slist *connect_to = NULL;
    if (meta && meta->address) {
        char entry[24];
        snprintf(entry, sizeof(entry), "::%s:", meta->address);   /* any host, any port, to this address */
        connect_to = curl_slist_append(NULL, entry);
        curl_easy_setopt(cli, CURLOPT_CONNECT_TO, connect_to);
    }

    CURLcode rc = curl_easy_perform(cli);
    esp_err_t err = classify(rc, stream.stopped, ESP_OK, cli);
    if (err == ESP_OK) {
        meta_known(&stream);   /* a 304 has no body to have asked on */
    }
    curl_slist_free_all(headers);
    curl_slist_free_all(connect_to);
    curl_easy_cleanup(cli);
    return err;
}

esp_err_t cap_https_get_stream(const char *url, cap_https_sink_t sink, void *ctx)
{
    return run_stream("GET", url, NULL, NULL, NULL, NULL, sink, ctx);
}

esp_err_t cap_https_get_stream_meta(const char *url, cap_https_meta_t *meta,
                                    cap_https_sink_t sink, void *ctx)
{
    char inm[96];
    meta->status = 0;
    meta->length = -1;
    meta->etag[0] = '\0';
    meta->retry_after = -1;
    if (meta->if_none_match) {
        snprintf(inm, sizeof(inm), "If-None-Match: %s", meta->if_none_match);
    }
    return run_stream("GET", url, NULL, meta->if_none_match ? inm : NULL, NULL, meta, sink, ctx);
}

esp_err_t cap_https_post_stream(const char *url, const char *content_type,
                                const char *extra_header, const char *body,
                                cap_https_sink_t sink, void *ctx)
{
    return run_stream("POST", url, content_type, extra_header, body, NULL, sink, ctx);
}

/* ------------------------------------------------- any method, any header
 * @req NET-5. The libcurl twin of cap_https.c's cap_https_request_stream(): the same validation and the same refusal
 * to follow a redirect (FOLLOWLOCATION is already 0 in build_easy()), the answer of any status streamed to the sink. */

typedef struct {
    cap_https_sink_t   sink;
    void              *context;
    bool               stopped;
    CURL              *cli;
    cap_https_reply_t *reply;
    const cap_https_request_t *request;
} request_sink_t;

static size_t on_header_reply(char *line, size_t item_size, size_t item_count, void *user)
{
    request_sink_t *state = user;
    cap_https_reply_t *reply = state->reply;
    size_t total = item_size * item_count, key = sizeof("Content-Type:") - 1;
    const char *colon = memchr(line, ':', total);
    if (colon) {
        const char *value = colon + 1, *end = line + total;
        while (value < end && (*value == ' ' || *value == '\t')) value++;
        while (end > value && strchr("\r\n ", end[-1])) end--;
        https_answer_line(state->request, line, (size_t) (colon - line), value, (size_t) (end - value));
    }
    if (total > key && !strncasecmp(line, "Content-Type:", key)) {
        const char *value = line + key;
        size_t length = total - key;
        while (length && (*value == ' ' || *value == '\t')) { value++; length--; }
        while (length && (value[length - 1] == '\r' || value[length - 1] == '\n' || value[length - 1] == ' ')) length--;
        if (length < sizeof(reply->content_type)) {
            memcpy(reply->content_type, value, length);
            reply->content_type[length] = '\0';
        }
    }
    return total;
}

static size_t on_write_request(char *data, size_t item_size, size_t item_count, void *user)
{
    request_sink_t *state = user;
    size_t total = item_size * item_count;
    if (state->reply && !state->reply->status) {
        long status = 0;
        curl_off_t length = -1;
        curl_easy_getinfo(state->cli, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_getinfo(state->cli, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
        state->reply->status = (int) status;
        state->reply->length = (int64_t) length;
    }
    if (!state->sink(data, total, state->context)) {
        state->stopped = true;
        return 0;
    }
    return total;
}

static esp_err_t request_ok(const cap_https_request_t *request)
{
    static const char *const METHODS[] = { "GET", "POST", "PUT", "DELETE", "HEAD" };
    static const char *const OWNED[] = { "Host", "Content-Length", "Transfer-Encoding", "Connection" };
    s_why[0] = '\0';
    if (request && request->answer_headers) request->answer_headers[0] = '\0';
    if (!request || !request->url || !request->method) {
        snprintf(s_why, sizeof(s_why), "no method or url");
        return ESP_ERR_INVALID_ARG;
    }
    bool known = false;
    for (size_t row = 0; row < sizeof(METHODS) / sizeof(METHODS[0]); row++) {
        known = known || !strcmp(request->method, METHODS[row]);
    }
    if (!known) {
        snprintf(s_why, sizeof(s_why), "method is not GET, POST, PUT, DELETE or HEAD");
        return ESP_ERR_INVALID_ARG;
    }
    if (request->body_length && (!request->body || !strcmp(request->method, "GET") || !strcmp(request->method, "HEAD"))) {
        snprintf(s_why, sizeof(s_why), "%s carries no body", request->method);
        return ESP_ERR_INVALID_ARG;
    }
    if (request->header_count > CAP_HTTPS_REQUEST_HEADERS_MAX || (request->header_count && !request->headers)) {
        snprintf(s_why, sizeof(s_why), "more than %d headers", CAP_HTTPS_REQUEST_HEADERS_MAX);
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t row = 0; row < request->header_count; row++) {
        const cap_https_header_t *header = &request->headers[row];
        if (!header->name || !*header->name || strpbrk(header->name, " :\r\n\t") || !header->value || strpbrk(header->value, "\r\n")) {
            snprintf(s_why, sizeof(s_why), "header %u is not a name and a one-line value", (unsigned) row + 1);
            return ESP_ERR_INVALID_ARG;
        }
        for (size_t owned = 0; owned < sizeof(OWNED) / sizeof(OWNED[0]); owned++) {
            if (!strcasecmp(header->name, OWNED[owned])) {
                snprintf(s_why, sizeof(s_why), "%s is set by the client", OWNED[owned]);
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
    return ESP_OK;
}

/* `first` (NULL for none), then `request`'s headers, a line each; one libcurl cannot take is left out. */
static struct curl_slist *request_headers(const cap_https_request_t *request, const char *first)
{
    struct curl_slist *headers = first ? curl_slist_append(NULL, first) : NULL;
    for (size_t row = 0; row < request->header_count; row++) {
        char line[512];
        snprintf(line, sizeof(line), "%s: %s", request->headers[row].name, request->headers[row].value);
        struct curl_slist *next = curl_slist_append(headers, line);
        if (next) {
            headers = next;
        }
    }
    return headers;
}

/* The answer's body to `stream`, its headers to `reply`. */
static void answer_to(CURL *cli, request_sink_t *stream, cap_https_reply_t *reply)
{
    curl_easy_setopt(cli, CURLOPT_WRITEFUNCTION, on_write_request);
    curl_easy_setopt(cli, CURLOPT_WRITEDATA, stream);
    if (reply) {
        curl_easy_setopt(cli, CURLOPT_HEADERFUNCTION, on_header_reply);
        curl_easy_setopt(cli, CURLOPT_HEADERDATA, stream);
    }
}

/* A HEAD, or an answer with no body, never reached the writer: its status and length as libcurl has them. */
static void reply_settle(esp_err_t result, CURL *cli, cap_https_reply_t *reply)
{
    if (result == ESP_OK && reply && !reply->status) {
        long status = 0;
        curl_off_t length = -1;
        curl_easy_getinfo(cli, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_getinfo(cli, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
        reply->status = (int) status;
        reply->length = (int64_t) length;
    }
}

esp_err_t cap_https_request_stream(const cap_https_request_t *request, cap_https_reply_t *reply,
                                   cap_https_sink_t sink, void *context)
{
    if (reply) {
        *reply = (cap_https_reply_t) { .status = 0, .length = -1 };   /* no headers yet, no Content-Type */
    }
    esp_err_t result = request_ok(request);
    if (result != ESP_OK) {
        return result;
    }
    CURL *cli = client_up(&result);
    if (!cli) {
        return result;
    }
    struct curl_slist *headers = request_headers(request, NULL);
    request_sink_t stream = { .sink = sink, .context = context, .cli = cli, .reply = reply, .request = request };
    answer_to(cli, &stream, reply);
    /* build_easy() frees `headers` and `cli` itself when it fails, as it does for every other caller. */
    result = build_easy(cli, "GET", request->url, headers, NULL);
    if (result != ESP_OK) {
        return result;
    }
    if (!strcmp(request->method, "HEAD")) {
        curl_easy_setopt(cli, CURLOPT_NOBODY, 1L);
    } else if (strcmp(request->method, "GET")) {
        curl_easy_setopt(cli, CURLOPT_CUSTOMREQUEST, request->method);
        if (request->body_length) {
            curl_easy_setopt(cli, CURLOPT_POSTFIELDS, request->body);
            curl_easy_setopt(cli, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t) request->body_length);
        }
    }
    CURLcode curl_code = curl_easy_perform(cli);
    result = classify(curl_code, stream.stopped, ESP_OK, cli);
    reply_settle(result, cli, reply);
    curl_slist_free_all(headers);
    curl_easy_cleanup(cli);
    return result;
}

#if PANEL_DEV_PYTHON
/* @req DEV-49: cap_https_request_stream_from()'s libcurl twin: a read callback with no size set, which libcurl sends
 * as chunked transfer coding. */
typedef struct {
    cap_https_source_t source;
    void              *context;
    bool               abandoned;
} body_source_t;

static size_t on_read_body(char *buffer, size_t item_size, size_t item_count, void *user)
{
    body_source_t *body = user;
    long got = body->source(buffer, item_size * item_count, body->context);
    if (got < 0) {
        body->abandoned = true;
        return CURL_READFUNC_ABORT;
    }
    return (size_t) got;
}

/* A streamed request's checks, as the ESP half makes them; why said otherwise. */
static esp_err_t stream_from_ok(const cap_https_request_t *request, cap_https_source_t source)
{
    esp_err_t result = request_ok(request);
    if (result != ESP_OK) {
        return result;
    }
    if (!source || request->body || (strcmp(request->method, "POST") && strcmp(request->method, "PUT") && strcmp(request->method, "DELETE"))) {
        snprintf(s_why, sizeof(s_why), "a streamed body is POST, PUT or DELETE, and the only body");
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

esp_err_t cap_https_request_stream_from(const cap_https_request_t *request, cap_https_source_t source,
                                        void *source_context, cap_https_reply_t *reply,
                                        cap_https_sink_t sink, void *sink_context)
{
    if (reply) {
        *reply = (cap_https_reply_t) { .status = 0, .length = -1 };   /* no headers yet, no Content-Type */
    }
    esp_err_t result = stream_from_ok(request, source);
    if (result != ESP_OK) {
        return result;
    }
    CURL *cli = client_up(&result);
    if (!cli) {
        return result;
    }
    struct curl_slist *headers = request_headers(request, "Transfer-Encoding: chunked");
    request_sink_t stream = { .sink = sink, .context = sink_context, .cli = cli, .reply = reply, .request = request };
    body_source_t body = { .source = source, .context = source_context };
    answer_to(cli, &stream, reply);
    result = build_easy(cli, "GET", request->url, headers, NULL);
    if (result != ESP_OK) {
        return result;
    }
    curl_easy_setopt(cli, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(cli, CURLOPT_CUSTOMREQUEST, request->method);
    curl_easy_setopt(cli, CURLOPT_READFUNCTION, on_read_body);
    curl_easy_setopt(cli, CURLOPT_READDATA, &body);
    CURLcode curl_code = curl_easy_perform(cli);
    result = body.abandoned ? ESP_FAIL : classify(curl_code, stream.stopped, ESP_OK, cli);
    if (body.abandoned) {
        snprintf(s_why, sizeof(s_why), "the streamed body was abandoned");
    }
    reply_settle(result, cli, reply);
    curl_slist_free_all(headers);
    curl_easy_cleanup(cli);
    return result;
}
#endif
