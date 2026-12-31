/* @req SEC-65
 * The receive buffer of a TLS connection follows the size of the message. ESP-IDF's dynamic buffer (mbedtls/port/dynamic) is as large as the
 * record it was made for, while mbedTLS joins a handshake message that comes in several records, and reads the record after a warning, in that
 * same buffer. Every byte of a connection comes through receive() below. While a record's header is read nothing points into the buffer but the
 * context itself (ssl_msg.c, ssl_get_next_record()), so there, and only there, it may move to a larger one. Goes with the ESP-IDF release that
 * does the same.
 */
#include <string.h>

#include "esp_log.h"
#include "esp_mbedtls_dynamic_impl.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/platform_util.h"

static const char TAG[] = "tls.receive";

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
    if (needed > LARGEST) {
        ESP_LOGW(TAG, "a message of the server is too large");
        return false;
    }
    if (ssl->in_hsfraglen) {   /* the rest of a message whose length is known: once, not for each record */
        size_t whole = MBEDTLS_SSL_HEADER_LEN + ssl->in_hslen + RECORD + MBEDTLS_SSL_PAYLOAD_OVERHEAD;
        if (whole > LARGEST) whole = LARGEST;
        if (whole > needed) needed = whole;
    }
    if (!(larger = mbedtls_calloc(1, sizeof *larger + needed))) {
        ESP_LOGW(TAG, "no memory for a message of the server: %u bytes", (unsigned) needed);
        return false;
    }
    memcpy(larger, old, sizeof *old + old->len);
    larger->len = needed;
    unsigned char *from = old->buf, *to = larger->buf;
    unsigned char **const inside[] = {&ssl->in_ctr, &ssl->in_hdr, &ssl->in_len, &ssl->in_iv, &ssl->in_msg,
#if defined(MBEDTLS_SSL_DTLS_CONNECTION_ID)
                                      &ssl->in_cid,
#endif
    };
    for (size_t at = 0; at < sizeof inside / sizeof *inside; at++) *inside[at] = to + (*inside[at] - from);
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
        ESP_LOGE(TAG, "a connection with functions of its own");
        __real_mbedtls_ssl_set_bio(ssl, NULL, NULL, NULL, NULL);
        return;
    }
    ssl->user_data.p = context;
    __real_mbedtls_ssl_set_bio(ssl, ssl, socket ? socket_send : other_send, socket ? socket_receive : other_receive, NULL);
}
