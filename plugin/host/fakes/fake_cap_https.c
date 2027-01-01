/* @req PLG-21
 * @req PLG-58
 *
 * The `https` capability's double.
 *
 * @mirrors plugin/caps/cap_https/cap_https.c
 *   refuse  the stack is not up            -> whatever cap_tcp_up() said,
 *                                             passed through, because "no
 *                                             address yet" is the one failure
 *                                             here worth waiting through and
 *                                             a caller cannot wait for what
 *                                             it cannot see
 *   refuse  a response of `cap` bytes or   -> ESP_ERR_INVALID_SIZE, nothing
 *           more                              written, connection closed
 *   refuse  the read failed                -> ESP_FAIL
 *   refuse  the peer closed the socket     -> ESP_FAIL, with whatever
 *           part way through the body         arrived already handed to a
 *                                             streaming sink
 *   accept  a response of cap-1 bytes      -> ESP_OK, NUL-terminated,
 *                                             *out_len = the byte count
 *
 * The size refusal is the one that matters and the reason this file is
 * written the way it is. The real capability compares `len >= cap` *before*
 * reading a byte and returns ESP_ERR_INVALID_SIZE, on the argument that a
 * truncated XML document parses to nonsense and nobody notices for a week. A
 * double that truncated instead would make every caller's overflow branch
 * pass here and fail on the panel. So: `>=`, not `>`; nothing written to the
 * caller's buffer; and plugin/host/contract/cap_contract.c pins the boundary
 * at exactly cap-1 accepted and cap refused.
 *
 * One thing the real capability does that this cannot, recorded rather than
 * modelled: it talks to esp_http_client, so an HTTP status is not visible to a
 * buffer-call caller at all - a 404 arrives as a body, and neither the
 * capability nor this double can report one. (Its size refusal no longer
 * depends on Content-Length: a body with none is refused once a byte arrives
 * past cap-1, which is what this double does for every body - #3327.)
 *
 * The cut-short refusal is modelled separately from fake_https_fail() because
 * the prefix has to be delivered before the failure: a double that failed
 * with nothing handed over would make the caller-side bug of #488 - a prefix
 * that looked fine - unreachable here.
 */
#include "cap_https.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_tcp.h"
#include "fakes.h"

#define MAX_RULES  8
#define MAX_CALLS  16
#define BODY_MAX   (512 * 1024)

typedef struct {
    char      match[128];
    char     *body;                 /* owned */
    size_t    len;
    size_t    deliver;              /* bytes before the peer hangs up... */
    bool      cut;                  /* ...and whether it does at all */
    esp_err_t err;
    char      why[80];              /* what cap_https_why() answers after it */
    int       status;               /* 0: 200 */
    char      etag[72];             /* "": none; a matching If-None-Match is a 304 */
    int       retry_after;          /* Retry-After's seconds; -1: none */
    char      content_type[96];     /* the answer's Content-Type, "": none */
} rule_t;

static rule_t s_rule[MAX_RULES];
static int    s_nrules;

static char   s_url[MAX_CALLS][256];
static char   s_last_url[256];   /* the last call's, past MAX_CALLS too */
static int    s_ncalls;
static char   s_method[8];
static char   s_ctype[64];
static char   s_header[128];
static char  *s_body;
static size_t s_body_len;
static char   s_why[80];
static char   s_address[20];
static char   s_headers[512];   /* the last cap_https_request_stream()'s headers, "Name: value\n" each */

/* @req PLG-58. 0 means "the whole body in one call", the default - a test
 * that does not care about chunking should not have to ask for a
 * particular shape. A test that does (json_stream_feed()'s own boundary
 * cases, composed through this fake rather than a real socket) sets this
 * once with fake_https_stream_chunk_size(). */
static size_t s_stream_chunk;

const char *cap_https_why(void)
{
    return s_why;
}

/* One call counted, its URL kept. */
static void record_call(const char *url)
{
    snprintf(s_last_url, sizeof s_last_url, "%s", url ? url : "");
    if (s_ncalls < MAX_CALLS) memcpy(s_url[s_ncalls], s_last_url, sizeof s_last_url);
    s_ncalls++;
}

