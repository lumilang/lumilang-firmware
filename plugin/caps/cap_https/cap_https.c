/*
 * The `https` capability, over esp_http_client.
 *
 * It is a wrapper and it stays a wrapper. esp_http_client's own API is broad
 * enough that re-exporting it would let a plugin do anything the firmware can,
 * which is the failure mode the whole capability idea exists to avoid: an
 * interface wide enough to be convenient is wide enough to be a published ABI
 * nobody can change later.
 *
 * Refusing an oversized response rather than truncating is the same stance
 * lumilang/SPEC.md takes about unknown node types. This tree has produced three
 * silent-failure bugs already and none of them were found by the thing that
 * broke.
 *
 * The other thing it does now is say which failure happened.
 * esp_http_client_open() answers ESP_ERR_HTTP_CONNECT for a name that does not
 * resolve, a port that refuses, a TLS handshake that could not allocate, a
 * certificate the bundle will not vouch for and a handshake that ran out of
 * time. Those are five different problems with five different fixes, and a
 * panel that prints the same six words for all of them tells the person
 * standing in front of it nothing they can act on. Everything below the
 * `run()` boundary exists to take that one code apart again, out of material
 * the client already has: the esp-tls error handle it hands to HTTP_EVENT_ERROR,
 * the socket errno, the wall clock across the call, the heap at the moment the
 * handshake needed it, and - when the connect itself failed - one plain TCP
 * probe to the same host, which is the difference between "this board cannot
 * open a socket through this capability at all" and "it can, and TLS is what
 * broke".
 *
 * That last one is worth being blunt about. As of this change no
 * capability-mediated network connection had ever been observed to complete on
 * real silicon - the emulator takes cap_tcp's openeth path and proves only
 * itself - so "does any of this work on a board" was an open question and the
 * only evidence anyone had was one ESP_ERR_HTTP_CONNECT. The probe is how a
 * panel answers it without a debugger attached.
 */
/* @req PLG-3
 * @req PLG-58
 * @req NET-5 */
#include "cap_https.h"
#include "cap_https_lines.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cap_tcp.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_tls.h"
#include "http_parser.h"
#include "mbedtls/x509.h"
#include "whole_body.h"
#include "retry_after.h"

static const char *TAG = "cap.https";

/* The net record, one line per step (grammar: cap_tcp.c), in order: `pin name addr` (a caller's checked address
 * replaces DNS), `req host port tls to`, `open=begin heap blk` (mbedTLS allocates next), `open=ok|fail`, `http`, `done`;
 * after a failure only, so a healthy poll never resolves or connects twice: `dns`, `tcp`, `verdict why`. */

/* cap_https.h publishes this code so a caller does not have to include
 * esp_http_client.h to read it. Here is where the two are held together. */
_Static_assert(CAP_HTTPS_ERR_NO_CONNECTION == ESP_ERR_HTTP_CONNECT,
               "cap_https.h's no-connection code has drifted from the client's");

/* Four seconds was the old figure and it had never been exercised against
 * anything but SLIRP, where the whole exchange is local and effectively
 * instant. On a real 2.4 GHz link the same budget has to cover a DNS lookup
 * (lwIP tries each configured server with its own retry, so a slow or missing
 * resolver spends seconds before it gives up), a TCP handshake across the AP,
 * and then a full TLS 1.2 handshake: an RSA-2048 signature check plus chain
 * verification against esp_crt_bundle, which Espressif's own client examples
 * put at 2-4 s on a 160 MHz part and which stretches past that on a congested
 * or weak link. Four seconds could not reliably cover the handshake alone.
 *
 * Twelve is chosen to fit the slow case with margin and no more. The cost of
 * being generous is real and worth stating: esp_http_client applies this per
 * phase rather than to the request as a whole - once to connect, then to each
 * read - so a genuinely wedged fetch can hold the runtime's single shared
 * worker (PLG-31) for roughly twice this before it gives up, and while that
 * worker is held no other plugin can do any work at all. Twelve keeps that
 * worst case under half a minute, which is a panel that recovers on its own
 * inside the time a person would take to reach for the reload button. A
 * larger number buys handshakes nobody should be waiting for anyway.
 */
#define CAP_HTTPS_TLS_TIMEOUT_MS    12000

/* And four stays four for a request with no handshake in it.
 *
 * The whole of the increase above is the handshake's, and most plain-HTTP
 * calls in this tree are to a device on the same segment - a Sonos player on
 * :1400, a TV on :8001 - polled repeatedly while a screen is open. Giving
 * those the TLS budget would make one powered-off speaker cost three times as
 * much of the shared worker per poll as it does today, in exchange for
 * covering a handshake they do not have. A timeout is a statement about what
 * the call has to do; these two calls do different things. */
#define CAP_HTTPS_PLAIN_TIMEOUT_MS   4000

static int timeout_for(const char *url)
{
    return (url && strncmp(url, "https:", 6) == 0) ? CAP_HTTPS_TLS_TIMEOUT_MS
                                                   : CAP_HTTPS_PLAIN_TIMEOUT_MS;
}

/* How long to spend proving a plain TCP connection to the same host once the
 * request has already failed. Short on purpose: this runs only on the failure
 * path, and it is added to a fetch that has just spent its whole timeout. */
#define CAP_HTTPS_PROBE_MS    2500

/* Why the last call failed, in measurements rather than in words. The words
 * belong to the caller - only it knows whether the host at the other end is
 * "the store" or "the speaker" - and the numbers belong here, because this is
 * the only place that has them. Empty after a call that succeeded.
 *
 * One buffer, no lock. Every caller of this capability runs on the runtime's
 * single shared worker (PLG-31), so there is exactly one request in flight in
 * an image at a time; that is the same argument plugin-manager's two-catalogue
 * split makes, and it stops being true the moment there is a second worker. */
static char s_why[80];

const char *cap_https_why(void)
{
    return s_why;
}

/* ------------------------------------------------------- taking it apart */

/* Plain `unsigned` and not uint32_t, deliberately. uint32_t is `long unsigned
 * int` on riscv32-esp-elf and `unsigned int` on the 64-bit host, so a single
 * "%u" cannot be right for both - and the whole of this struct exists to be
 * printed. -Werror=format catches it on the target; nothing catches it on the
 * host, which is the direction that gets through review. */
typedef struct {
    esp_tls_last_error_t tls;      /* copied out of the event, if one came */
    bool                 got_tls;
    unsigned             heap_free;    /* at the moment before the connect */
    unsigned             heap_block;   /* ...and the largest run of it */
    cap_https_meta_t    *meta;         /* a conditional GET's, or NULL */
    cap_https_reply_t   *reply;        /* cap_https_request_stream()'s, or NULL */
    const cap_https_request_t *request;   /* its request, for the headers it asked for, or NULL */
    bool                 head;         /* HEAD: the answer has no body to read */
#ifdef CAP_HTTPS_KEEPS
    bool                 keep;         /* in: leave the connection open after a whole answer */
    bool                 reused;       /* in: the connection was open already, so it may have ended since */
    bool                 open;         /* out: it is open still */
    bool                 answered;     /* out: an answer's status line came */
    char                *piece;        /* in: the CAP_HTTPS_KEPT_PIECE bytes the body is read into, or NULL */
#endif
} diag_t;

