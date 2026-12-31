/* @req SEC-65. ESP-IDF's dynamic buffer holds the record it was made for, while mbedTLS joins a message of several records in it. receive()
 * sees every byte. Only while a record's header is read does nothing but the context point into the buffer, so it moves only there. Goes with
 * an ESP-IDF that has rx_reassembly_content_len(). */
#include <stddef.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mbedtls_dynamic_impl.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/platform_util.h"

static const char TAG[] = "tls.receive";

/* in_ctr, in_hdr, in_len, in_iv, in_msg, one after the other, and with connection ids in_cid too */
#if defined(MBEDTLS_SSL_DTLS_CONNECTION_ID)
enum { POINTERS = 6 };
#else
enum { POINTERS = 5 };
#endif
_Static_assert(offsetof(mbedtls_ssl_context, in_msg) - offsetof(mbedtls_ssl_context, in_ctr) == (POINTERS - 1) * sizeof(char *), "the pointers into the buffer");

enum { RECORD = 5 };   /* type, version, length */
/* No more than a single record of the largest size takes: a server gets no larger buffer than it could before. mbedTLS's own limit too. */
#define LARGEST MBEDTLS_SSL_IN_BUFFER_LEN

typedef struct {
    mbedtls_ssl_send_t *send;
    mbedtls_ssl_recv_t *receive;
} bytes_t;

static const bytes_t SOCKET = {mbedtls_net_send, mbedtls_net_recv};
static bytes_t s_other;   /* the one other user an image has: Wi-Fi's sign-in with certificates */

static struct esp_mbedtls_ssl_buf *buffer_of(const mbedtls_ssl_context *ssl)
{
    return __containerof(ssl->in_buf, struct esp_mbedtls_ssl_buf, buf[0]);
}

/* A buffer of at least `needed` bytes. */
static bool grows(mbedtls_ssl_context *ssl, size_t needed)
{
    struct esp_mbedtls_ssl_buf *old = buffer_of(ssl), *larger;
    if (needed <= old->len) return true;
    if (ssl->in_hsfraglen) {   /* the rest of a message whose length is known: once, not for each record */
        size_t whole = MBEDTLS_SSL_HEADER_LEN + ssl->in_hslen + RECORD + MBEDTLS_SSL_PAYLOAD_OVERHEAD;
        if (whole > needed && needed <= LARGEST) needed = whole < LARGEST ? whole : LARGEST;
    }
    if (needed > LARGEST || !(larger = mbedtls_calloc(1, sizeof *larger + needed))) {
        ESP_LOGW(TAG, "too large, or no memory: %u", (unsigned) needed);
        return false;
    }
    memcpy(larger, old, sizeof *old + old->len);
    larger->len = needed;
    unsigned char *from = old->buf, *to = larger->buf;
    for (unsigned char **inside = &ssl->in_ctr; inside <= &ssl->in_msg; inside++) *inside = to + (*inside - from);
    ssl->in_buf = to;
    mbedtls_platform_zeroize(old, sizeof *old + old->len);
    mbedtls_free(old);
    return true;
}

static int receive(mbedtls_ssl_context *ssl, unsigned char *bytes, size_t length, mbedtls_ssl_recv_t *from)
{
    void *context = ssl->user_data.p;
    size_t end = ssl->in_left + length;
    bool header = end <= RECORD;
    uintptr_t at = (uintptr_t) ssl->in_hdr - (uintptr_t) ssl->in_buf;
    if (ssl->in_hsfraglen && at != MBEDTLS_SSL_HEADER_LEN + ssl->in_hsfraglen) return MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL;   /* its beginning is gone */
    if (!ssl->in_buf || at > buffer_of(ssl)->len) {   /* the port reads the first header into bytes of its own, then makes the buffer */
        return header ? from(context, bytes, length) : MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL;
    }
    if (!header) return end <= buffer_of(ssl)->len - at ? from(context, bytes, length) : MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL;
    if (!grows(ssl, at + RECORD)) return MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL;
    int got = from(context, ssl->in_hdr + ssl->in_left, length);
    if (got <= 0 || (size_t) got != length || end != RECORD) return got;
    size_t record = (size_t) ssl->in_hdr[3] << 8 | ssl->in_hdr[4];
    return grows(ssl, at + RECORD + record) ? got : MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL;
}

static int socket_receive(void *ssl, unsigned char *bytes, size_t length) { return receive(ssl, bytes, length, SOCKET.receive); }
static int other_receive(void *ssl, unsigned char *bytes, size_t length) { return receive(ssl, bytes, length, s_other.receive); }
static int socket_send(void *ssl, const unsigned char *bytes, size_t length) { return SOCKET.send(((mbedtls_ssl_context *) ssl)->user_data.p, bytes, length); }
static int other_send(void *ssl, const unsigned char *bytes, size_t length) { return s_other.send(((mbedtls_ssl_context *) ssl)->user_data.p, bytes, length); }

void __real_mbedtls_ssl_set_bio(mbedtls_ssl_context *ssl, void *context, mbedtls_ssl_send_t *send, mbedtls_ssl_recv_t *receive, mbedtls_ssl_recv_timeout_t *timed);

/* A connection this cannot follow gets no functions: mbedTLS then refuses to begin. */
void __wrap_mbedtls_ssl_set_bio(mbedtls_ssl_context *ssl, void *context, mbedtls_ssl_send_t *send, mbedtls_ssl_recv_t *receive, mbedtls_ssl_recv_timeout_t *timed)
{
    bool socket = receive == SOCKET.receive && send == SOCKET.send;
    if (!socket && !s_other.receive) s_other = (bytes_t) {send, receive};
    if (timed || (!socket && (receive != s_other.receive || send != s_other.send))) {
        ESP_LOGE(TAG, "functions of its own");
        __real_mbedtls_ssl_set_bio(ssl, NULL, NULL, NULL, NULL);
        return;
    }
    ssl->user_data.p = context;
    __real_mbedtls_ssl_set_bio(ssl, ssl, socket ? socket_send : other_send, socket ? socket_receive : other_receive, NULL);
}
