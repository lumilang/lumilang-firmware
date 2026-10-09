#pragma once
/* @mirrors mbedtls/x509_crt.h (mbedTLS 4.1): a parsed certificate, as far as mqtt_link.c's hook uses one. */
#include <stddef.h>

typedef struct mbedtls_x509_crt {
    unsigned char *raw;   /* the PEM it was parsed from, owned; NULL when empty */
    size_t len;
} mbedtls_x509_crt;

void mbedtls_x509_crt_init(mbedtls_x509_crt *crt);
void mbedtls_x509_crt_free(mbedtls_x509_crt *crt);
int mbedtls_x509_crt_parse(mbedtls_x509_crt *chain, const unsigned char *buf, size_t buflen);
