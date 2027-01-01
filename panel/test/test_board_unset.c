/* @req HW-1
 * No board is compiled in. With nothing usable stored the boot reaches no board pin (spies on every step that would), says why
 * on needcfg and goes on saying it; a stored board of every bus still starts, and the Tab5's own line is one of them.
 *
 *     sed 's/#define MAX_ENTRIES 96/#define MAX_ENTRIES 4096/' ../../plugin/host/platform/fake_nvs.c > fake_nvs_big.c
 *     cc ... (the CI step in 040-dma-chunking.part) && ./test_board_unset
 */
#include "../main/panel_setup.c"

bool panel_display_epd_check(struct epd_check *out) { (void) out; return false; }   /* no display here. @req HW-133 */
#include "../main/screen_confirm.c"
#include "fake_nvs_big.c"
#include "fakes.h"

#include <ctype.h>

#include "hostplug.h"

#include "real_config_stubs.h"


static int s_console_calls, s_wait_calls, s_display_calls, s_coprocessor_calls, s_outputs_calls;
static char s_why[96];
static panel_config_t s_started;

static void note_console(const panel_config_t *config) { (void) config; s_console_calls++; }
static void note_wait(const char *why) { s_wait_calls++; snprintf(s_why, sizeof(s_why), "%s", why); }
static int s_outputs_at_display;
static esp_err_t s_display_result = ESP_OK;
static esp_err_t note_display(const panel_config_t *config) { s_display_calls++; s_outputs_at_display = s_outputs_calls; s_started = *config; return s_display_result; }
static bool note_coprocessor(const panel_config_t *config) { (void) config; s_coprocessor_calls++; return true; }
static void note_outputs(const panel_config_t *config) { (void) config; s_outputs_calls++; }
static int s_dark_calls;
static void note_dark(const panel_config_t *config) { (void) config; s_dark_calls++; }
static const panel_boot_steps_t NOTED = {panel_config_load, note_console, note_wait, note_display, note_coprocessor, note_outputs, note_dark};

static bool boots(panel_config_t *config)
{
    s_console_calls = s_wait_calls = s_display_calls = s_coprocessor_calls = s_outputs_calls = 0;
    s_why[0] = '\0';
    return panel_boot_board(&NOTED, config);
}

/* One start after `why` whose display answers `result`: 'r' it restarted, 'd' it runs on without a display, 'u' with one. */
static char starts(esp_reset_reason_t why, esp_err_t result)
{
    static panel_config_t config;
    s_reset_reason = why;
    s_display_result = result;
    s_dark_calls = 0;
    if (setjmp(s_restarted)) {
        return 'r';
    }
    bool started = boots(&config);
    CHECK(started && s_coprocessor_calls == 1, "the network's steps follow, display or none");
    return s_dark_calls ? 'd' : 'u';
}

static void test_display_does_not_start(void)
{
    CHECK(starts(ESP_RST_POWERON, ESP_OK) == 'u' && !panel_display_dark(), "a display that starts");
    panel_boot_done();
    CHECK(starts(ESP_RST_POWERON, ESP_ERR_TIMEOUT) == 'r' && starts(ESP_RST_SW, ESP_OK) == 'u', "one that misses its first answer starts on the next try");
    panel_boot_done();

    CHECK(starts(ESP_RST_POWERON, ESP_FAIL) == 'r' && starts(ESP_RST_SW, ESP_FAIL) == 'r' && starts(ESP_RST_SW, ESP_FAIL) == 'r', "tried three times");
    CHECK(starts(ESP_RST_SW, ESP_FAIL) == 'd' && s_display_calls == 0 && panel_display_dark(), "then the panel runs on without it");
    panel_boot_done();
    CHECK(starts(ESP_RST_SW, ESP_FAIL) == 'r' && s_display_calls == 1, "a later restart tries the display again");

    for (int count = 0; count < 3; count++) {   /* three starts that a watchdog ended in the first screen */
        CHECK(starts(count ? ESP_RST_TASK_WDT : ESP_RST_POWERON, ESP_OK) == 'u', "tried again");
        panel_boot_draws();
    }
    CHECK(starts(ESP_RST_TASK_WDT, ESP_OK) == 'd' && s_display_calls == 0, "a display that never lets the start finish is left out too");
    panel_boot_done();
    for (int count = 0; count < 9; count++) {
        CHECK(starts(ESP_RST_POWERON, ESP_OK) == 'u', "a panel switched off and on before its first pass keeps its display");
    }
    for (int count = 0; count < 9; count++) {
        CHECK(starts(ESP_RST_SW, ESP_OK) == 'u', "nor do restarts after a first pass count, however slow it was");
        panel_boot_done();
    }
}