/* Elapsed milliseconds since `t0`, from the monotonic clock and not the wall
 * clock. esp_timer_get_time() counts since boot and SNTP cannot step it;
 * gettimeofday() can, and does, on exactly the boards these records are for -
 * a panel that sets its clock mid-fetch would otherwise report a handshake
 * that took fifty-six years. */
static unsigned since(int64_t t0)
{
    return (unsigned) ((esp_timer_get_time() - t0) / 1000);
}

/* The answer's headers a caller asked for: ETag and Retry-After into `meta`, Content-Type into `reply`. */
static void on_header(diag_t *diagnostics, const char *key, const char *value)
{
    cap_https_meta_t *meta = diagnostics->meta;
    cap_https_reply_t *reply = diagnostics->reply;
    if (meta && !strcasecmp(key, "ETag") && strlen(value) < sizeof(meta->etag)) {
        strcpy(meta->etag, value);
    }
    if (meta && !strcasecmp(key, "Retry-After")) {
        meta->retry_after = cap_https_retry_after(value);
    }
    if (reply && !strcasecmp(key, "Content-Type") && strlen(value) < sizeof(reply->content_type)) {
        strcpy(reply->content_type, value);
    }
    https_answer_line(diagnostics->request, key, strlen(key), value, strlen(value));
}

/* esp_http_client hands HTTP_EVENT_ERROR the transport's esp-tls error handle
 * (esp_http_client.c dispatches esp_transport_get_error_handle(client->transport)
 * on every failure inside open()). It is the only route to the mbedTLS return
 * and the X.509 verify flags from outside the client, and it is a public
 * struct, so this copies it rather than holding a pointer into transport state
 * the cleanup is about to free. */
static esp_err_t on_http_event(esp_http_client_event_t *evt)
{
    diag_t *d = evt->user_data;
    if (evt->event_id == HTTP_EVENT_ERROR && d && evt->data) {
        d->tls = *(const esp_tls_last_error_t *) evt->data;
        d->got_tls = true;
    }
#ifdef CAP_HTTPS_KEEPS
    /* hazard: the parser tells no status line without a reason phrase ("200 "), so a header counts too */
    if (d && (evt->event_id == HTTP_EVENT_ON_STATUS_CODE || evt->event_id == HTTP_EVENT_ON_HEADER)) {
        d->answered = true;
    }
#endif
    if (evt->event_id == HTTP_EVENT_ON_HEADER && d) {
        on_header(d, evt->header_key, evt->header_value);
    }
    return ESP_OK;
}

/* The host out of a URL, for the probe. Not a URL parser and not trying to be:
 * scheme, then everything up to the first ':', '/' or end. */
static void host_of(const char *url, char *out, size_t cap, int *port)
{
    out[0] = '\0';
    *port = 0;
    if (!url) {
        return;
    }
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    size_t n = 0;
    while (p[n] && p[n] != '/' && p[n] != ':' && n + 1 < cap) {
        n++;
    }
    memcpy(out, p, n);
    out[n] = '\0';
    if (p[n] == ':') {
        *port = atoi(p + n + 1);
    } else {
        *port = strncmp(url, "https:", 6) == 0 ? 443 : 80;
    }
}

/* What an X.509 magnitude means, for the two that actually happen.
 *
 * 0x3000 is MBEDTLS_ERR_X509_FATAL_ERROR, and on a panel it does not mean what
 * its name suggests. It also does not mean "no trusted root", which is what
 * this line said until the two mechanisms behind it were read rather than
 * inferred - and both are worth writing down, because the panel prints this
 * sentence to somebody who is going to act on it.
 *
 * mbedtls rewrites the code on the way out. x509_crt.c, at the end of
 * mbedtls_x509_crt_verify_restartable_ca_cb():
 *
 *     if (ret == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
 *         ret = MBEDTLS_ERR_X509_FATAL_ERROR;
 *     }
 *
 * deliberately, so that a verify callback's refusal cannot be swallowed by the
 * SSL module under authmode optional. Every non-zero return from the callback
 * therefore arrives here as 0x3000, whatever the callback said.
 *
 * And the callback - esp_crt_bundle.c's esp_crt_verify_callback() - refuses
 * for three different reasons and reports them all the same way:
 *
 *   - the bundle is not attached at all (s_crt_bundle == NULL), which is a
 *     build or an init problem and not a trust one;
 *   - no certificate in the bundle matches the issuer of the chain the peer
 *     sent, which is the "no trusted root" this used to claim;
 *   - a root *was* matched and esp_crt_check_signature() failed - and that
 *     function discards its own mbedTLS return, so a public key that would not
 *     parse, an unsuitable key type, an unknown digest, and an allocation
 *     mbedTLS could not make all come back as the same refusal.
 *
 * The last one is why the no-heap test above cannot catch this path: the
 * allocation failure never reaches esp-tls to be recognised. A board short of
 * heap during the chain check reports a certificate problem, and it did not
 * have one.
 *
 * So the honest sentence is that the bundle would not vouch for the chain,
 * which is true of all three, and the panel does not get to say which. The
 * board already can: esp_crt_bundle logs the discriminator itself at INFO and
 * ERROR under the tag `esp-x509-crt-bundle` - "No certificates in bundle", "No
 * matching trusted root certificate found", "Certificate matched but signature
 * verification failed", and "PK parse/verify failed with error 0x..", which
 * carries the real mbedTLS code. Nothing needs a debug build to see them; a
 * console, or DEV-12's uplink for a board on a wall, is enough.
 *
 * Read from primary source at ESP-IDF v5.5.5-585-gfd0b33dfda0 / mbedtls
 * 3.6.7-14-g2b96dd8eeb, the image the labs run (LAB-12). The mbedTLS rewrite
 * has been there since 2017, and esp_crt_bundle returned 0x3000 directly
 * before it returned it indirectly, so this reading does not depend on which
 * side of that image the board is on. */
static const char *x509_why(unsigned mag)
{
    switch (mag) {
    case 0x3000: return "the bundle would not vouch for it";
    case 0x2700: return "it did not verify";
    case 0x2400: return "its dates are wrong";
    case 0x2480: return "its signature is bad";
    default:     return "x509";
    }
}

static const char *cert_flag(int flags)
{
    if (flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED) {
        return "cert not trusted";
    }
    if (flags & MBEDTLS_X509_BADCERT_EXPIRED) {
        return "cert expired";
    }
    if (flags & MBEDTLS_X509_BADCERT_FUTURE) {
        return "cert not yet valid";
    }
    if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH) {
        return "cert name mismatch";
    }
    return "cert refused";
}