static void drop_rules(void)
{
    for (int i = 0; i < s_nrules; i++) {
        free(s_rule[i].body);
    }
    s_nrules = 0;
}

void fake_https_reset(void)
{
    drop_rules();
    s_ncalls = 0;
    s_method[0] = s_ctype[0] = s_header[0] = s_why[0] = s_address[0] = s_headers[0] = '\0';
    free(s_body);
    s_body = NULL;
    s_body_len = 0;
    s_stream_chunk = 0;
}

void fake_https_stream_chunk_size(size_t n)
{
    s_stream_chunk = n;
}

static rule_t *add(const char *match)
{
    if (s_nrules >= MAX_RULES) {
        return NULL;
    }
    rule_t *r = &s_rule[s_nrules++];
    memset(r, 0, sizeof(*r));
    r->retry_after = -1;
    snprintf(r->match, sizeof(r->match), "%s", match ? match : "");
    return r;
}

static rule_t *find(const char *url)
{
    for (int i = s_nrules - 1; i >= 0; i--) {      /* later rules win */
        if (url && strstr(url, s_rule[i].match)) {
            return &s_rule[i];
        }
    }
    return NULL;
}

/* One sentence for a response the peer cut short, and one place it is
 * written: both transaction paths below reach it, with different numbers. */
static esp_err_t cut_short(size_t got, size_t whole)
{
    snprintf(s_why, sizeof(s_why), "the answer stopped part way, %u of %u bytes",
             (unsigned) got, (unsigned) whole);
    return ESP_FAIL;
}

/* What every call does before its answer: the stack checked, the call counted, its rule found or its failure
 * returned. */
static esp_err_t open_call(const char *method, const char *url, rule_t **rule)
{
    /* First, exactly as the real one does: no stack, no request - and the
     * answer is the one cap_tcp_up() gave, not ESP_FAIL. Flattening it was
     * how "the panel has no address yet" and "the read broke" arrived at a
     * caller as the same code. */
    s_why[0] = '\0';
    esp_err_t up = cap_tcp_up();
    if (up != ESP_OK) {
        snprintf(s_why, sizeof(s_why), "%s",
                 up == ESP_ERR_INVALID_STATE ? "no interface holds an address"
                                             : "the IP stack would not start");
        return up;
    }
    snprintf(s_method, sizeof(s_method), "%s", method);
    record_call(url);

    rule_t *r = *rule = find(url);
    if (!r) {
        /* Nothing programmed. The real capability would try to connect, fail,
         * and then probe the host over plain TCP to find out how far it got;
         * ESP_ERR_HTTP_CONNECT with the probe having failed too is what that
         * looks like to a caller. */
        snprintf(s_why, sizeof(s_why), "no tcp to host, errno 113");
        return CAP_HTTPS_ERR_NO_CONNECTION;
    }
    if (r->err != ESP_OK) {
        /* The measurements the real capability takes - elapsed milliseconds,
         * the largest free block, the X.509 verify flags - have no meaning
         * here, so the double does not invent them. A test that wants one
         * says so with fake_https_fail_why(), and what it says is carried
         * through verbatim. That is the honest shape: the double reproduces
         * the *plumbing* of cap_https_why(), and the test supplies the
         * content the device would have measured. */
        snprintf(s_why, sizeof(s_why), "%s", r->why);
        return r->err;
    }
    return ESP_OK;
}

/* The whole of the transaction, shared by GET and POST because the real
 * capability shares run() between them. */
static esp_err_t transact(const char *method, const char *url,
                          char *buf, size_t cap, size_t *out_len)
{
    rule_t *r;
    esp_err_t opened = open_call(method, url, &r);
    if (opened != ESP_OK) {
        return opened;
    }
    if (r->len + 1 > cap) {
        /* `len >= cap` in the real one, written the same way round: a body of
         * cap-1 bytes fits with its terminator, a body of cap does not.
         * Nothing is written to the caller's buffer. */
        return ESP_ERR_INVALID_SIZE;
    }
    /* After the size refusal, because the real run() answers that one off
     * the headers before it reads a byte and so never reaches its own
     * truncation check. No sink here, so the prefix is simply lost - as the
     * real run() loses it. */
    if (r->cut) {
        return cut_short(r->deliver, r->len);
    }
    if (buf) {
        memcpy(buf, r->body, r->len);
        buf[r->len] = '\0';
    }
    if (out_len) {
        *out_len = r->len;
    }
    return ESP_OK;
}

