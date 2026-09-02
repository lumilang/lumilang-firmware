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
/* @req PLG-3 */
#include "cap_https.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_tcp.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_tls.h"
#include "mbedtls/x509.h"

static const char *TAG = "cap.https";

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
#define CAP_HTTPS_TIMEOUT_MS  12000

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
} diag_t;

/* esp_http_client hands HTTP_EVENT_ERROR the transport's esp-tls error handle
 * (esp_http_client.c dispatches esp_transport_get_error_handle(client->transport)
 * on every failure inside open()). It is the only route to the mbedTLS return
 * and the X.509 verify flags from outside the client, and it is a public
 * struct, so this copies it rather than holding a pointer into transport state
 * the cleanup is about to free. */
static esp_err_t on_http_event(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ERROR && evt->user_data && evt->data) {
        diag_t *d = evt->user_data;
        d->tls = *(const esp_tls_last_error_t *) evt->data;
        d->got_tls = true;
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

    if (tls_err == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME) {
        snprintf(s_why, sizeof(s_why), "name did not resolve, %ums", ms);
        return ESP_ERR_NOT_FOUND;
    }

    /* A certificate verdict is definite: the handshake got far enough to see a
     * chain and the bundle would not vouch for it. Nothing below can be true
     * at the same time, so it is answered before the probe is worth paying
     * for. */
    if (flags != 0) {
        snprintf(s_why, sizeof(s_why), "%s (0x%x)", cert_flag(flags),
                 (unsigned) flags);
        return ESP_ERR_NOT_ALLOWED;
    }

    /* mbedTLS reports an allocation it could not make as its own return code,
     * and esp-tls has no distinct esp_err_t for it - so without this it
     * arrives as a plain handshake failure and looks exactly like a timeout.
     * The heap figures are the ones sampled before the connect, which is what
     * the handshake actually had to work with. */
    if (tls_code == MBEDTLS_ERR_SSL_ALLOC_FAILED
        || tls_code == MBEDTLS_ERR_X509_ALLOC_FAILED
        || tls_err == ESP_ERR_NO_MEM) {
        snprintf(s_why, sizeof(s_why), "no heap: %uk free, %uk block",
                 d->heap_free / 1024, d->heap_block / 1024);
        return ESP_ERR_NO_MEM;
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
    bool tcp_ok = host[0] && cap_tcp_probe(host, port, CAP_HTTPS_PROBE_MS) >= 0;

    if (!tcp_ok) {
        int e = esp_http_client_get_errno(cli);
        snprintf(s_why, sizeof(s_why), "no tcp to host, errno %d, %ums", e, ms);
        return CAP_HTTPS_ERR_NO_CONNECTION;
    }

    /* TCP completes and the request did not, so the handshake is where it
     * died. Time is the discriminator left: a connect that used its whole
     * budget ran out of it, and one that failed in a fraction of it was
     * refused by the peer. */
    if (tls_err == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT
        || ms >= CAP_HTTPS_TIMEOUT_MS) {
        snprintf(s_why, sizeof(s_why), "tcp ok, TLS timed out at %ums, %uk block",
                 ms, d->heap_block / 1024);
        return ESP_ERR_TIMEOUT;
    }

    snprintf(s_why, sizeof(s_why), "tcp ok, TLS failed %d in %ums, %uk block",
             tls_code, ms, d->heap_block / 1024);
    return err;
}

/* ------------------------------------------------------------ the request */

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

    d->heap_free  = (unsigned) heap_caps_get_free_size(MALLOC_CAP_8BIT);
    d->heap_block = (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    int64_t t0 = esp_timer_get_time();

    esp_err_t err = esp_http_client_open(cli, blen);
    if (err != ESP_OK) {
        unsigned ms = (unsigned) ((esp_timer_get_time() - t0) / 1000);
        return classify(cli, url, err, ms, d);
    }
    if (blen > 0 && esp_http_client_write(cli, body, blen) != blen) {
        esp_http_client_close(cli);
        snprintf(s_why, sizeof(s_why), "the request body was not sent");
        return ESP_FAIL;
    }
    int64_t len = esp_http_client_fetch_headers(cli);
    if (len >= (int64_t) cap) {
        ESP_LOGW(TAG, "response is %lld bytes, buffer is %u — refusing",
                 (long long) len, (unsigned) cap);
        esp_http_client_close(cli);
        return ESP_ERR_INVALID_SIZE;
    }
    int got = esp_http_client_read_response(cli, buf, (int) cap - 1);
    esp_http_client_close(cli);
    if (got < 0) {
        snprintf(s_why, sizeof(s_why), "the answer stopped part way, errno %d",
                 esp_http_client_get_errno(cli));
        return ESP_FAIL;
    }
    buf[got] = '\0';
    if (out_len) {
        *out_len = (size_t) got;
    }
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
static esp_err_t gate(void)
{
    s_why[0] = '\0';
    esp_err_t err = cap_tcp_up();
    if (err == ESP_ERR_INVALID_STATE) {
        snprintf(s_why, sizeof(s_why), "no interface holds an address");
    } else if (err != ESP_OK) {
        snprintf(s_why, sizeof(s_why), "the IP stack would not start (%s)",
                 esp_err_to_name(err));
    }
    return err;
}

esp_err_t cap_https_get(const char *url, char *buf, size_t cap, size_t *out_len)
{
    esp_err_t err = gate();
    if (err != ESP_OK) {
        return err;
    }
    diag_t d = {0};
    esp_http_client_config_t cfg = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = CAP_HTTPS_TIMEOUT_MS,
        .event_handler = on_http_event,
        .user_data = &d,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) {
        snprintf(s_why, sizeof(s_why), "no memory for a client");
        return ESP_ERR_NO_MEM;
    }
    err = run(cli, url, NULL, buf, cap, out_len, &d);
    esp_http_client_cleanup(cli);
    return err;
}

esp_err_t cap_https_post(const char *url, const char *content_type,
                         const char *extra_header, const char *body,
                         char *buf, size_t cap, size_t *out_len)
{
    esp_err_t err = gate();
    if (err != ESP_OK) {
        return err;
    }
    diag_t d = {0};
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = CAP_HTTPS_TIMEOUT_MS,
        .event_handler = on_http_event,
        .user_data = &d,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) {
        snprintf(s_why, sizeof(s_why), "no memory for a client");
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_header(cli, "Content-Type", content_type);
    if (extra_header) {
        /* One header, split on the first colon. A general header API is the
         * kind of surface that never shrinks again. */
        const char *colon = strchr(extra_header, ':');
        if (colon) {
            char key[48];
            size_t n = (size_t) (colon - extra_header);
            if (n < sizeof(key)) {
                memcpy(key, extra_header, n);
                key[n] = '\0';
                esp_http_client_set_header(cli, key, colon + 1);
            }
        }
    }
    err = run(cli, url, body, buf, cap, out_len, &d);
    esp_http_client_cleanup(cli);
    return err;
}
