/* @req OTA-16 @req HW-141 @req HW-73
 * An update over the air against the previous image's own NVS (fixtures/trmnl_before_2482.tsv, written by the image
 * before #2482 for the TRMNL setup line and a key press): the real panel_config.c, panel_setup.c and screen_confirm.c
 * must boot it to run, keep its configuration and render its setup line as that image did. A FIELDS change that moves
 * the line or its digest fails here.
 *
 *     sed 's/#define MAX_ENTRIES 96/#define MAX_ENTRIES 4096/' ../../plugin/host/platform/fake_nvs.c > /tmp/fake_nvs_big.c
 *     cc ... (the CI step in 040-dma-chunking.part) && ./test_update_keeps_config
 */
#include "../main/panel_setup.c"
#include "../main/screen_confirm.c"
#include "fake_nvs_big.c"
#include "fakes.h"

#include <ctype.h>

esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type) { (void) type; memset(mac, 0xAB, 6); return ESP_OK; }
static int s_restarts, s_wakes;
static bool s_unconfirmed;
static const char *s_firmware = "0.1.3+new";
void esp_restart(void) { s_restarts++; }
void panel_confirm_command(char *args) { (void) args; }
void panel_confirm_wake(void) { s_wakes++; }
void panel_confirm_restart(void) { s_restarts++; }
void panel_setup_mqtt_connected(void) {}
const char *panel_confirm_firmware(void) { return s_firmware; }
bool panel_ota_unconfirmed(void) { return s_unconfirmed; }
void panel_ota_confirm(void) {}
void panel_confirm_random(uint8_t *out, size_t size) { memset(out, 7, size); }
#include "store_stubs.h"
bool panel_proof_request(const bfp_proof_t *proof) { (void) proof; return true; }
void panel_wifi_provision(const char *ssid, const char *pass) { (void) ssid; (void) pass; }
bool panel_wifi_have_creds(void) { return false; }   // namecheck: ok the name panel_setup.c links against
esp_err_t panel_wifi_store(const char *ssid, const char *pass) { (void) ssid; (void) pass; return ESP_OK; }
void panel_wifi_forget(void) {}
bool panel_wifi_scan_start(void) { return false; }
bool panel_wifi_scan_busy(void) { return false; }
int panel_wifi_scan_result(panel_wifi_ap_t *out, int max) { (void) out; (void) max; return 0; }

static int fails;
#define CHECK(condition, what) do { if (!(condition)) { printf("  FAIL  %s\n", what); fails++; } else { printf("  ok    %s\n", what); } } while (0)

/* What the image before #2482 wrote for this configuration. */
static const char OLD_LINE[] = "id=trmnl-og-75 ctrl=UC8179 bus=spi w=800 h=480 sig=7,9,-1,44,10,38,-1,4 rot=0 wmm=163 hmm=98 shape=rect "
                               "keys=2,3,5,-1,-1,-1 pwr=43:1";

static void load_fixture(const char *path)
{
    FILE *file = fopen(path, "r");
    char row[1024];
    fake_nvs_reset();
    while (file && fgets(row, sizeof(row), file)) {
        row[strcspn(row, "\n")] = 0;
        char *key = strchr(row, '\t');
        *key++ = 0;
        char *type = strchr(key, '\t');
        *type++ = 0;
        char *value = strchr(type, '\t');
        *value++ = 0;
        if (!strcmp(type, "str")) {
            fake_nvs_put_str(row, key, value);
        } else if (!strcmp(type, "i32")) {
            fake_nvs_put_i32(row, key, atoi(value));
        } else {
            fake_nvs_put_u8(row, key, (uint8_t) atoi(value));
        }
    }
    if (file) {
        fclose(file);
    }
    s_restarts = s_wakes = 0;
}

static bool configured(void)
{
    panel_config_t config;
    char line[512];
    return panel_config_load(&config) == ESP_OK && !strcmp(config.id, "trmnl-og-75") && panel_setup_line(&config, line, sizeof(line)) > 0 &&
           !strcmp(line, OLD_LINE);
}

static bool trial_open(void) { return panel_nvs_byte_get("setuprvt", "pend", 0) != 0; }

static void update_boots(const char *fixture, const char *what, const char *kept_digest)
{
    printf("%s\n", what);
    load_fixture(fixture);
    if (kept_digest) {
        panel_nvs_text_set("setuprvt", "kept", kept_digest);   /* the owner pressed a key on the image that asked */
    }
    s_unconfirmed = true;
    CHECK(configured(), "the stored configuration reads as the line the old image wrote");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING, "the update boots straight to run");
    s_unconfirmed = false;
    CHECK(!trial_open() && s_wakes == 0 && s_restarts == 0 && configured(), "no trial, no restart, the configuration kept");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING && configured(), "and the next boot too");
}

int main(int argc, char **argv)
{
    const char *fixture = argc > 1 ? argv[1] : "fixtures/trmnl_before_2482.tsv";
    update_boots(fixture, "the old image's configuration, updated", NULL);
    update_boots(fixture, "kept again on the image that asked once", "95fc1cac");

    printf("a changed pin on the same firmware still asks\n");
    load_fixture(fixture);
    screen_confirm_boot();
    fake_nvs_put_i32("panelcfg", "s0", 5);
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK && trial_open(), "asked once, as a real change is");
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