/* @req PLG-58. The streaming twin of transact(): same rule lookup, same
 * network-down gate, but the matched body is handed to `sink` in
 * `s_stream_chunk`-sized pieces (or one piece, the default) instead of
 * copied into a caller buffer - and there is no size refusal, because a
 * streamed fetch has no buffer to overflow. A sink that returns false stops
 * the delivery and answers ESP_OK, the same as every real backend. */
/* The rule's status, length and ETag into `meta`; false when the body is not the sink's. */
static bool meta_wants_body(const rule_t *r, cap_https_meta_t *meta)
{
    if (!meta) {
        return true;
    }
    bool same = meta->if_none_match && r->etag[0] && !strcmp(meta->if_none_match, r->etag);
    meta->status = same ? 304 : r->status ? r->status : 200;
    meta->length = same ? 0 : (int64_t) r->len;
    snprintf(meta->etag, sizeof(meta->etag), "%s", r->etag);
    meta->retry_after = r->retry_after;
    return meta->status >= 200 && meta->status <= 299;
}

static esp_err_t transact_stream(const char *method, const char *url,
                                 cap_https_meta_t *meta, cap_https_sink_t sink, void *ctx)
{
    rule_t *r;
    esp_err_t opened = open_call(method, url, &r);
    if (opened != ESP_OK) {
        return opened;
    }
    if (!meta_wants_body(r, meta)) {
        return ESP_OK;
    }
    size_t have = r->cut ? r->deliver : r->len;
    size_t chunk = s_stream_chunk ? s_stream_chunk : have;
    if (chunk == 0) {
        chunk = 1;   /* a zero-length body still needs a positive step size */
    }
    for (size_t off = 0; off < have; off += chunk) {
        size_t take = have - off < chunk ? have - off : chunk;
        if (!sink(r->body + off, take, ctx)) {
            return ESP_OK;
        }
    }
    if (r->cut) {
        return cut_short(have, r->len);
    }
    return ESP_OK;
}

esp_err_t cap_https_get(const char *url, char *buf, size_t cap, size_t *out_len)
{
    return transact("GET", url, buf, cap, out_len);
}

esp_err_t cap_https_get_stream(const char *url, cap_https_sink_t sink, void *ctx)
{
    return transact_stream("GET", url, NULL, sink, ctx);
}

/* Where a fetch of `url` connects: the pinned address, or the name resolved again as esp_http_client would. */
static void record_address(const char *url, const char *pinned)
{
    char host[64] = "";
    const char *start = strstr(url, "://");
    start = start ? start + 3 : url;
    size_t span = strcspn(start, "/?#");
    const char *at = memchr(start, '@', span);
    if (at) {
        span -= (size_t) (at + 1 - start);
        start = at + 1;
    }
    span = strcspn(start, ":/?#");
    if (span < sizeof(host)) {
        memcpy(host, start, span);
        host[span] = '\0';
    }
    if (pinned) {
        snprintf(s_address, sizeof(s_address), "%s", pinned);
    } else if (cap_tcp_resolve(host, s_address, sizeof(s_address)) != ESP_OK) {
        s_address[0] = '\0';
    }
}

/* The kept connection: a name for the origin and the address it was opened to. Closed after any error, as the real one. */
struct cap_https_kept {
    char origin[88], address[20];
};
static int s_links_opened, s_links_open;

int fake_https_links_opened(void) { return s_links_opened; }
bool fake_https_link_open(void) { return s_links_open > 0; }

/* The bytes of `url` that name what a connection can be kept for; 0 for none. */
static size_t origin_length(const char *url)
{
    const char *host = strstr(url, "://");
    size_t length = host ? (size_t) (host + 3 - url) + strcspn(host + 3, "/?#") : 0;
    return length < sizeof(((cap_https_kept_t *) 0)->origin) && !memchr(url, '@', length) ? length : 0;
}

