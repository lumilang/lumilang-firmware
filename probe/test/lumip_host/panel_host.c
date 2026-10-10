/* @req HW-37
 * panel/main/panel_fp.c, unchanged, on the host: panel_lumip_start() as the panel calls it after
 * every plugin started, with a board configuration that claims pins and a capability that claims
 * one more. The configuration is seeded with fake credentials in its string fields. */
#include <stdio.h>
#include <string.h>

#include "host_common.h"
#include "panel.h"

void panel_proof_start(void) {}

void panel_setup_console_seen(bool *u0, bool *usj)
{
    *u0 = false;
    *usj = true;
}

esp_err_t panel_config_load(panel_config_t *c)
{
    memset(c, -1, sizeof(*c));
    memset(c->src, 0, sizeof(c->src));
    snprintf(c->id, sizeof(c->id), "host-board");
    snprintf(c->touch_controller, sizeof(c->touch_controller), "%s", HOST_CANARY[0]);
    snprintf(c->shape, sizeof(c->shape), "CNRYpw7");
    snprintf(c->src, sizeof(c->src), "CNRYtk9");
    for (int i = 0; i < 8; i++) {
        c->sig[i] = i < 4 ? 10 + i : -1;
    }
    for (int i = 0; i < 16; i++) {
        c->data[i] = i < 8 ? 20 + i : -1;
    }
    c->touch_sda = 8;
    c->touch_scl = 9;
    return ESP_OK;
}

void panel_lumip_start(void);

int main(int argc, char **argv)
{
    int rc = host_main_chip_args(argc, argv);
    if (rc >= 0) {
        return rc;
    }
    host_seed_secrets();
    bfp_claim(30);
    panel_lumip_start();
    return 0;
}