static void test_what_is_no_display_try(void)
{
    for (int count = 0; count < 9; count++) {
        CHECK(starts(ESP_RST_PANIC, ESP_OK) == 'u', "a fault elsewhere in the start is not the display's");
    }
    for (int count = 0; count < 9; count++) {
        CHECK(starts(ESP_RST_SW, ESP_OK) == 'u', "nor is a restart asked for while the first screen is still drawn");
        panel_boot_draws();
    }

    for (int count = 0; count < 9; count++) {
        CHECK(starts(ESP_RST_SW, ESP_OK) == 'u', "nor a start that another part held up past the guard");
        if (!setjmp(s_restarted)) panel_boot_overdue();
    }
    for (int count = 0; count < 4; count++) {
        CHECK(starts(ESP_RST_SW, ESP_OK) == (count < 3 ? 'u' : 'd'), "a first screen past the guard is a try");
        panel_boot_draws();
        if (!setjmp(s_restarted)) panel_boot_overdue();
    }
    starts(ESP_RST_POWERON, ESP_OK);
}

static void test_display_not_tried_again(void)
{
    s_unconfirmed = true;
    CHECK(starts(ESP_RST_POWERON, ESP_FAIL) == 'd', "an image on probation runs on at once: a restart would take it back unseen");
    panel_boot_done();
    s_unconfirmed = false;
    CHECK(starts(ESP_RST_POWERON, ESP_ERR_NOT_SUPPORTED) == 'd', "a setting this image cannot drive is not tried again");
    panel_boot_done();
    s_display_result = ESP_OK;
}

static bool all_off(const int *pins, int count)
{
    for (int index = 0; index < count; index++) {
        if (pins[index] >= 0) {
            return false;
        }
    }
    return true;
}

static bool bus_pins_off(const panel_config_t *config)
{
    return all_off(config->sig, 8) && all_off(config->data, 16) && all_off(config->init_spi, 3) && all_off(config->keys, 6);
}

static bool touch_pins_off(const panel_config_t *config)
{
    return config->touch_sda < 0 && config->touch_scl < 0 && config->touch_int < 0 && config->touch_rst < 0 &&
           config->touch_cs < 0 && config->touch_miso < 0 && config->touch_sck < 0 && config->touch_mosi < 0;
}

static bool rail_pins_off(const panel_config_t *config)
{
    return all_off(config->expander_pins, 7) && all_off(config->expander_bus, 2) && all_off(config->coprocessor_pins, 7) &&
           config->battery[0] < 0 && config->battery[2] < 0 && !config->expander[0] && !config->power_enable[0];
}

/* No pin of any bus, touch, key, expander, coprocessor or battery, and no power rail. */
static bool drives_nothing(const panel_config_t *config)
{
    return bus_pins_off(config) && touch_pins_off(config) && rail_pins_off(config);
}

static void stays_unset(const char *what, const char *why)
{
    panel_config_t config;
    memset(&config, 0x5a, sizeof(config));
    bool started = boots(&config);
    CHECK(!started && s_display_calls == 0 && s_coprocessor_calls == 0 && s_outputs_calls == 0 && s_console_calls == 1 && s_wait_calls == 1 &&
          !strcmp(s_why, why) && !config.id[0] && !config.from_nvs && drives_nothing(&config), what);
    if (strcmp(s_why, why)) {
        printf("        said \"%s\"\n", s_why);
    }
}

static void store_rows(const char *id, int bus, int width, int height, int first_signal)
{
    fake_nvs_reset(), panel_nvs_start();
    fake_nvs_put_str("panelcfg", "id", id);
    fake_nvs_put_i32("panelcfg", "bus", bus);
    fake_nvs_put_i32("panelcfg", "w", width);
    fake_nvs_put_i32("panelcfg", "h", height);
    fake_nvs_put_i32("panelcfg", "s0", first_signal);
}

