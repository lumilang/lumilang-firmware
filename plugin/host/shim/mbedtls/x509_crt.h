#pragma once
/* @mirrors mbedtls/x509_crt.h (mbedTLS 4.1): a parsed certificate, as far as mqtt-link's hooks use one. */
#include <stddef.h>
#include <stdint.h>

#define MBEDTLS_X509_BADCERT_EXPIRED 0x01
#define MBEDTLS_X509_BADCERT_NOT_TRUSTED 0x08
#define MBEDTLS_X509_BADCERT_FUTURE 0x200
#define MBEDTLS_ERR_X509_CERT_VERIFY_FAILED -0x2700
#define MBEDTLS_ERR_X509_FATAL_ERROR -0x3000

typedef struct mbedtls_x509_buf {
    int tag;
    size_t len;
    unsigned char *p;
} mbedtls_x509_buf;
typedef struct mbedtls_x509_crt {
    mbedtls_x509_buf raw;   /* the DER; here the PEM it was parsed from, owned; NULL when empty */
} mbedtls_x509_crt;

void mbedtls_x509_crt_init(mbedtls_x509_crt *crt);
void mbedtls_x509_crt_free(mbedtls_x509_crt *crt);
int mbedtls_x509_crt_parse(mbedtls_x509_crt *chain, const unsigned char *buf, size_t buflen);