/* One ESP_ERR_HTTP_CONNECT in, one distinguishable code out, and s_why filled
 * with the numbers behind it.
 *
 * The order is the order of the questions. Did the name resolve; if not,
 * nothing below matters. Could a plain socket reach the host at all - which is
 * the rung that says whether this capability works on this board, and it is
 * asked with cap_tcp_probe() rather than by opening a second client because
 * that is a TCP connect and nothing more, no TLS, no HTTP. Then, only if TCP
 * did complete, what happened above it: an allocation, a certificate, or time.
 */
static esp_err_t classify(esp_http_client_handle_t cli, const char *url,
                          esp_err_t err, unsigned ms, const diag_t *d)
{
    esp_err_t tls_err = d->got_tls ? d->tls.last_error : ESP_OK;
    int       tls_code = d->got_tls ? d->tls.esp_tls_error_code : 0;
    int       flags = d->got_tls ? d->tls.esp_tls_flags : 0;

    /* esp-tls captures the mbedTLS return *negated* - esp_tls_mbedtls.c:323
     * passes `-ret` to the tracker - so what arrives here is a positive
     * magnitude, not the negative constant the headers define. Comparing it
     * against MBEDTLS_ERR_SSL_ALLOC_FAILED as written matched nothing, which
     * meant the out-of-heap verdict could never fire and every allocation
     * failure would have been reported as a timeout: the exact confusion this
     * whole classification exists to end. Found by booting it. Normalised once,
     * here, and tolerant of the sign in case that ever changes. */
    unsigned mag = (unsigned) (tls_code < 0 ? -tls_code : tls_code);

    ESP_LOGW(TAG, "net open=fail ms=%u err=%s tls=0x%x code=0x%x flags=0x%x",
             ms, esp_err_to_name(err), (unsigned) tls_err, mag,
             (unsigned) flags);

    if (tls_err == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME) {
        snprintf(s_why, sizeof(s_why), "name did not resolve, %ums", ms);
        ESP_LOGW(TAG, "net verdict=no-name why=\"%s\"", s_why);
        return ESP_ERR_NOT_FOUND;
    }

    /* mbedTLS reports an allocation it could not make as its own return code,
     * and esp-tls has no distinct esp_err_t for it - so without this it
     * arrives as a plain handshake failure and looks exactly like a timeout.
     * The heap figures are the ones sampled before the connect, which is what
     * the handshake actually had to work with.
     *
     * Asked before the certificate, because X509_ALLOC_FAILED sits inside the
     * X.509 range the certificate test uses and is a memory problem, not a
     * trust one. */
    if (mag == (unsigned) -MBEDTLS_ERR_SSL_ALLOC_FAILED
        || mag == (unsigned) -MBEDTLS_ERR_X509_ALLOC_FAILED
        || tls_err == ESP_ERR_NO_MEM) {
        snprintf(s_why, sizeof(s_why), "no heap: %uk free, %uk block",
                 d->heap_free / 1024, d->heap_block / 1024);
        ESP_LOGW(TAG, "net verdict=no-heap why=\"%s\" free=%u blk=%u",
                 s_why, d->heap_free, d->heap_block);
        return ESP_ERR_NO_MEM;
    }

    /* A certificate verdict is definite: the handshake got far enough to see a
     * chain and the bundle would not vouch for it. Nothing below can be true at
     * the same time, so it is answered before the probe is worth paying for.
     *
     * Two ways to see it, and the second is the one that happens. esp-tls fills
     * esp_tls_flags only when the peer sent a chain *and*
     * mbedtls_ssl_get_verify_result() is non-zero; when the bundle's own verify
     * callback rejects the chain, the walker returns before that and the flags
     * stay zero. What is left is the mbedTLS code, and the whole X.509 range
     * means the certificate. Against a self-signed origin on a booted panel the
     * flags were 0x0 and the code was 0x3000, so a flags-only test - which is
     * what this was - would have called it "cannot reach the store". */
    if (flags != 0) {
        snprintf(s_why, sizeof(s_why), "%s (0x%x)", cert_flag(flags),
                 (unsigned) flags);
        ESP_LOGW(TAG, "net verdict=cert why=\"%s\" flags=0x%x", s_why,
                 (unsigned) flags);
        return ESP_ERR_NOT_ALLOWED;
    }
    if (mag >= (unsigned) -MBEDTLS_ERR_X509_FEATURE_UNAVAILABLE
        && mag <= (unsigned) -MBEDTLS_ERR_X509_FATAL_ERROR) {
        snprintf(s_why, sizeof(s_why), "%s (0x%x)", x509_why(mag), mag);
        /* The heap goes on this line too, and only on this one, because 0x3000
         * is the code an allocation failure inside the bundle's own signature
         * check comes back as - see x509_why(). Without the figures here, the
         * one record that could separate "short of memory" from "not trusted"
         * is the record that does not have them. */
        ESP_LOGW(TAG, "net verdict=cert why=\"%s\" code=0x%x free=%u blk=%u",
                 s_why, mag, d->heap_free, d->heap_block);
        return ESP_ERR_NOT_ALLOWED;
    }

    /* The rung that answers "has this ever worked here". A plain TCP connect
     * to the same host and port, through the same capability: if it completes,
     * this board can open a socket through cap_tcp and the defect is above it;
     * if it does not, nothing above TCP was ever going to run.
     *
     * Deliberately not reporting the probe's latency. cap_tcp_probe() times
     * itself with gettimeofday(), which SNTP steps out from under it - and
     * SNTP is running on exactly the boards this diagnostic is for. ok/failed
     * needs no clock. */
    char host[64];
    int  port = 0;
    host_of(url, host, sizeof(host), &port);

    char addr[20] = "";
    int64_t t = esp_timer_get_time();
    esp_err_t dns = host[0] ? cap_tcp_resolve(host, addr, sizeof(addr))
                            : ESP_ERR_INVALID_ARG;
    unsigned dns_ms = since(t);
    if (dns == ESP_OK) {
        ESP_LOGI(TAG, "net dns=ok addr=<Redact>%s</Redact> ms=%u", addr, dns_ms);
    } else {
        ESP_LOGW(TAG, "net dns=fail ms=%u err=%s", dns_ms, esp_err_to_name(dns));
        snprintf(s_why, sizeof(s_why), "name did not resolve, %ums", ms);
        ESP_LOGW(TAG, "net verdict=no-name why=\"%s\"", s_why);
        return ESP_ERR_NOT_FOUND;
    }

    t = esp_timer_get_time();
    bool tcp_ok = cap_tcp_probe(host, port, CAP_HTTPS_PROBE_MS) >= 0;
    unsigned tcp_ms = since(t);
    ESP_LOGW(TAG, "net tcp=%s ms=%u", tcp_ok ? "ok" : "fail", tcp_ms);

    if (!tcp_ok) {
        int e = esp_http_client_get_errno(cli);
        snprintf(s_why, sizeof(s_why), "no tcp to host, errno %d, %ums", e, ms);
        ESP_LOGW(TAG, "net verdict=no-tcp why=\"%s\"", s_why);
        return CAP_HTTPS_ERR_NO_CONNECTION;
    }

    /* TCP completes and the request did not, so the handshake is where it
     * died. Time is the discriminator left: a connect that used its whole
     * budget ran out of it, and one that failed in a fraction of it was
     * refused by the peer. */
    if (tls_err == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT
        || ms + 250 >= (unsigned) timeout_for(url)) {
        snprintf(s_why, sizeof(s_why), "tcp ok, TLS timed out at %ums, %uk block",
                 ms, d->heap_block / 1024);
        ESP_LOGW(TAG, "net verdict=tls-timeout why=\"%s\"", s_why);
        return ESP_ERR_TIMEOUT;
    }

    snprintf(s_why, sizeof(s_why), "tcp ok, TLS failed 0x%x in %ums, %uk block",
             mag, ms, d->heap_block / 1024);
    ESP_LOGW(TAG, "net verdict=tls-failed why=\"%s\"", s_why);
    return err;
}