bool cap_https_kept_for(const cap_https_kept_t *kept, const char *url)
{
    size_t length = origin_length(url);
    return kept && length && strlen(kept->origin) == length && !memcmp(kept->origin, url, length);
}

void cap_https_kept_close(cap_https_kept_t **kept)
{
    if (*kept) {
        s_links_open--;
        free(*kept);
        *kept = NULL;
    }
}

static void keep(cap_https_kept_t **kept, const char *url)
{
    cap_https_kept_close(kept);
    size_t length = origin_length(url);
    s_links_opened++;
    if (length == 0) {
        return;
    }
    *kept = calloc(1, sizeof(**kept));
    if (*kept) {
        s_links_open++;
        memcpy((*kept)->origin, url, length);
        memcpy((*kept)->address, s_address, sizeof(s_address));
    }
}

esp_err_t cap_https_get_stream_meta(const char *url, cap_https_meta_t *meta,
                                    cap_https_sink_t sink, void *ctx)
{
    if (meta->kept && cap_https_kept_for(*meta->kept, url)) {
        memcpy(s_address, (*meta->kept)->address, sizeof(s_address));
    } else {
        record_address(url, meta->address);
        if (meta->kept) {
            keep(meta->kept, url);
        }
    }
    meta->retry_after = -1;
    snprintf(s_header, sizeof(s_header), "%s%s", meta->if_none_match ? "If-None-Match: " : "",
             meta->if_none_match ? meta->if_none_match : "");
    esp_err_t result = transact_stream("GET", url, meta, sink, ctx);
    if (result != ESP_OK && meta->kept) {
        cap_https_kept_close(meta->kept);
    }
    return result;
}

/* Records what a POST (whole-buffer or streaming - both call this
 * identically) was called with, for `fake_https_last_*` to read back. The
 * real capability calls strlen(body) with no NULL check, so a plugin
 * posting NULL crashes on the device; recording it as a zero-length body
 * here would hide that - the contract test asserts the double is not
 * kinder than the capability. */
static void record_post(const char *content_type, const char *extra_header,
                        const char *body)
{
    snprintf(s_ctype, sizeof(s_ctype), "%s", content_type ? content_type : "");
    snprintf(s_header, sizeof(s_header), "%s", extra_header ? extra_header : "");
    free(s_body);
    s_body_len = body ? strlen(body) : 0;
    s_body = malloc(s_body_len + 1);
    if (s_body) {
        memcpy(s_body, body ? body : "", s_body_len);
        s_body[s_body_len] = '\0';
    }
}

esp_err_t cap_https_post_stream(const char *url, const char *content_type,
                                const char *extra_header, const char *body,
                                cap_https_sink_t sink, void *ctx)
{
    record_post(content_type, extra_header, body);
    return transact_stream("POST", url, NULL, sink, ctx);
}

esp_err_t cap_https_post(const char *url, const char *content_type,
                         const char *extra_header, const char *body,
                         char *buf, size_t cap, size_t *out_len)
{
    record_post(content_type, extra_header, body);
    return transact("POST", url, buf, cap, out_len);
}

/* ------------------------------------------------------- what a test says */

static rule_t *reply_rule(const char *match, const char *body)
{
    rule_t *r = add(match);
    if (!r) {
        return NULL;
    }
    r->len = body ? strlen(body) : 0;
    r->body = malloc(r->len + 1);
    if (r->body) {
        memcpy(r->body, body ? body : "", r->len + 1);
    }
    return r;
}

void fake_https_reply(const char *match, const char *body)
{
    reply_rule(match, body);
}

void fake_https_fixture(const char *match, const char *file)
{
    char path[512];
    const char *root = fake_fixture_dir();
    snprintf(path, sizeof(path), "%s/%s", root, file);
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "fake_https_fixture: no such fixture: %s\n", path);
        fake_https_fail(match, ESP_ERR_NOT_FOUND);
        return;
    }
    rule_t *r = add(match);
    if (!r) {
        fclose(f);
        return;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0 || n > BODY_MAX) {
        n = 0;
    }
    r->body = malloc((size_t) n + 1);
    r->len = r->body ? fread(r->body, 1, (size_t) n, f) : 0;
    if (r->body) {
        r->body[r->len] = '\0';
    }
    fclose(f);
}