static void test_nothing_usable_stored(void)
{
    fake_nvs_reset(), panel_nvs_start();
    stays_unset("an empty store is no board", "no stored configuration");
    fake_nvs_put_i32("panelcfg", "w", 400);
    stays_unset("a namespace with no id is no board", "the stored configuration has no id");
    store_rows("", PANEL_BUS_SPI, 400, 300, 12);
    stays_unset("an empty id is no board", "the stored configuration has no id");
    store_rows("x", PANEL_BUS_SPI, 0, 300, 12);
    stays_unset("a stored panel of no width is no board", "the stored configuration has no panel size");
    store_rows("x", PANEL_BUS_SPI, 400, 300, -1);
    stays_unset("a stored panel with no first signal pin is no board", "the stored configuration has no first signal pin");
    store_rows("x", PANEL_BUS_RGB, 480, 480, 18);
    stays_unset("a stored rgb panel with no pixel clock is no board", "the stored configuration has no pixel clock");
    store_rows("x", PANEL_BUS_DSI, 720, 1280, 22);
    stays_unset("a stored dsi panel with no pixel clock is no board", "the stored configuration has no pixel clock");
}

static const struct {
    const char *id;
    panel_bus_t bus;
    const char *line;
} BOARDS[] = {
    {"dis03024h", PANEL_BUS_SPI, "setup id=dis03024h ctrl=ILI9341V bus=spi w=240 h=320 dw=0 sig=14,13,-1,15,2,-1,27 bl_low=0 swap_xy=0 "
        "mirror_x=1 mirror_y=0 bgr=1 swap_bytes=0 invert=0 tctrl=XPT2046 tcs=33 tmiso=12 dmm=61 shape=rect"},
    {"esp32-4848s040c", PANEL_BUS_RGB, "setup id=esp32-4848s040c ctrl=ST7701 bus=rgb w=480 h=480 dw=16 sig=18,17,16,21,38,-1,-1 "
        "data=4,5,6,7,15,8,20,3,46,9,10,11,12,13,14,0 bl_low=0 swap_xy=0 mirror_x=0 mirror_y=0 bgr=0 swap_bytes=0 invert=0 tsda=19 "
        "tscl=45 tctrl=GT911 dmm=102 shape=rect rgb=12500000,8,50,10,8,20,10,0 rgbrst=1 bb=0 ispi=39,48,47"},
    {"waveshare-p4-7b", PANEL_BUS_DSI, "setup id=waveshare-p4-7b ctrl=EK79007 bus=dsi w=1024 h=600 dw=0 sig=33,32,-1,-1,-1,-1,-1 bl_low=1 "
        "swap_xy=0 mirror_x=0 mirror_y=0 bgr=0 swap_bytes=0 invert=0 tsda=7 tscl=8 tctrl=GT911 wmm=155 hmm=86 dmm=178 pxa=1048 "
        "rotm=180 shape=rect rgb=52000000,10,160,160,1,23,12,0 dsi=2,1000,3,2500 sdio=18,19,14,15,16,17,54"},
    {"m5stack-tab5", PANEL_BUS_DSI, TAB5_LINE},
    {"jc3248w535", PANEL_BUS_QSPI, "setup id=jc3248w535 ctrl=AXS15231B bus=qspi w=320 h=480 dw=0 sig=47,21,48,40,39,45,-1,1 bl_low=0 "
        "swap_xy=0 mirror_x=0 mirror_y=0 bgr=0 swap_bytes=0 invert=0 tsda=-1 tscl=-1"},
    {"dlc35010r", PANEL_BUS_I80, "setup id=dlc35010r ctrl=ILI9488 bus=i80 w=480 h=320 dw=16 sig=18,48,45,-1,-1,46,-1 "
        "data=47,21,14,13,12,11,10,9,3,8,16,15,7,6,5,4 bl_low=0 swap_xy=1 mirror_x=0 mirror_y=1 bgr=1 swap_bytes=0 invert=0 tsda=38 "
        "tscl=39 tctrl=FT6236/FT5x06 dmm=89 shape=rect"},
    {"trmnl-og-75", PANEL_BUS_SPI, "setup id=trmnl-og-75 ctrl=UC8179 bus=spi w=800 h=480 dw=0 sig=7,9,-1,44,10,38,-1,4 bl_low=0 swap_xy=0 "
        "mirror_x=0 mirror_y=0 bgr=0 swap_bytes=0 invert=0 wmm=163 hmm=98 dmm=190 shape=rect keys=2,3,5 pwr=43:1"},
};

