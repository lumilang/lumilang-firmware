/* @req SEC-65. Real handshakes of ESP-IDF's mbedTLS with its dynamic buffer and panel/main/tls_receive.c, linked as the image links them, against
 * the server test_tls_receive.py starts. Built with the address sanitizer, which also counts what is left behind.
 *     test_tls_receive PORT TIMES SHORT   SHORT 1: there is no memory for a larger buffer
 * Prints `taken` or the error, and how often a buffer grew at most in one connection. */
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "mbedtls/ssl.h"
#include "real_tls.h"

esp_log_level_t host_log_level = ESP_LOG_NONE;
static bool s_short;
static int s_grew, s_most;

void *test_calloc(size_t count, size_t size)   /* tls_receive.c's alone */
{
    s_grew++;
    return s_short ? NULL : calloc(count, size);
}

/* esp-tls's; the client here brings its own. */
int mbedtls_net_send(void *context, const unsigned char *bytes, size_t length) { (void) context, (void) bytes, (void) length; return -1; }
int mbedtls_net_recv(void *context, unsigned char *bytes, size_t length) { (void) context, (void) bytes, (void) length; return -1; }

static int connection(int port)
{
    int socket_id = socket(AF_INET, SOCK_STREAM, 0), result = 0;
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons((uint16_t) port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (connect(socket_id, (struct sockaddr *) &address, sizeof address)) return -1;
    real_tls_t *tls = real_tls_open(socket_id, "localhost", esp_crt_bundle_attach);
    s_grew = 0;
    while (tls && !(result = real_tls_step(tls))) {}   /* the socket waits, as esp-tls's does */
    real_tls_close(tls);
    close(socket_id);
    if (s_grew > s_most) s_most = s_grew;
    return result;
}

#ifndef BEFORE
static int given(void *context, unsigned char *bytes, size_t length)
{
    memset(bytes, 0, length);
    ++*(int *) context;
    return (int) length;
}

static int sent(void *context, const unsigned char *bytes, size_t length) { return (void) context, (void) bytes, (int) length; }
static int sent_too(void *context, const unsigned char *bytes, size_t length) { return (void) context, (void) bytes, (int) length + 1; }

/* What no server of the other cases brings about. */
static bool alone(void)
{
    mbedtls_ssl_context ssl;
    unsigned char header[5];
    int calls = 0;
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_set_bio(&ssl, &calls, sent, given, NULL);
    ssl.MBEDTLS_PRIVATE(in_hdr) = header;
    bool good = ssl.MBEDTLS_PRIVATE(f_recv)(ssl.MBEDTLS_PRIVATE(p_bio), header, 5) == 5 && calls == 1;
    good &= ssl.MBEDTLS_PRIVATE(f_recv)(ssl.MBEDTLS_PRIVATE(p_bio), header, 6) < 0 && calls == 1;
    ssl.MBEDTLS_PRIVATE(in_hsfraglen) = 100;   /* the buffer with a message's beginning was given up */
    good &= ssl.MBEDTLS_PRIVATE(f_recv)(ssl.MBEDTLS_PRIVATE(p_bio), header, 5) < 0 && calls == 1;
    good &= ssl.MBEDTLS_PRIVATE(f_send)(ssl.MBEDTLS_PRIVATE(p_bio), header, 3) == 3;
    mbedtls_ssl_set_bio(&ssl, &calls, sent_too, given, NULL);
    return good && !ssl.MBEDTLS_PRIVATE(f_recv) && !ssl.MBEDTLS_PRIVATE(f_send);
}
#endif

int main(int count, char **words)
{
#ifndef BEFORE
    if (count == 1) return !alone();
#endif
    if (count != 4) return 2;
    s_short = atoi(words[3]);
    int first = connection(atoi(words[1]));
    for (int times = atoi(words[2]); times > 1; times--) {
        if (connection(atoi(words[1])) != first) return 3;
    }
    if (first == 1) printf("taken %d\n", s_most);
    else printf("-0x%04x %d\n", (unsigned) -first, s_most);
    return 0;
}