void fake_https_fail(const char *match, esp_err_t err)
{
    rule_t *r = add(match);
    if (r) {
        r->err = err ? err : ESP_FAIL;
    }
}

void fake_https_fail_why(const char *match, esp_err_t err, const char *why)
{
    rule_t *r = add(match);
    if (r) {
        r->err = err ? err : ESP_FAIL;
        snprintf(r->why, sizeof(r->why), "%s", why ? why : "");
    }
}

/* issue #488. A modifier, not a fourth body constructor: it applies to the
 * rule just programmed, whichever of the three made it, so a fixture cut
 * mid-document - the realistic shape - is expressible too. `n` at or past
 * the body's length is not a cut; the peer delivered all of it. */
void fake_https_truncate_after(size_t n)
{
    if (s_nrules == 0) {
        return;
    }
    rule_t *r = &s_rule[s_nrules - 1];
    r->deliver = n;
    r->cut = n < r->len;
}

/* PLG-58. Modifiers of the rule just programmed, as truncate_after is. */
void fake_https_etag(const char *etag)
{
    if (s_nrules > 0) {
        snprintf(s_rule[s_nrules - 1].etag, sizeof(s_rule[0].etag), "%s", etag ? etag : "");
    }
}

void fake_https_status(int status)
{
    if (s_nrules > 0) {
        s_rule[s_nrules - 1].status = status;
    }
}

void fake_https_retry_after(int seconds)
{
    if (s_nrules > 0) {
        s_rule[s_nrules - 1].retry_after = seconds;
    }
}

void fake_https_reply_of_size(const char *match, size_t n)
{
    rule_t *r = add(match);
    if (!r || n > BODY_MAX) {
        return;
    }
    r->body = malloc(n + 1);
    if (!r->body) {
        return;
    }
    memset(r->body, 'x', n);
    r->body[n] = '\0';
    r->len = n;
}

int fake_https_call_count(void) { return s_ncalls; }
const char *fake_https_last_address(void) { return s_address; }

const char *fake_https_url_at(int i)
{
    return (i >= 0 && i < s_ncalls && i < MAX_CALLS) ? s_url[i] : NULL;
}

const char *fake_https_last_url(void)
{
    return s_ncalls ? s_last_url : NULL;
}

const char *fake_https_last_method(void) { return s_method[0] ? s_method : NULL; }
const char *fake_https_last_content_type(void) { return s_ctype[0] ? s_ctype : NULL; }
const char *fake_https_last_header(void) { return s_header[0] ? s_header : NULL; }
const char *fake_https_last_body(void) { return s_body; }
size_t      fake_https_last_body_len(void) { return s_body_len; }

/* ----------------------------------------------- any method, any header
 * @req NET-5. cap_https_request_stream()'s double: the same refusals as cap_https.c's request_ok(), the request recorded
 * (method, url, headers, binary body), and the rule's body streamed with its status and content type whatever the status
 * is. A HEAD streams nothing. */

void fake_https_content_type(const char *type)
{
    if (s_nrules) {
        snprintf(s_rule[s_nrules - 1].content_type, sizeof(s_rule[0].content_type), "%s", type ? type : "");
    }
}

const char *fake_https_last_request_headers(void)
{
    return s_headers;
}

static esp_err_t request_refused(const char *why)
{
    snprintf(s_why, sizeof(s_why), "%s", why);
    return ESP_ERR_INVALID_ARG;
}