static void test_stored_boards_start(void)
{
    for (size_t board = 0; board < sizeof(BOARDS) / sizeof(BOARDS[0]); board++) {
        char line[SETUP_LINE_MAX], what[96];
        panel_config_t config;
        fake_nvs_reset(), panel_nvs_start();
        snprintf(line, sizeof(line), "%s", BOARDS[board].line);
        dispatch(line);
        bool started = boots(&config);
        snprintf(what, sizeof(what), "%s: the stored line starts that board and no wait", BOARDS[board].id);
        CHECK(started && s_wait_calls == 0 && s_display_calls == 1 && s_coprocessor_calls == 1 && s_outputs_calls == 1 && s_outputs_at_display == 1 && s_console_calls == 1 &&
              !strcmp(s_started.id, BOARDS[board].id) && s_started.bus == BOARDS[board].bus && s_started.from_nvs &&
              !s_started.unset_why, what);
    }
}

static void test_exact_values_survive(void)
{
    char line[SETUP_LINE_MAX];
    panel_config_t config;
    fake_nvs_reset(), panel_nvs_start();
    snprintf(line, sizeof(line), "%s", TAB5_LINE);
    dispatch(line);
    CHECK(boots(&config) && s_started.width == 720 && s_started.height == 1280 && s_started.sig[1] == 22 && s_started.dsi_lanes == 2 &&
          s_started.dsi_lane_mbps == 1000 && s_started.rgb.pclk_hz == 70000000 && s_started.coprocessor_pins[6] == 15 &&
          s_started.touch_sda == 31 && !strcmp(s_started.expander, "PI4IOE5V6408") && s_started.expander_address == 67,
          "the Tab5 line reads back field for field");
}

/* What the P4 image used to compile in for the Waveshare 7B, field for field, now stored from the line its board file generates. */
static void dpi_timing_and_touch_survive(void);

static void test_wide_dsi_line_stores_the_old_default(void)
{
    char line[SETUP_LINE_MAX];
    panel_config_t config;
    fake_nvs_reset(), panel_nvs_start();
    snprintf(line, sizeof(line), "%s", BOARDS[2].line);
    dispatch(line);
    CHECK(boots(&config) && !strcmp(s_started.controller, "EK79007") && s_started.bus == PANEL_BUS_DSI && s_started.sig[0] == 33 &&
          s_started.sig[1] == 32 && s_started.backlight_active_low && s_started.dsi_lanes == 2 && s_started.dsi_lane_mbps == 1000 &&
          s_started.dsi_ldo_chan == 3 && s_started.dsi_ldo_mv == 2500 && s_started.rotation == 180 && s_started.rotation_mount == 180,
          "the 7B's link, pins and 180 degree mounting are the ones the image carried");
    dpi_timing_and_touch_survive();
}

static void dpi_timing_and_touch_survive(void)
{
    CHECK(s_started.rgb.pclk_hz == 52000000 && s_started.rgb.hpw == 10 && s_started.rgb.hbp == 160 && s_started.rgb.hfp == 160 &&
          s_started.rgb.vpw == 1 && s_started.rgb.vbp == 23 && s_started.rgb.vfp == 12 && s_started.touch_sda == 7 && s_started.touch_scl == 8 &&
          !strcmp(s_started.touch_controller, "GT911") && s_started.width_mm == 155 && s_started.height_mm == 86 &&
          s_started.diagonal_mm == 178 && s_started.pixel_aspect == 1048 && !strcmp(s_started.shape, "rect"),
          "and so are its DPI timing, touch and size");
}

static int lines_saying(const char *text, const char *needle)
{
    int found = 0;
    for (const char *at = strstr(text, needle); at; at = strstr(at + 1, needle)) {
        found++;
    }
    return found;
}