/* ------------------------------------------------------------ the request */

static int client_read(void *client, char *into, int room)
{
    return esp_http_client_read(client, into, room);
}

static bool client_complete(void *client)
{
    return esp_http_client_is_complete_data_received(client);
}

/* The server took the request and sent no whole header: no answer, never one with status -1 or an empty body. @req PLG-187 */
static esp_err_t unanswered(esp_http_client_handle_t cli, int64_t began)
{
    esp_http_client_close(cli);
    snprintf(s_why, sizeof(s_why), "no answer after %u ms", since(began));
    return ESP_FAIL;
}

/* The connection opened, the body sent and the answer's headers read; any other end has closed it and said why. */
static esp_err_t answer_begin(esp_http_client_handle_t cli, const char *url, const void *body, int body_bytes, int64_t began,
                              diag_t *d, int *status, int64_t *length)
{
    char host[64];
    int  port = 0;
    host_of(url, host, sizeof(host), &port);
    ESP_LOGI(TAG, "net req host=<Redact>%s</Redact> port=%d tls=%d to=%d",
             host, port, timeout_for(url) == CAP_HTTPS_TLS_TIMEOUT_MS,
             timeout_for(url));

    /* Sampled here and not inside the handshake, because here is the last
     * moment anything in this tree can see. esp_http_client_open() resolves,
     * connects and completes the TLS handshake without returning, and the
     * allocation mbedTLS cannot make happens in the middle of that. */
    d->heap_free  = (unsigned) heap_caps_get_free_size(MALLOC_CAP_8BIT);
    d->heap_block = (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    ESP_LOGI(TAG, "net open=begin heap=%u blk=%u", d->heap_free, d->heap_block);

    esp_err_t opened = esp_http_client_open(cli, body_bytes);
#ifdef CAP_HTTPS_KEEPS
    if (opened != ESP_OK && d->reused) {   /* it ended while unused: the caller opens another, nothing to take apart */
        return unanswered(cli, began);
    }
#endif
    if (opened != ESP_OK) {
        return classify(cli, url, opened, since(began), d);
    }
    ESP_LOGI(TAG, "net open=ok ms=%u", since(began));
    if (body_bytes > 0 && esp_http_client_write(cli, body, body_bytes) != body_bytes) {
        esp_http_client_close(cli);
        snprintf(s_why, sizeof(s_why), "the request body was not sent");
        ESP_LOGW(TAG, "net done=body-unsent ms=%u", since(began));
        return ESP_FAIL;
    }
    *length = esp_http_client_fetch_headers(cli);
    *status = esp_http_client_get_status_code(cli);
    ESP_LOGI(TAG, "net http=%d len=%lld ms=%u", *status, (long long) *length, since(began));
    return *length < 0 ? unanswered(cli, began) : ESP_OK;
}

static esp_err_t run(esp_http_client_handle_t cli, const char *url,
                     const char *body, char *buf, size_t cap, size_t *out_len,
                     diag_t *d)
{
    /* open()/write(), not perform(): perform() would need the response to
     * fit before it is known how large it is. But open() is the low-level
     * path, and on it the post field is not sent for us - the body has to be
     * written by hand after the headers. Before this was done every POST
     * from this capability went out with Content-Length: 0, and the Sonos
     * mock, which reads the action from the SOAPACTION header and the
     * arguments from the body, answered every Get* correctly and every Set*
     * with the arguments missing. The fixture-driven remote is what found
     * it; nothing before it had ever needed a POST body to arrive. */
    int blen = body ? (int) strlen(body) : 0;

    int64_t t0 = esp_timer_get_time(), len = 0;
    int status = 0;
    esp_err_t err = answer_begin(cli, url, body, blen, t0, d, &status, &len);
    if (err != ESP_OK) {
        return err;
    }
    if (len >= (int64_t) cap) {
        esp_http_client_close(cli);
        snprintf(s_why, sizeof(s_why), "the answer is %lld bytes, the buffer %u", (long long) len, (unsigned) cap);
        ESP_LOGW(TAG, "net done=too-large bytes=%lld ms=%u", (long long) len, since(t0));
        return ESP_ERR_INVALID_SIZE;
    }
    whole_body_source_t source = { client_read, client_complete, cli };
    size_t got = 0;
    esp_err_t whole = whole_body_read(&source, buf, cap, &got);
    int socket_error = esp_http_client_get_errno(cli);
    esp_http_client_close(cli);
    if (whole == ESP_ERR_INVALID_SIZE) {
        snprintf(s_why, sizeof(s_why), "the answer is over %u bytes, no length declared", (unsigned) (cap - 1));
        ESP_LOGW(TAG, "net done=too-large bytes=%u ms=%u", (unsigned) got, since(t0));
        return whole;
    }
    if (whole != ESP_OK) {
        snprintf(s_why, sizeof(s_why), "the answer stopped part way, %u bytes in, errno %d", (unsigned) got, socket_error);
        ESP_LOGW(TAG, "net done=incomplete bytes=%u ms=%u", (unsigned) got, since(t0));
        return ESP_FAIL;
    }
    if (out_len) {
        *out_len = got;
    }
    ESP_LOGI(TAG, "net done=ok bytes=%u ms=%u", (unsigned) got, since(t0));
    return ESP_OK;
}

/* @req PLG-58, issue #456. run_stream() is not a branch of run(): they share answer_begin() and read the body differently. */
#define CAP_HTTPS_STREAM_CHUNK 512
/* A kept connection reads pictures: each read asks lwIP's select() first, which costs more than the 512 bytes it brings. */
#define CAP_HTTPS_KEPT_PIECE 4096
#define CAP_HTTPS_KEPT_BUFFER 2048   /* the client's own, which goes to internal RAM */

/* A conditional GET's status and length into its meta; false when the body is not the sink's. */
static bool meta_wants_body(esp_http_client_handle_t cli, diag_t *d, int status, int64_t len)
{
    if (d->reply) {
        d->reply->status = status;
        d->reply->length = esp_http_client_is_chunked_response(cli) ? -1 : len;
        return true;   /* a request's body is the sink's whatever its status */
    }
    if (!d->meta) {
        return true;
    }
    d->meta->status = status;
    d->meta->length = esp_http_client_is_chunked_response(cli) ? -1 : len;
    return status >= 200 && status <= 299;
}

/* The answer is over: a connection to keep stays open when all of the answer was read and the server lets it. */
static void answer_end(esp_http_client_handle_t cli, diag_t *d, bool read_whole)
{
#ifdef CAP_HTTPS_KEEPS
    d->open = d->keep && read_whole && esp_http_client_is_complete_data_received(cli) && esp_http_client_is_persistent_connection(cli);
    if (d->open) {
        return;
    }
#else
    (void) d, (void) read_whole;
#endif
    esp_http_client_close(cli);
}

static esp_err_t run_stream(esp_http_client_handle_t cli, const char *url,
                            const void *body, size_t body_length, cap_https_sink_t sink, void *sink_context,
                            diag_t *d)
{
    int body_bytes = body ? (int) body_length : 0;

    int64_t t0 = esp_timer_get_time(), len = 0;
    int status = 0;
    esp_err_t begun = answer_begin(cli, url, body, body_bytes, t0, d, &status, &len);
    if (begun != ESP_OK) {
        return begun;
    }
    char small[CAP_HTTPS_STREAM_CHUNK], *chunk = small;
    int chunk_size = sizeof(small);
#ifdef CAP_HTTPS_KEEPS
    if (d->piece) {
        chunk = d->piece;
        chunk_size = CAP_HTTPS_KEPT_PIECE;
    }
#endif
    if (!meta_wants_body(cli, d, status, len) || d->head) {
        answer_end(cli, d, status == 304);   /* hazard: an error's words, unread in the client, would begin the next answer */
        ESP_LOGI(TAG, "net done=status-%d ms=%u", status, since(t0));
        return ESP_OK;
    }

    /* No size refusal here - that is the whole point of this entry point.
     * `len` is read only for the log line above; a reply with no
     * Content-Length answers 0 for it (fake_cap_https.c's own header comment
     * notes this is the one thing the double cannot model), and this path
     * does not care either way, because it never needs the total up front.
     * Read a fixed,
     * small piece at a time - esp_http_client_read()'s own contract, the
     * same primitive esp_http_client_read_response() loops over internally
     * - and hand each to the sink as it arrives, regardless of what the
     * far end claimed its total would be. */
    size_t total = 0;
    bool stopped_by_sink = false;
    for (;;) {
        int got = esp_http_client_read(cli, chunk, chunk_size);
        if (got < 0) {
            esp_http_client_close(cli);
            snprintf(s_why, sizeof(s_why), "the answer stopped part way, errno %d",
                     esp_http_client_get_errno(cli));
            ESP_LOGW(TAG, "net done=truncated ms=%u", since(t0));
            return ESP_FAIL;
        }
        if (got == 0) {
            break;
        }
        total += (size_t) got;
        if (!sink(chunk, (size_t) got, sink_context)) {
            stopped_by_sink = true;
            break;
        }
    }
    /* got == 0 is "no more bytes", not "the body ended" - a peer that closes
     * cleanly mid-response leaves this loop with no error ever raised, which
     * is issue #488. Asked before close(), and skipped when the sink is the
     * one that stopped, because then a short read is what was asked for.
     * (esp_http_client answers this off chunk framing or Content-Length; a
     * body framed by connection close is identity-until-EOF, which its FIN
     * path completes explicitly, so that shape is not refused here.) */
    bool whole = stopped_by_sink || esp_http_client_is_complete_data_received(cli);
    answer_end(cli, d, !stopped_by_sink);
    if (!whole) {
        snprintf(s_why, sizeof(s_why),
                 "the answer stopped part way, %u bytes in", (unsigned) total);
        ESP_LOGW(TAG, "net done=incomplete bytes=%u ms=%u",
                 (unsigned) total, since(t0));
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "net done=%s bytes=%u ms=%u",
             stopped_by_sink ? "stopped-by-sink" : "ok",
             (unsigned) total, since(t0));
    /* A sink stopping itself is not a failure - see cap_https.h's own note
     * on cap_https_sink_t. */
    return ESP_OK;
}

/* The gate, and what it now says.
 *
 * cap_tcp_up() used to be consulted for a yes/no and its answer thrown away -
 * every refusal became ESP_FAIL, which a caller could not tell from a failed
 * read. It is a different situation from every other failure in this file: on
 * a panel that has not associated yet there is nothing wrong, the answer is
 * "not yet", and it is the only one of these worth waiting through. So it is
 * passed on rather than flattened. */
static esp_err_t gate(const char *url)
{
    s_why[0] = '\0';
    esp_err_t err = cap_tcp_up();
    if (err == ESP_ERR_INVALID_STATE) {
        snprintf(s_why, sizeof(s_why), "no interface holds an address");
        ESP_LOGW(TAG, "net verdict=no-link why=\"%s\"", s_why);
    } else if (err != ESP_OK) {
        snprintf(s_why, sizeof(s_why), "the IP stack would not start (%s)",
                 esp_err_to_name(err));
        ESP_LOGW(TAG, "net verdict=no-stack why=\"%s\"", s_why);
    } else {
        struct http_parser_url parts;   /* read as the client will read it */
        if (!url || http_parser_parse_url(url, strlen(url), 0, &parts)) {
            snprintf(s_why, sizeof(s_why), "the link cannot be read");
            ESP_LOGW(TAG, "net verdict=bad-link why=\"%s\"", s_why);
            err = ESP_ERR_INVALID_ARG;
        }
    }
    return err;
}

/* A client for `url` whose answer goes to `d`; no memory and a refused link are said in s_why. Inlined: most images link one of its callers. */
static inline __attribute__((always_inline)) esp_err_t start(const char *url, esp_http_client_method_t method, diag_t *d, esp_http_client_handle_t *cli)
{
    esp_err_t err = gate(url);
    if (err != ESP_OK) {
        return err;
    }
    esp_http_client_config_t cfg = {
        .url = url,
        .method = method,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = timeout_for(url),
        .event_handler = on_http_event,
        .user_data = d,
    };
    *cli = esp_http_client_init(&cfg);
    if (!*cli) {
        snprintf(s_why, sizeof(s_why), "no memory for a client");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t cap_https_get(const char *url, char *buf, size_t cap, size_t *out_len)
{
    diag_t d = {0};
    esp_http_client_handle_t cli;
    esp_err_t err = start(url, HTTP_METHOD_GET, &d, &cli);
    if (err != ESP_OK) {
        return err;
    }
    err = run(cli, url, NULL, buf, cap, out_len, &d);
    esp_http_client_cleanup(cli);
    return err;
}

/* One header, split on the first colon. A general header API is the kind
 * of surface that never shrinks again. Shared by every POST entry point
 * (whole-buffer and streaming) rather than pasted at each - the parsing
 * itself carries no run()/run_stream() risk asymmetry to justify a copy. */
static void apply_extra_header(esp_http_client_handle_t cli, const char *extra_header)
{
    if (!extra_header) {
        return;
    }
    const char *colon = strchr(extra_header, ':');
    if (!colon) {
        return;
    }
    char key[48];
    size_t n = (size_t) (colon - extra_header);
    if (n < sizeof(key)) {
        memcpy(key, extra_header, n);
        key[n] = '\0';
        esp_http_client_set_header(cli, key, colon + 1);
    }
}

static __attribute__((noinline)) esp_err_t start_post(const char *url, const char *content_type, const char *extra_header, diag_t *d,
                            esp_http_client_handle_t *cli)
{
    esp_err_t err = start(url, HTTP_METHOD_POST, d, cli);
    if (err == ESP_OK) {
        esp_http_client_set_header(*cli, "Content-Type", content_type);
        apply_extra_header(*cli, extra_header);
    }
    return err;
}

esp_err_t cap_https_post(const char *url, const char *content_type,
                         const char *extra_header, const char *body,
                         char *buf, size_t cap, size_t *out_len)
{
    diag_t d = {0};
    esp_http_client_handle_t cli;
    esp_err_t err = start_post(url, content_type, extra_header, &d, &cli);
    if (err != ESP_OK) {
        return err;
    }
    err = run(cli, url, body, buf, cap, out_len, &d);
    esp_http_client_cleanup(cli);
    return err;
}

esp_err_t cap_https_get_stream(const char *url, cap_https_sink_t sink, void *ctx)
{
    return cap_https_get_stream_meta(url, NULL, sink, ctx);
}

/* `url` with its host replaced by `address` (malloc'd), its host into `name`
 * and host[:port] into `authority`; NULL unless the authority is exactly
 * [userinfo@]host[:digits], so the client cannot parse a different host out of
 * the result than the one replaced. */
static char *pin_url(const char *url, const char *address, char name[64],
                     char authority[72])
{
    const char *host = strstr(url, "://");
    if (!host) {
        return NULL;
    }
    host += 3;
    size_t span = strcspn(host, "/?#");
    const char *at = memchr(host, '@', span);
    if (at) {
        span -= (size_t) (at + 1 - host);
        host = at + 1;
    }
    size_t host_length = strcspn(host, ":/?#");
    size_t port_length = span - host_length;
    if (memchr(host, '@', span) || host[0] == '[' || host_length == 0
        || host_length >= 64 || span >= 72
        || (port_length && strspn(host + host_length + 1, "0123456789") != port_length - 1)) {
        return NULL;
    }
    memcpy(name, host, host_length);
    name[host_length] = '\0';
    memcpy(authority, host, span);
    authority[span] = '\0';
    size_t head = (size_t) (host - url), tail = strlen(host + host_length);
    size_t size = head + strlen(address) + tail + 1;
    char *pinned = malloc(size);
    if (pinned) {
        snprintf(pinned, size, "%.*s%s%s", (int) head, url, address, host + host_length);
    }
    return pinned;
}

/* A connection to one origin. The client points at `name` for as long as it lives. */
struct cap_https_kept {
    esp_http_client_handle_t client;
    char name[64];      /* SNI and the certificate's name, where `address` is one */
#ifdef CAP_HTTPS_KEEPS
    char address[16];   /* the checked address it is open to, or "" */
    char *piece;        /* CAP_HTTPS_KEPT_PIECE bytes in PSRAM, or NULL; not in here: this is on the 8 KB worker stack too */
    char origin[88];    /* scheme://host[:port]; "" for a url that is not kept: its user and password stay with the client */
#endif
};

#ifdef CAP_HTTPS_KEEPS
bool cap_https_kept_for(const cap_https_kept_t *kept, const char *url)
{
    size_t length = kept ? strlen(kept->origin) : 0;
    return length && !strncmp(url, kept->origin, length) && strchr("/?#", url[length]);   /* or the url's end */
}

void cap_https_kept_close(cap_https_kept_t **kept)
{
    if (*kept) {
        esp_http_client_cleanup((*kept)->client);
        free((*kept)->piece);
        free(*kept);
        *kept = NULL;
    }
}

static void keep_for(cap_https_kept_t *link, const char *url, const char *address)
{
    const char *host = strstr(url, "://");
    size_t length = host ? (size_t) (host + 3 - url) + strcspn(host + 3, "/?#") : 0;
    if (length < sizeof(link->origin) && !memchr(url, '@', length)) {
        memcpy(link->origin, url, length);   /* the rest is zeroed */
    }
    if (address) {
        snprintf(link->address, sizeof(link->address), "%s", address);
    }
}

/* A kept connection that ended while unused says so at once; a server that takes this long is not one. */
#define CAP_HTTPS_STALE_MS 2000
#endif

/* `link`'s client for `url` (pinned already), new or the open one, with this request's headers; NULL, why said, without memory. */
static esp_http_client_handle_t link_client(cap_https_kept_t *link, const char *url, const char *authority,
                                            const char *if_none_match, diag_t *diagnostics)
{
    if (link->client) {
        esp_http_client_set_user_data(link->client, diagnostics);
        if (esp_http_client_set_url(link->client, url) != ESP_OK) {
            snprintf(s_why, sizeof(s_why), "no memory for the url");
            return NULL;
        }
        if (!if_none_match) {
            esp_http_client_delete_header(link->client, "If-None-Match");
        }
    } else {
        esp_http_client_config_t cfg = {
            .url = url,
            .common_name = authority ? link->name : NULL,   /* SNI and the certificate's name */
            .crt_bundle_attach = esp_crt_bundle_attach,
            .timeout_ms = timeout_for(url),
            .event_handler = on_http_event,
            .user_data = diagnostics,
#ifdef CAP_HTTPS_KEEPS
            .buffer_size = diagnostics->piece ? CAP_HTTPS_KEPT_BUFFER : 0,   /* 0: the client's own 512 */
#endif
        };
        link->client = esp_http_client_init(&cfg);
        if (!link->client) {
            snprintf(s_why, sizeof(s_why), "no memory for a client");
            return NULL;
        }
        if (authority) {
            esp_http_client_set_header(link->client, "Host", authority);
        }
    }
    if (if_none_match) {
        esp_http_client_set_header(link->client, "If-None-Match", if_none_match);
    }
    return link->client;
}

/* One conditional GET over `link`, which keeps its client; `address` pins the host (SEC-23). */
static esp_err_t link_get(cap_https_kept_t *link, const char *url, const char *address, cap_https_meta_t *meta,
                          cap_https_sink_t sink, void *ctx, diag_t *diagnostics)
{
    char authority[72];
    char *pinned = address ? pin_url(url, address, link->name, authority) : NULL;
    if (address && !pinned) {
        snprintf(s_why, sizeof(s_why), "no host to connect by address");
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = gate(pinned ? pinned : url);   /* the link as the client gets it */
    if (err != ESP_OK) {
        free(pinned);
        esp_http_client_cleanup(link->client);   /* refused is not worth a second try */
        link->client = NULL;
        return err;
    }
    err = ESP_ERR_NO_MEM;
    esp_http_client_handle_t cli = link_client(link, pinned ? pinned : url, pinned ? authority : NULL,
                                               meta ? meta->if_none_match : NULL, diagnostics);
    if (cli) {
        if (pinned) {
            ESP_LOGI(TAG, "net pin name=<Redact>%s</Redact> addr=<Redact>%s</Redact>", link->name, address);
        }
        err = run_stream(cli, pinned ? pinned : url, NULL, 0, sink, ctx, diagnostics);
    }
    free(pinned);
    return err;
}

#ifdef CAP_HTTPS_KEEPS
/* link_get() over the connection in `*meta->kept`, or a new one left there. One that ended while unused is opened once more,
 * to the same address, before the caller hears of it. @req PLG-194 */
static esp_err_t kept_get(const char *url, cap_https_meta_t *meta, cap_https_sink_t sink, void *ctx)
{
    bool reused = cap_https_kept_for(*meta->kept, url);
    if (!reused) {
        cap_https_kept_close(meta->kept);
        *meta->kept = calloc(1, sizeof(**meta->kept));
        if (!*meta->kept) {
            snprintf(s_why, sizeof(s_why), "no memory for a client");
            return ESP_ERR_NO_MEM;
        }
        keep_for(*meta->kept, url, meta->address);
        (*meta->kept)->piece = heap_caps_malloc(CAP_HTTPS_KEPT_PIECE, MALLOC_CAP_SPIRAM);
    }
    cap_https_kept_t *link = *meta->kept;
    const char *address = link->address[0] ? link->address : NULL;
    diag_t diagnostics = {.meta = meta, .keep = link->origin[0], .reused = reused, .piece = link->piece};
    int64_t began = esp_timer_get_time();
    esp_err_t err = link_get(link, url, address, meta, sink, ctx, &diagnostics);
    if (err != ESP_OK && reused && !diagnostics.answered && !meta->status && link->client && since(began) < CAP_HTTPS_STALE_MS) {
        ESP_LOGI(TAG, "net again ms=%u", since(began));
        esp_http_client_cleanup(link->client);   /* with what its parser holds of a status line */
        link->client = NULL;
        diagnostics = (diag_t) {.meta = meta, .keep = true, .piece = link->piece};
        err = link_get(link, url, address, meta, sink, ctx, &diagnostics);
    }
    if (diagnostics.open) {
        esp_http_client_set_user_data(link->client, NULL);   /* it was this call's */
    } else {
        cap_https_kept_close(meta->kept);
    }
    return err;
}
#endif

esp_err_t cap_https_get_stream_meta(const char *url, cap_https_meta_t *meta,
                                    cap_https_sink_t sink, void *ctx)
{
    if (meta) {
        meta->status = 0;
        meta->length = -1;
        meta->etag[0] = '\0';
        meta->retry_after = -1;
    }
#ifdef CAP_HTTPS_KEEPS
    if (meta && meta->kept) {
        return kept_get(url, meta, sink, ctx);
    }
#endif
    diag_t d = {.meta = meta};
    cap_https_kept_t link = {0};
    esp_err_t err = link_get(&link, url, meta ? meta->address : NULL, meta, sink, ctx, &d);
    esp_http_client_cleanup(link.client);
    return err;
}

esp_err_t cap_https_post_stream(const char *url, const char *content_type,
                                const char *extra_header, const char *body,
                                cap_https_sink_t sink, void *ctx)
{
    diag_t d = {0};
    esp_http_client_handle_t cli;
    esp_err_t err = start_post(url, content_type, extra_header, &d, &cli);
    if (err != ESP_OK) {
        return err;
    }
    err = run_stream(cli, url, body, body ? strlen(body) : 0, sink, ctx, &d);
    esp_http_client_cleanup(cli);
    return err;
}

/* ------------------------------------------------- any method, any header */

static bool token_ok(const char *name)
{
    if (!name || !*name) {
        return false;
    }
    for (const char *character = name; *character; character++) {
        if (!((*character >= '0' && *character <= '9') || (*character >= 'A' && *character <= 'Z') || (*character >= 'a' && *character <= 'z') || strchr("!#$%&'*+-.^_`|~", *character))) {
            return false;
        }
    }
    return true;
}

static const char *const CLIENT_OWNED[] = { "Host", "Content-Length", "Transfer-Encoding", "Connection" };

/* ESP_OK, or ESP_ERR_INVALID_ARG with s_why naming what is wrong with the request. */
static esp_err_t request_ok(const cap_https_request_t *request, esp_http_client_method_t *method)
{
    static const struct { const char *name; esp_http_client_method_t method; bool body; } METHODS[] = {
        { "GET", HTTP_METHOD_GET, false }, { "POST", HTTP_METHOD_POST, true }, { "PUT", HTTP_METHOD_PUT, true },
        { "DELETE", HTTP_METHOD_DELETE, true }, { "HEAD", HTTP_METHOD_HEAD, false },
    };
    s_why[0] = '\0';
    if (!request || !request->url || !request->method) {
        snprintf(s_why, sizeof(s_why), "no method or url");
        return ESP_ERR_INVALID_ARG;
    }
    bool body_allowed = false, known = false;
    for (size_t row = 0; row < sizeof(METHODS) / sizeof(METHODS[0]); row++) {
        if (!strcmp(request->method, METHODS[row].name)) {
            *method = METHODS[row].method;
            body_allowed = METHODS[row].body;
            known = true;
        }
    }
    if (!known) {
        snprintf(s_why, sizeof(s_why), "method is not GET, POST, PUT, DELETE or HEAD");
        return ESP_ERR_INVALID_ARG;
    }
    if (request->body_length && (!request->body || !body_allowed)) {
        snprintf(s_why, sizeof(s_why), "%s carries no body", request->method);
        return ESP_ERR_INVALID_ARG;
    }
    if (request->header_count > CAP_HTTPS_REQUEST_HEADERS_MAX || (request->header_count && !request->headers)) {
        snprintf(s_why, sizeof(s_why), "more than %d headers", CAP_HTTPS_REQUEST_HEADERS_MAX);
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t row = 0; row < request->header_count; row++) {
        const cap_https_header_t *header = &request->headers[row];
        if (!token_ok(header->name) || !header->value || strpbrk(header->value, "\r\n")) {
            snprintf(s_why, sizeof(s_why), "header %u is not a name and a one-line value", (unsigned) row + 1);
            return ESP_ERR_INVALID_ARG;
        }
        for (size_t owned = 0; owned < sizeof(CLIENT_OWNED) / sizeof(CLIENT_OWNED[0]); owned++) {
            if (!strcasecmp(header->name, CLIENT_OWNED[owned])) {
                snprintf(s_why, sizeof(s_why), "%s is set by the client", CLIENT_OWNED[owned]);
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
    return ESP_OK;
}

/* A client for `request`, its headers set; NULL, why said, with no memory for one. */
static esp_http_client_handle_t client_for(const cap_https_request_t *request, esp_http_client_method_t method,
                                           diag_t *diagnostics)
{
    esp_http_client_config_t config = {
        .url = request->url,
        .method = method,
        .disable_auto_redirect = true,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = timeout_for(request->url),
        .event_handler = on_http_event,
        .user_data = diagnostics,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&config);
    if (!cli) {
        snprintf(s_why, sizeof(s_why), "no memory for a client");
        return NULL;
    }
    for (size_t row = 0; row < request->header_count; row++) {
        esp_http_client_set_header(cli, request->headers[row].name, request->headers[row].value);
    }
    return cli;
}

esp_err_t cap_https_request_stream(const cap_https_request_t *request, cap_https_reply_t *reply,
                                   cap_https_sink_t sink, void *sink_context)
{
    esp_http_client_method_t method = HTTP_METHOD_GET;
    https_answer_none(request, reply);
    esp_err_t result = request_ok(request, &method);
    if (result != ESP_OK) {
        return result;
    }
    result = gate(request->url);
    if (result != ESP_OK) {
        return result;
    }
    diag_t diagnostics = { .reply = reply, .request = request, .head = method == HTTP_METHOD_HEAD };
    esp_http_client_handle_t cli = client_for(request, method, &diagnostics);
    if (!cli) {
        return ESP_ERR_NO_MEM;
    }
    result = run_stream(cli, request->url, request->body, request->body_length, sink, sink_context, &diagnostics);
    esp_http_client_cleanup(cli);
    return result;
}
#if PANEL_DEV_PYTHON

/* ------------------------------------------- a body pulled from a source
 * @req DEV-49. The dev Python session's streamed upload (lumilang.http.request(body=<obj with .read>)): chunked
 * transfer coding, a piece at a time, so a multi-megabyte body never sits in RAM. Compiled only into a
 * PANEL_DEV_PYTHON image. esp_http_client_open() with a negative length sends `Transfer-Encoding: chunked` and
 * leaves the framing to the writer (run on QEMU esp32s3 by panel/test/qemu_dev_python.py, not yet on glass). */
static bool write_all(esp_http_client_handle_t cli, const char *data, int length)
{
    while (length > 0) {
        int wrote = esp_http_client_write(cli, data, length);
        if (wrote <= 0) {
            return false;
        }
        data += wrote;
        length -= wrote;
    }
    return true;
}

/* The body from `source` as chunked transfer coding, to its zero-length end; false when the source or a write failed.
 * `sent` is the body bytes written. */
static bool stream_body(esp_http_client_handle_t cli, cap_https_source_t source, void *source_context, size_t *sent)
{
    char piece[CAP_HTTPS_STREAM_CHUNK];
    for (;;) {
        long got = source(piece, sizeof(piece), source_context);
        if (got < 0) {
            return false;
        }
        char head[12];
        int head_length = snprintf(head, sizeof(head), "%lx\r\n", (unsigned long) got);
        if (!write_all(cli, head, head_length) || (got && !write_all(cli, piece, (int) got)) || !write_all(cli, "\r\n", 2)) {
            return false;
        }
        *sent += (size_t) got;
        if (got == 0) {
            return true;
        }
    }
}

/* The answer's body into `sink`, as cap_https_request_stream reads it; ESP_FAIL (why said) when it stopped part way. */
static esp_err_t sink_answer(esp_http_client_handle_t cli, cap_https_sink_t sink, void *sink_context)
{
    char chunk[CAP_HTTPS_STREAM_CHUNK];
    for (;;) {
        int got = esp_http_client_read(cli, chunk, sizeof(chunk));
        if (got < 0) {
            snprintf(s_why, sizeof(s_why), "the answer stopped part way, errno %d", esp_http_client_get_errno(cli));
            return ESP_FAIL;
        }
        if (got == 0) {
            break;
        }
        if (!sink(chunk, (size_t) got, sink_context)) {
            return ESP_OK;   /* the sink stopped it: not a failure */
        }
    }
    if (!esp_http_client_is_complete_data_received(cli)) {
        snprintf(s_why, sizeof(s_why), "the answer stopped part way");
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* A streamed request's method, and that it is let out at all; why said otherwise. */
static esp_err_t stream_from_ok(const cap_https_request_t *request, cap_https_source_t source, esp_http_client_method_t *method)
{
    esp_err_t result = request_ok(request, method);
    if (result != ESP_OK) {
        return result;
    }
    if (!source || request->body || (*method != HTTP_METHOD_POST && *method != HTTP_METHOD_PUT && *method != HTTP_METHOD_DELETE)) {
        snprintf(s_why, sizeof(s_why), "a streamed body is POST, PUT or DELETE, and the only body");
        return ESP_ERR_INVALID_ARG;
    }
    return gate(request->url);
}

esp_err_t cap_https_request_stream_from(const cap_https_request_t *request, cap_https_source_t source,
                                        void *source_context, cap_https_reply_t *reply,
                                        cap_https_sink_t sink, void *sink_context)
{
    https_answer_none(request, reply);
    esp_http_client_method_t method = HTTP_METHOD_GET;
    esp_err_t result = stream_from_ok(request, source, &method);
    if (result != ESP_OK) {
        return result;
    }
    diag_t diagnostics = { .reply = reply, .request = request };
    esp_http_client_handle_t cli = client_for(request, method, &diagnostics);
    if (!cli) {
        return ESP_ERR_NO_MEM;
    }
    int64_t began = esp_timer_get_time();
    esp_err_t opened = esp_http_client_open(cli, -1);
    if (opened != ESP_OK) {
        result = classify(cli, request->url, opened, since(began), &diagnostics);
        esp_http_client_cleanup(cli);
        return result;
    }
    size_t sent = 0;
    if (!stream_body(cli, source, source_context, &sent)) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        snprintf(s_why, sizeof(s_why), "the streamed body stopped after %u bytes", (unsigned) sent);
        return ESP_FAIL;
    }
    int64_t length = esp_http_client_fetch_headers(cli);
    int status = esp_http_client_get_status_code(cli);
    ESP_LOGI(TAG, "net http=%d len=%lld up=%u ms=%u", status, (long long) length, (unsigned) sent, since(began));
    if (length < 0) {
        result = unanswered(cli, began);
    } else {
        result = meta_wants_body(cli, &diagnostics, status, length) ? sink_answer(cli, sink, sink_context) : ESP_OK;
    }
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    return result;
}
#endif