esp_err_t cap_https_request_stream(const cap_https_request_t *request, cap_https_reply_t *reply,
                                   cap_https_sink_t sink, void *context)
{
    static const char *const METHODS[] = { "GET", "POST", "PUT", "DELETE", "HEAD" };
    static const char *const OWNED[] = { "Host", "Content-Length", "Transfer-Encoding", "Connection" };
    if (reply) {
        reply->status = 0;
        reply->length = -1;
        reply->content_type[0] = '\0';
    }
    s_why[0] = '\0';
    if (!request || !request->url || !request->method) {
        return request_refused("no method or url");
    }
    bool known = false;
    for (size_t row = 0; row < sizeof(METHODS) / sizeof(METHODS[0]); row++) {
        known = known || !strcmp(request->method, METHODS[row]);
    }
    if (!known) {
        return request_refused("method is not GET, POST, PUT, DELETE or HEAD");
    }
    if (request->body_length && (!request->body || !strcmp(request->method, "GET") || !strcmp(request->method, "HEAD"))) {
        return request_refused("this method carries no body");
    }
    if (request->header_count > CAP_HTTPS_REQUEST_HEADERS_MAX || (request->header_count && !request->headers)) {
        return request_refused("too many headers");
    }
    for (size_t row = 0; row < request->header_count; row++) {
        const cap_https_header_t *header = &request->headers[row];
        if (!header->name || !*header->name || strpbrk(header->name, " :\r\n\t") || !header->value || strpbrk(header->value, "\r\n")) {
            return request_refused("a header is not a name and a one-line value");
        }
        for (size_t owned = 0; owned < sizeof(OWNED) / sizeof(OWNED[0]); owned++) {
            if (!strcasecmp(header->name, OWNED[owned])) {
                return request_refused("a header is set by the client");
            }
        }
    }
    esp_err_t up = cap_tcp_up();
    if (up != ESP_OK) {
        snprintf(s_why, sizeof(s_why), "%s", up == ESP_ERR_INVALID_STATE ? "no interface holds an address" : "the IP stack would not start");
        return up;
    }
    snprintf(s_method, sizeof(s_method), "%s", request->method);
    record_call(request->url);
    s_headers[0] = '\0';
    for (size_t row = 0; row < request->header_count; row++) {
        size_t used = strlen(s_headers);
        snprintf(s_headers + used, sizeof(s_headers) - used, "%s: %s\n", request->headers[row].name, request->headers[row].value);
    }
    free(s_body);
    s_body_len = request->body_length;
    s_body = malloc(s_body_len + 1);
    if (s_body) {
        memcpy(s_body, request->body ? request->body : "", s_body_len);
        s_body[s_body_len] = '\0';
    }
    rule_t *rule = find(request->url);
    if (!rule) {
        snprintf(s_why, sizeof(s_why), "no tcp to host, errno 113");
        return CAP_HTTPS_ERR_NO_CONNECTION;
    }
    if (rule->err != ESP_OK) {
        snprintf(s_why, sizeof(s_why), "%s", rule->why);
        return rule->err;
    }
    if (reply) {
        reply->status = rule->status ? rule->status : 200;
        reply->length = (int64_t) rule->len;
        snprintf(reply->content_type, sizeof(reply->content_type), "%s", rule->content_type);
    }
    if (!strcmp(request->method, "HEAD")) {
        return ESP_OK;
    }
    size_t have = rule->cut ? rule->deliver : rule->len;
    size_t chunk = s_stream_chunk ? s_stream_chunk : have;
    if (chunk == 0) {
        chunk = 1;
    }
    for (size_t off = 0; off < have; off += chunk) {
        size_t take = have - off < chunk ? have - off : chunk;
        if (!sink(rule->body + off, take, context)) {
            return ESP_OK;
        }
    }
    return rule->cut ? cut_short(have, rule->len) : ESP_OK;
}

#if PANEL_DEV_PYTHON
/* The dev session's streamed upload (DEV-49): this double has no programmed answer for one, so it refuses, named. */
esp_err_t cap_https_request_stream_from(const cap_https_request_t *request, cap_https_source_t source, void *source_context,
                                        cap_https_reply_t *reply, cap_https_sink_t sink, void *context)
{
    (void) request, (void) source, (void) source_context, (void) sink, (void) context;
    if (reply) {
        reply->status = 0;
        reply->length = -1;
        reply->content_type[0] = '\0';
    }
    return request_refused("the double streams no request body: test it against real_cap_https.c");
}
#endif