/* The host's driver thread cannot wait for ever, so the wait returns here; the task it started goes on saying. */
static void test_unset_report_repeats(void)
{
    static char said[8192];
    fflush(stdout);
    FILE *capture = tmpfile(), *out = stdout;
    stdout = capture;
    fake_nvs_reset(), panel_nvs_start();
    panel_setup_start(NULL);
    panel_setup_wait("no stored configuration");
    host_task_pump();
    for (int minute = 0; minute < 10; minute++) {
        host_clock_advance_us(60LL * 1000 * 1000);
        host_task_pump();
    }
    fflush(capture);
    stdout = out;
    rewind(capture);
    said[fread(said, 1, sizeof(said) - 1, capture)] = '\0';
    fclose(capture);
    CHECK(lines_saying(said, "{\"t\":\"needcfg\",\"why\":\"no stored configuration\"") >= 10, "needcfg is said at once and again, ten minutes on");
    CHECK(!strstr(said, "timeout") && !strstr(said, "wait_s") && !strstr(said, "compiled"), "and no line speaks of a wait that ends or a board compiled in");
}

static int s_link_calls, s_linked[7];
static bool s_link_answers;
static bool note_link(const int pins[7])
{
    s_link_calls++;
    memcpy(s_linked, pins, sizeof(s_linked));
    return s_link_answers;
}

/* @req HW-88. Stores `line`, loads it back as the boot would and brings the coprocessor up on a spy link. */
static bool brings_up(const char *line, const char **why)
{
    char copy[SETUP_LINE_MAX];
    panel_config_t config;
    fake_nvs_reset(), panel_nvs_start();
    snprintf(copy, sizeof(copy), "%s", line);
    dispatch(copy);
    s_link_calls = 0;
    s_link_answers = true;
    *why = NULL;
    return boots(&config) && panel_coprocessor_bring_up(&s_started, note_link, why);
}

static void test_coprocessor_needs_stated_pins(void)
{
    static const int TAB5_PINS[7] = {12, 13, 11, 10, 9, 8, 15}, SEVEN_B_PINS[7] = {18, 19, 14, 15, 16, 17, 54};
    const char *why;
    char bare[SETUP_LINE_MAX];
    const char *at;

    CHECK(brings_up(TAB5_LINE, &why) && s_link_calls == 1 && !memcmp(s_linked, TAB5_PINS, sizeof(TAB5_PINS)) && !why,
          "the Tab5's line sdio=12,13,11,10,9,8,15 reaches the link as stated");
    CHECK(brings_up(BOARDS[2].line, &why) && s_link_calls == 1 && !memcmp(s_linked, SEVEN_B_PINS, sizeof(SEVEN_B_PINS)),
          "the 7B's line sdio=18,19,14,15,16,17,54 reaches the link as stated");

    snprintf(bare, sizeof(bare), "%s", BOARDS[2].line);
    at = strstr(bare, " sdio=");
    CHECK(at != NULL, "the 7B's line carries sdio= to remove");
    memmove((char *) at, strchr(at + 1, ' ') ? strchr(at + 1, ' ') : "", strlen(at) + 1);
    CHECK(!strstr(bare, "sdio="), "the 7B's line without sdio=");
    CHECK(!brings_up(bare, &why) && s_link_calls == 0 && why && strstr(why, "sdio="),
          "a stored P4 board without sdio= makes no SDIO call and says why");

    CHECK(brings_up(BOARDS[2].line, &why), "the 7B again");
    s_started.coprocessor_pins[6] = -1;
    CHECK(!panel_coprocessor_bring_up(&s_started, note_link, &why) && s_link_calls == 1, "a missing reset pin alone starts nothing");

    s_link_answers = false;
    s_started.coprocessor_pins[6] = 54;
    CHECK(!panel_coprocessor_bring_up(&s_started, note_link, &why) && strstr(why, "did not answer"), "a link that fails is reported");
}

int main(void)
{
    test_nothing_usable_stored();
    test_stored_boards_start();
    test_exact_values_survive();
    test_wide_dsi_line_stores_the_old_default();
    test_coprocessor_needs_stated_pins();
    test_display_does_not_start();
    test_what_is_no_display_try();
    test_display_not_tried_again();
    test_unset_report_repeats();
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
