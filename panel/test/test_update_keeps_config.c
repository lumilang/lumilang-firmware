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

bool panel_display_epd_check(struct epd_check *out) { (void) out; return false; }   /* no display here. @req HW-133 */
#include "../main/screen_confirm.c"
#include "fake_nvs_big.c"
#include "fakes.h"

#include <ctype.h>

#include "real_config_stubs.h"


/* What the image before #2482 wrote for this configuration. */
static const char OLD_LINE[] = "id=trmnl-og-75 ctrl=UC8179 bus=spi w=800 h=480 sig=7,9,-1,44,10,38,-1,4 rot=0 wmm=163 hmm=98 shape=rect "
                               "keys=2,3,5,-1,-1,-1 pwr=43:1";

static void load_fixture(const char *path)
{
    FILE *file = fopen(path, "r");
    char row[1024];
    fake_nvs_reset(), panel_nvs_start();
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

/* @req HW-69. The Tab5's line (reset -1 on the DSI bus, behind the expander) is stored by setup and read back by the boot's own check. */
static void tab5_line_loads(void)
{
    static const char NO_CLOCK[] = "setup id=blank ctrl=ST7789 bus=spi w=240 h=240 dw=0 sig=-1,35,-1,7,39,40,45 exp=TCA9554 expa=32 "
        "expbus=1,2 expio=-1,4,-1,-1,-1,-1,-1";
    panel_config_t config;
    printf("the Tab5's setup line\n");
    fake_nvs_reset(), panel_nvs_start();
    CHECK(panel_setup_feed(NO_CLOCK) && panel_config_load(&config) == ESP_ERR_NOT_FOUND, "an spi line with no first signal is refused, expander or not");
    CHECK(panel_setup_feed(TAB5_LINE), "the door takes the line");
    CHECK(panel_config_load(&config) == ESP_OK && !strcmp(config.id, "m5stack-tab5") && config.width == 720 && config.sig[0] == -1,
          "and the boot loads it back as the Tab5, with no fallback");
    config.height = 0;
    CHECK(!panel_config_describes_panel(&config), "a height of 0 describes no panel");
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
    tab5_line_loads();
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
