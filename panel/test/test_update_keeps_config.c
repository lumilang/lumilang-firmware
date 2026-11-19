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

/* Every corner press two Tab5 units recorded in the fleet's trial records, 2026-10-19 to 2026-11-18: the test, the corner and
 * rotation shown, the controller's point before the panel's turn, and whether it landed then. Tests 1 to 8 ran on a line with
 * no rotm (the glass mounted unturned), test 9 on the served line with rotm=90. @req HW-192 */
typedef struct {
    uint8_t test, corner;
    int16_t shown, raw_x, raw_y;
    bool landed;
} tab5_press_t;

static const tab5_press_t TAB5_PRESSES[] = {
    {1, 0, 0, 66, 62, true},
    {1, 2, 0, 659, 1205, true},
    {1, 3, 0, 71, 1217, true},
    {1, 1, 0, 642, 55, true},
    {2, 3, 0, 73, 1208, true},
    {2, 0, 0, 57, 51, true},
    {2, 2, 0, 665, 1222, true},
    {2, 1, 0, 652, 59, true},
    {3, 3, 90, 69, 54, true},
    {3, 1, 90, 664, 1240, true},
    {3, 2, 90, 99, 1218, true},
    {3, 0, 90, 654, 74, true},
    {4, 2, 0, 656, 1226, true},
    {4, 1, 0, 664, 68, true},
    {4, 0, 0, 60, 55, true},
    {4, 3, 0, 72, 1206, true},
    {5, 2, 90, 52, 1214, true},
    {5, 1, 90, 648, 1240, true},
    {5, 3, 90, 77, 67, true},
    {5, 0, 90, 696, 64, true},
    {6, 3, 90, 260, 630, false},
    {6, 3, 90, 46, 48, true},
    {6, 0, 90, 601, 72, false},
    {6, 0, 90, 641, 51, true},
    {6, 2, 90, 70, 1193, true},
    {6, 1, 90, 648, 1208, true},
    {7, 1, 0, 675, 71, true},
    {7, 2, 0, 658, 1238, true},
    {7, 3, 0, 69, 1217, true},
    {7, 0, 0, 57, 21, true},
    {8, 1, 90, 652, 1226, true},
    {8, 2, 90, 84, 1222, true},
    {8, 3, 90, 76, 66, true},
    {8, 0, 90, 674, 63, true},
    {9, 3, 90, 47, 60, false},
    {9, 3, 90, 50, 86, false},
    {9, 3, 90, 50, 86, false},
};
enum { TAB5_TESTS = 9, TAB5_DPI = 294 };   /* dmm=127 over 720x1280 */

typedef struct {
    int landed, differed;   /* presses that landed, and that did not land as the record says */
    confirm_state_t state;
    confirm_reason_t reason;
} tab5_replay_t;

/* The point the picture gets for a press the controller put at (x, y): the touch frame panel_display.c opens, the wiring turned by
 * mount - shown (panel_rotation.c), then esp_lcd_touch's mirror against the maxima and swap. */
static void touch_mapped(const panel_config_t *config, int shown, int *x, int *y)
{
    board_io_flip_t wiring = {config->swap_xy, config->mirror_x, config->mirror_y};
    board_io_flip_t flip = board_io_flip_turned(wiring, config->rotation_mount - shown);
    bool across = config->swap_xy != (config->rotation_mount % 180 != 0);
    int x_max = across ? config->height : config->width, y_max = across ? config->width : config->height;
    int mirrored_x = flip.mirror_x ? x_max - *x : *x, mirrored_y = flip.mirror_y ? y_max - *y : *y;
    *x = flip.swap_xy ? mirrored_y : mirrored_x;
    *y = flip.swap_xy ? mirrored_x : mirrored_y;
}

/* One recorded test through the panel's own corner test, each press aimed at the corner the record names. */
static tab5_replay_t replay_test(const panel_config_t *config, int test)
{
    confirm_ask_t ask;
    tab5_replay_t replay = {0};
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    for (size_t press_index = 0; press_index < sizeof TAB5_PRESSES / sizeof TAB5_PRESSES[0]; press_index++) {
        const tab5_press_t *press = &TAB5_PRESSES[press_index];
        if (press->test != test || ask.step >= CONFIRM_CORNERS) {
            continue;
        }
        int x = press->raw_x, y = press->raw_y;
        int width = press->shown % 180 ? config->height : config->width, height = press->shown % 180 ? config->width : config->height;
        confirm_geometry_t geometry = {.width = width, .height = height, .target = confirm_target_pixels(TAB5_DPI, width, height),
                                       .dpi = TAB5_DPI, .rotation = press->shown};
        touch_mapped(config, press->shown, &x, &y);
        ask.order[ask.step] = press->corner;
        ask.aim = ask.step;   /* a miss moves the aim on; the press was made at the corner shown when it was recorded */
        bool hit = confirm_ask_touch(&ask, x, y, &geometry, 0) >= 0;
        replay.landed += hit;
        replay.differed += hit != press->landed;
    }
    replay.state = ask.state;
    replay.reason = ask.reason;
    return replay;
}

/* The Tab5's line, stored by the panel, puts the recorded presses in their targets; the line the fleet served before it, with
 * rotm=90, missed all three of the second unit's. @req HW-192 */
static void tab5_touch_lands(void)
{
    static const char SHOWN[] = " rot=90 ";
    const char *word = strstr(TAB5_LINE, SHOWN);
    char served[2 * sizeof TAB5_LINE];
    panel_config_t now, before;
    printf("the Tab5's touch against the recorded presses\n");
    CHECK(word != NULL, "the Tab5's line says rot=90");
    if (!word) {
        return;
    }
    snprintf(served, sizeof served, "%.*s rotm=90 %s", (int) (word - TAB5_LINE), TAB5_LINE, word + strlen(SHOWN));
    fake_nvs_reset(), panel_nvs_start();
    CHECK(panel_setup_feed(TAB5_LINE) && panel_config_load(&now) == ESP_OK, "the panel stores the Tab5's line");
    fake_nvs_reset(), panel_nvs_start();
    CHECK(panel_setup_feed(served) && panel_config_load(&before) == ESP_OK, "and the line served before it");
    CHECK(now.rotation == 90 && now.rotation_mount == 0, "the Tab5's line shows landscape on a glass mounted unturned");
    CHECK(before.rotation == 90 && before.rotation_mount == 90, "the served line said the glass was mounted turned");

    int kept = 0, differed = 0;
    for (int test = 1; test < TAB5_TESTS; test++) {   /* what ran on mount 0 still passes at shown 0 and 90 */
        tab5_replay_t replay = replay_test(&now, test);
        kept += replay.state == CONFIRM_KEPT;
        differed += replay.differed;
    }
    tab5_replay_t second = replay_test(&before, TAB5_TESTS);
    CHECK(kept == 8, "the Tab5's line keeps all 8 tests recorded on the glass unturned");
    CHECK(differed + second.differed == 0, "the panel's turn lands each of the 37 presses where the record says it landed");
    CHECK(second.landed == 0 && second.state == CONFIRM_REVERTED && second.reason == CONFIRM_REASON_MISSES,
          "under rotm=90 the second unit's 3 presses all missed and the test reverted, as recorded");
    second = replay_test(&now, TAB5_TESTS);
    CHECK(second.landed == 3, "the same 3 presses all land under the Tab5's line");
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
    tab5_touch_lands();
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
