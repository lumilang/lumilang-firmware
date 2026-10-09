#pragma once
/* @mirrors mbedtls/ssl.h (mbedTLS 4.1): only what mqtt_link.c's esp-tls hook calls. The double is in
 * fake_esp_mqtt.c, which records what the hook set. */
#include <stddef.h>

#include "mbedtls/x509_crt.h"

#define MBEDTLS_SSL_MAX_FRAG_LEN_NONE 0
#define MBEDTLS_SSL_MAX_FRAG_LEN_512  1
#define MBEDTLS_SSL_MAX_FRAG_LEN_1024 2
#define MBEDTLS_SSL_MAX_FRAG_LEN_2048 3
#define MBEDTLS_SSL_MAX_FRAG_LEN_4096 4

typedef struct mbedtls_x509_crl mbedtls_x509_crl;
typedef struct mbedtls_ssl_config {
    mbedtls_x509_crt *ca_chain;
    unsigned char mfl_code;
} mbedtls_ssl_config;

void mbedtls_ssl_conf_ca_chain(mbedtls_ssl_config *conf, mbedtls_x509_crt *ca_chain, mbedtls_x509_crl *ca_crl);
int mbedtls_ssl_conf_max_frag_len(mbedtls_ssl_config *conf, unsigned char mfl_code);
