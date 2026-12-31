/*
 * The `tls` capability.
 *
 * This is the expensive one, and it is the reason the sharing measurement in
 * plugin/DESIGN.md is worth taking: mbedTLS and the certificate bundle are the
 * largest thing any plugin here pulls in, and they appear in an image once
 * however many plugins ask for them. That is the whole "everything large
 * should be sharable" requirement, discharged by the linker rather than by a
 * loader.
 */
/* @req PLG-3 */
#include "cap_tls.h"

#include <stdlib.h>

#include "cap_tcp.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_tls.h"

static const char *TAG = "cap.tls";

struct cap_tls_conn {
    esp_tls_t *tls;
};

cap_tls_conn_t *cap_tls_connect(const char *host, int port, int timeout_ms)
{
    if (cap_tcp_up() != ESP_OK) {
        return NULL;
    }
    esp_tls_cfg_t cfg = {
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = timeout_ms,
    };
    esp_tls_t *tls = esp_tls_init();
    if (!tls) {
        return NULL;
    }
    if (esp_tls_conn_new_sync(host, (int) strlen(host), port, &cfg, tls) != 1) {
        ESP_LOGW(TAG, "handshake with <Redact>%s</Redact>:%d failed", host, port);
        esp_tls_conn_destroy(tls);
        return NULL;
    }
    cap_tls_conn_t *c = calloc(1, sizeof(*c));
    if (!c) {
        esp_tls_conn_destroy(tls);
        return NULL;
    }
    c->tls = tls;
    return c;
}

int cap_tls_write(cap_tls_conn_t *c, const void *buf, size_t len)
{
    return c ? esp_tls_conn_write(c->tls, buf, len) : -1;
}

int cap_tls_read(cap_tls_conn_t *c, void *buf, size_t len)
{
    return c ? esp_tls_conn_read(c->tls, buf, len) : -1;
}

void cap_tls_close(cap_tls_conn_t *c)
{
    if (c) {
        esp_tls_conn_destroy(c->tls);
        free(c);
    }
}
