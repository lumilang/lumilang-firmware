#pragma once
/* The codes cap_https.c names, for test_cap_https_no_answer.c, with mbedTLS's values. */
#define MBEDTLS_ERR_X509_FEATURE_UNAVAILABLE  -0x2080
#define MBEDTLS_ERR_X509_CERT_VERIFY_FAILED   -0x2700
#define MBEDTLS_ERR_X509_ALLOC_FAILED         -0x2880
#define MBEDTLS_ERR_X509_FATAL_ERROR          -0x3000
#define MBEDTLS_ERR_SSL_ALLOC_FAILED          -0x7F00
#define MBEDTLS_X509_BADCERT_EXPIRED          0x01
#define MBEDTLS_X509_BADCERT_CN_MISMATCH      0x04
#define MBEDTLS_X509_BADCERT_NOT_TRUSTED      0x08
#define MBEDTLS_X509_BADCERT_FUTURE           0x0200
