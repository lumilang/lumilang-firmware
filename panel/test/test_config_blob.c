/* @req DEV-46 @req DEV-29 @req HW-73 @req DEV-21
 * The configuration blob against the real panel_config.c on the fake NVS: keys move in unchanged and go once
 * confirmed, a power cut after any write leaves a whole configuration, a bad blob boots panelprev or no board,
 * `setup restore` still swaps, and NVS that cannot start is erased once or left down, never aborted on. Built by the CI step in 040-dma-chunking.part; redcheck_config_blob.py breaks it.
 */
#include <stdlib.h>

#ifndef PANEL_CONFIG_SOURCE
#define PANEL_CONFIG_SOURCE "../main/panel_config.c"
#endif
#include PANEL_CONFIG_SOURCE
#include "fake_nvs_big.c"
#include "platform.h"
#include "config_host.h"

esp_log_level_t host_log_level = ESP_LOG_ERROR;   /* the shim's log gate: only what fails is shown */

static bool s_unconfirmed;
bool panel_ota_unconfirmed(void) { return s_unconfirmed; }

static int s_failures;

static void check(bool ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    s_failures += !ok;
}

/* The image before #2482's own NVS rows for the TRMNL (fixtures/trmnl_before_2482.tsv): key, type, value. */
static int read_rows(char rows[][3][96], int capacity)
{
    int count = 0;
    char row[512];
    FILE *file = fopen("fixtures/trmnl_before_2482.tsv", "r");
    while (file && count < capacity && fgets(row, sizeof(row), file)) {
        row[strcspn(row, "\n")] = 0;
        char *key = strchr(row, '\t'), *type = key ? strchr(key + 1, '\t') : NULL;
        char *value = type ? strchr(type + 1, '\t') : NULL;
        if (value && key - row == (long) strlen(NS) && !strncmp(row, NS, strlen(NS))) {
            *key++ = *type++ = *value++ = 0;
            snprintf(rows[count][0], sizeof(rows[0][0]), "%s", key);
            snprintf(rows[count][1], sizeof(rows[0][1]), "%s", type);
            snprintf(rows[count][2], sizeof(rows[0][2]), "%s", value);
            count++;
        }
    }
    if (file) {
        fclose(file);
    }
    return count;
}

/* Those rows in `space`, in file order or reversed; panelprev's copy is another board: its id and first signal changed. */
static void load_rows(const char *space, bool reversed)
{
    static char rows[160][3][96];
    int count = read_rows(rows, 160);
    bool previous = !strcmp(space, PREV_NS);
    for (int index = 0; index < count; index++) {
        char (*at)[96] = rows[reversed ? count - 1 - index : index];
        if (!strcmp(at[1], "str")) {
            fake_nvs_put_str(space, at[0], previous && !strcmp(at[0], "id") ? "trmnl-before" : at[2]);
        } else if (!strcmp(at[1], "i32")) {
            fake_nvs_put_i32(space, at[0], previous && !strcmp(at[0], "s0") ? 8 : atoi(at[2]));
        } else {
            fake_nvs_put_u8(space, at[0], (uint8_t) atoi(at[2]));
        }
    }
}

/* A board the previous image set up twice: both namespaces key by key, an e-paper strike counted. */
static void old_image_wrote(bool reversed)
{
    fake_nvs_reset();
    load_rows(NS, reversed);
    load_rows(PREV_NS, reversed);
    fake_nvs_put_u8(NS, STRIKE_KEY, 2);
    s_unconfirmed = false;
    nvs_flash_init();
}

static bool same(const panel_config_t *one, const panel_config_t *other)
{
    return !memcmp(one, other, sizeof(*one));
}

static bool reads_as(const char *space, const panel_config_t *want)
{
    panel_config_t got;
    nvs_flash_init();
    return read_ns(space, &got) == ESP_OK && same(&got, want);
}

/* What main's image reads: the keys one by one, the blob unseen. */
static esp_err_t older_image_reads(const char *space, panel_config_t *out)
{
    config_source_t source = {0};
    memset(out, 0, sizeof(*out));
    nvs_flash_init();
    if (nvs_open(space, NVS_READONLY, &source.handle) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t got = read_fields(&source, out);
    nvs_close(source.handle);
    return got;
}

static panel_config_t s_current, s_previous;

static void remember_before(void)
{
    old_image_wrote(false);
    nvs_flash_init();
    read_ns(NS, &s_current);
    read_ns(PREV_NS, &s_previous);
}

static void update_moves_every_key(void)
{
    panel_config_t older;
    printf("an update moves each namespace into its blob\n");
    remember_before();
    int keys_before = fake_nvs_count(NS);
    s_unconfirmed = true;
    panel_config_settle();
    size_t size = 0;
    check(fake_nvs_blob(NS, BLOB_KEY, &size) && fake_nvs_blob(PREV_NS, BLOB_KEY, &size), "both namespaces have their blob");
    check(reads_as(NS, &s_current) && reads_as(PREV_NS, &s_previous), "and read back every value they had");
    check(older_image_reads(NS, &older) == ESP_OK && same(&older, &s_current),
          "on probation the keys stay: a rollback boots the configuration it had");
    s_unconfirmed = false;
    panel_config_settle();
    check(fake_nvs_count(NS) == 2 && fake_nvs_count(PREV_NS) == 1 && fake_nvs_has(NS, STRIKE_KEY),
          "confirmed, only the blobs and the strike count are left");
    printf("        panelcfg %d keys -> %d, blob %zu bytes\n", keys_before, fake_nvs_count(NS), size);
    check(reads_as(NS, &s_current) && reads_as(PREV_NS, &s_previous), "and every value is still there");
    check(older_image_reads(NS, &older) == ESP_ERR_INVALID_STATE, "an older image booted now finds no id: not set up");

    old_image_wrote(false);
    fake_nvs_corrupt_next_blob();
    panel_config_settle();
    check(fake_nvs_count(NS) == 113 && older_image_reads(NS, &older) == ESP_OK && same(&older, &s_current),
          "a blob that does not read back as written leaves every key");
    panel_config_settle();
    check(fake_nvs_count(NS) == 2 && reads_as(NS, &s_current), "and the next boot moves them");

    fake_nvs_reset();
    fake_nvs_put_str(NS, "id", "nm-epd-420");
    fake_nvs_put_i32(NS, "w", 400);
    nvs_flash_init();
    panel_config_settle();
    nvs_flash_init();
    config_source_t source;
    bool absent = source_open(NS, &source) == ESP_OK && source.records && !number_stored(&source, "k0");
    source_close(&source);
    check(absent, "a key the old image never wrote (k0) stays absent: the board file still decides");
}

/* After a cut and a restart: both namespaces whole, and a corrupted blob never uncovers half the keys. */
static bool whole_after_cut(void)
{
    fake_nvs_restart();
    bool whole = reads_as(NS, &s_current) && reads_as(PREV_NS, &s_previous);
    size_t size = 0;
    uint8_t *blob = fake_nvs_blob(NS, BLOB_KEY, &size);
    if (blob && size > BLOB_HEADER) {
        panel_config_t got;
        blob[size - 1] ^= 0xFF;
        esp_err_t read = read_ns(NS, &got);
        whole = whole && (read != ESP_OK || same(&got, &s_current));
        blob[size - 1] ^= 0xFF;
    }
    return whole;
}

static void cut_while_moving(bool reversed, const char *what)
{
    int cuts = 0, failures = 0;
    printf("%s\n", what);
    remember_before();
    for (int writes = 0;; writes++) {
        old_image_wrote(reversed);
        fake_nvs_cut_after(writes);
        panel_config_settle();
        bool cut = fake_nvs_was_cut();
        failures += !whole_after_cut();
        panel_config_settle();
        failures += !(fake_nvs_count(NS) == 2 && reads_as(NS, &s_current) && reads_as(PREV_NS, &s_previous));
        if (!cut) {
            break;
        }
        cuts++;
    }
    printf("        %d cut points\n", cuts);
    check(cuts > 4 && failures == 0, "a cut after any write, then a corrupt blob, never reads a mix; the next boot finishes");
}

static void set_up_twice(panel_config_t *line)
{
    old_image_wrote(false);
    panel_config_settle();
    *line = s_current;
    snprintf(line->id, sizeof(line->id), "%s", "trmnl-line");
    line->sig[0] = 21;
}

static int which(const panel_config_t *read, const panel_config_t *const *candidates, int count)
{
    for (int index = 0; index < count; index++) {
        if (same(read, candidates[index])) {
            return index;
        }
    }
    return -1;
}

/* 1 untouched, 2 kept from 1, 3 line in, 4 line in twice, 5 restored; 0 is no whole pair. */
static int state_of(const panel_config_t *line)
{
    panel_config_t current, previous;
    fake_nvs_restart();
    nvs_flash_init();
    if (read_ns(NS, &current) != ESP_OK || read_ns(PREV_NS, &previous) != ESP_OK) {
        return 0;
    }
    const panel_config_t *now[] = {&s_current, line}, *before[] = {&s_previous, &s_current, line};
    static const int states[2][3] = {{1, 2, 5}, {0, 3, 4}};
    int now_at = which(&current, now, 2), before_at = which(&previous, before, 3);
    return now_at < 0 || before_at < 0 ? 0 : states[now_at][before_at];
}

static void cut_while_keeping_and_restoring(void)
{
    panel_config_t line;
    char id[32];
    int cuts = 0, failures = 0;
    printf("a setup line kept, then restored, with a cut after each write\n");
    remember_before();
    for (int writes = 0;; writes++, cuts++) {
        set_up_twice(&line);
        fake_nvs_cut_after(writes);
        panel_config_keep_previous();
        panel_config_store(&line);
        bool cut = fake_nvs_was_cut();
        int state = state_of(&line);
        failures += state != 1 && state != 2 && state != 3;
        if (!cut) {
            break;
        }
    }
    for (int writes = 0;; writes++, cuts++) {
        set_up_twice(&line);
        panel_config_keep_previous();
        panel_config_store(&line);
        fake_nvs_cut_after(writes);
        panel_config_restore(id, sizeof(id));
        bool cut = fake_nvs_was_cut();
        int state = state_of(&line);
        failures += state != 3 && state != 4 && state != 5;
        if (!cut) {
            break;
        }
    }
    printf("        %d cut points\n", cuts);
    check(failures == 0, "each cut leaves the configuration before or after the step, never none or a mix");
}

static void restore_swaps(void)
{
    panel_config_t line, loaded;
    char id[32];
    printf("setup restore after the update\n");
    remember_before();
    set_up_twice(&line);
    panel_config_keep_previous();
    panel_config_store(&line);
    check(panel_config_restore(id, sizeof(id)) == ESP_OK && !strcmp(id, s_current.id) && reads_as(NS, &s_current) &&
          reads_as(PREV_NS, &line), "restore brings the previous configuration back");
    check(panel_config_restore(id, sizeof(id)) == ESP_OK && reads_as(NS, &line), "and a second restore undoes it");
    check(panel_config_load(&loaded) == ESP_OK && !strcmp(loaded.id, "trmnl-line"), "the boot loads it");
}

static void unreadable_blob_falls_back(void)
{
    panel_config_t loaded;
    size_t size = 0;
    printf("a blob that cannot be read\n");
    remember_before();
    panel_config_settle();
    fake_nvs_blob(NS, BLOB_KEY, &size)[size - 2] ^= 0x01;
    check(panel_config_load(&loaded) == ESP_OK && same(&loaded, &s_previous), "a bad CRC boots panelprev");
    fake_nvs_blob(NS, BLOB_KEY, &size)[size - 2] ^= 0x01;
    fake_nvs_blob(NS, BLOB_KEY, &size)[0] = BLOB_VERSION + 1;
    check(panel_config_load(&loaded) == ESP_OK && same(&loaded, &s_previous), "so does a version this image does not know");
    fake_nvs_blob(PREV_NS, BLOB_KEY, &size)[size - 1] ^= 0x01;
    check(panel_config_load(&loaded) == ESP_ERR_INVALID_VERSION && loaded.unset_why &&
          !strcmp(loaded.unset_why, "the stored configuration is unreadable") && loaded.sig[0] == -1,
          "with panelprev unreadable too, no board, and needcfg says why");
    uint8_t kept[2048];
    uint8_t *previous = fake_nvs_blob(PREV_NS, BLOB_KEY, &size);
    size_t kept_size = size;
    memcpy(kept, previous, size);
    panel_config_keep_previous();
    previous = fake_nvs_blob(PREV_NS, BLOB_KEY, &size);
    check(previous && size == kept_size && !memcmp(previous, kept, size), "a setup line then leaves panelprev as it was");

    old_image_wrote(false);
    s_unconfirmed = true;
    panel_config_settle();
    fake_nvs_blob(NS, BLOB_KEY, &size)[size - 1] ^= 0x01;
    check(reads_as(NS, &s_current), "on probation a bad blob reads the keys it came from");
}

/* @req HW-46. EPDVARIANT rewrites `epd` alone, and the strikes start again. */
static void variant_rewrites_one_record(void)
{
    panel_config_t declared, loaded;
    char option[4];
    printf("the e-paper variant over the blob\n");
    remember_before();
    declared = s_current;
    snprintf(declared.epd, sizeof(declared.epd), "%s", "proven");
    snprintf(declared.epd_opt, sizeof(declared.epd_opt), "%s", "bwr");
    panel_config_store(&declared);
    fake_nvs_put_u8(NS, STRIKE_KEY, 2);
    check(!panel_epd_tri(option, sizeof(option)) && panel_epd_set("tricolour") == ESP_OK && panel_epd_tri(option, sizeof(option)) &&
          !strcmp(option, "bwr"), "tricolour is set and read back");
    snprintf(declared.epd, sizeof(declared.epd), "%s", "tricolour");
    check(reads_as(NS, &declared) && !fake_nvs_has(NS, STRIKE_KEY), "nothing else moved, and the strikes start again");
    size_t size = 0;
    fake_nvs_blob(NS, BLOB_KEY, &size)[size - 1] ^= 0x01;
    check(panel_epd_set("proven") != ESP_OK && panel_config_load(&loaded) == ESP_OK && same(&loaded, &s_previous),
          "over an unreadable blob it refuses, and panelprev still boots");
}

static char s_said[160];
static bool s_broker_takes;

static bool say(const char *line)
{
    snprintf(s_said, sizeof(s_said), "%s", line);
    return s_broker_takes;
}

static const uint8_t IDENT_KEY[121] = {0x30, 0x77, 0x02, 0x01, 0x01};

/* A board set up twice, on a network and with a broker id, whose NVS then answers `answer`; how often the start erased. */
static esp_err_t start_on(esp_err_t answer, bool erase_clears, int *erases)
{
    nvs_handle_t handle;
    remember_before();
    nvs_open("wifi", NVS_READWRITE, &handle), nvs_set_str(handle, "ssid", "Bench Net"), nvs_set_str(handle, "pass", "bench-pass"), nvs_close(handle);
    nvs_open("ident", NVS_READWRITE, &handle), nvs_set_blob(handle, "key", IDENT_KEY, sizeof(IDENT_KEY)), nvs_close(handle);
    fake_nvs_restart();
    fake_nvs_flash_fail(answer, erase_clears);
    int before = fake_nvs_erased();
    esp_err_t started = panel_nvs_start();
    *erases = fake_nvs_erased() - before;
    return started;
}

/* Whether Wi-Fi and the identity's key read back as start_on() stored them. */
static bool network_kept(void)
{
    nvs_handle_t handle;
    char ssid[32] = "";
    uint8_t key[sizeof(IDENT_KEY)] = {0};
    size_t ssid_length = sizeof(ssid), key_length = sizeof(key);
    bool wifi = nvs_open("wifi", NVS_READONLY, &handle) == ESP_OK && nvs_get_str(handle, "ssid", ssid, &ssid_length) == ESP_OK;
    if (wifi) {
        nvs_close(handle);
    }
    bool ident = nvs_open("ident", NVS_READONLY, &handle) == ESP_OK && nvs_get_blob(handle, "key", key, &key_length) == ESP_OK;
    if (ident) {
        nvs_close(handle);
    }
    return wifi && !strcmp(ssid, "Bench Net") && ident && key_length == sizeof(key) && !memcmp(key, IDENT_KEY, sizeof(key));
}

/* @req DEV-21. The two recoverable answers: one erase, Wi-Fi and identity back where readable, said until a broker takes it. */
static void recoverable_answer_erases_once_and_reports_it(esp_err_t answer, const char *name, bool readable)
{
    panel_config_t loaded;
    bool kept = !readable;
    int erases = 0;
    printf("NVS answering %s\n", name);
    check(start_on(answer, true, &erases) == ESP_OK && erases == 1 && panel_nvs_error() == ESP_OK, "erased once, and it starts");
    check(panel_config_load(&loaded) == ESP_ERR_NOT_FOUND && loaded.sig[0] == -1, "the configuration is gone: not set up");
    check(network_kept() == readable, readable ? "Wi-Fi and the identity are written back" : "Wi-Fi and the identity could not be read");
    check(panel_nvs_erased(&kept) == answer && kept == readable, "health names the erase and whether they were kept");
    fake_nvs_restart();
    erases = fake_nvs_erased();
    check(panel_nvs_start() == ESP_OK && fake_nvs_erased() == erases && panel_nvs_erased(&kept) == answer,
          "a restart erases nothing more, and still says it");
    s_said[0] = 0, s_broker_takes = false;
    panel_nvs_publish(say);
    check(strstr(s_said, name) && strstr(s_said, readable ? "written back" : "could not be read"), "the next connection names the erase");
    s_said[0] = 0, s_broker_takes = true;
    panel_nvs_publish(say);
    check(strstr(s_said, name) != NULL, "refused, it is said again");
    s_said[0] = 0;
    panel_nvs_publish(say);
    fake_nvs_restart();
    panel_nvs_start();
    panel_nvs_publish(say);
    check(!s_said[0] && panel_nvs_erased(&kept) == ESP_OK, "taken, never again, after a restart too");
}

/* @req DEV-21. Any other answer, or one an erase does not cure: NVS stays down and nothing aborts. */
static void unusable_answer_leaves_the_panel_running(esp_err_t answer, bool erase_clears, int erases_expected, const char *what)
{
    panel_config_t loaded;
    char id[32];
    int erases = 0;
    printf("NVS that stays down: %s\n", what);
    check(start_on(answer, erase_clears, &erases) == answer && panel_nvs_error() == answer && erases == erases_expected,
          "the start returns the answer, erasing only a recoverable one");
    check(panel_config_load(&loaded) == answer && loaded.unset_why && strstr(loaded.unset_why, "NVS") && loaded.sig[0] == -1,
          "the board boots not set up, needcfg naming NVS");
    check(panel_config_store(&s_current) != ESP_OK && panel_config_keep_previous() != ESP_OK, "a setup line is refused, not stored");
    check(panel_config_restore(id, sizeof(id)) == answer, "restore says why");
    s_said[0] = 0, s_broker_takes = true;
    panel_nvs_publish(say);
    check(!s_said[0], "no erase is reported");
}

/* @req DEV-46. Every field through the blob unchanged, and what each reads back as when no key was ever written. */
static void every_field_round_trips_and_defaults(void)
{
    panel_config_t line, want;
    size_t size;
    memset(&line, 0, sizeof(line));
    int *numbers[] = {&line.width, &line.height, &line.data_width, &line.rotation, &line.rotation_mount, &line.madctl,
                      &line.touch_sda, &line.touch_scl, &line.touch_rst, &line.touch_int, &line.touch_addr, &line.touch_cs,
                      &line.touch_miso, &line.touch_sck, &line.touch_mosi, &line.width_mm, &line.height_mm, &line.diagonal_mm, &line.pixel_aspect,
                      &line.backlight_pwm_hz, &line.rgb.pclk_hz, &line.rgb.hpw, &line.rgb.hbp, &line.rgb.hfp, &line.rgb.vpw,
                      &line.rgb.vbp, &line.rgb.vfp, &line.rgb.bb_lines, &line.dsi_lanes, &line.dsi_lane_mbps,
                      &line.dsi_ldo_chan, &line.dsi_ldo_mv, &line.gap_x, &line.gap_y, &line.expander_address,
                      &line.expander_low, &line.expander_pull_up};
    static const int widths[] = {1, -2, 127, -128, 300, -300, 40000, -40000, 9000000, -9000000, INT32_MIN, INT32_MAX};
    for (size_t at = 0; at < sizeof(numbers) / sizeof(*numbers); at++) {
        *numbers[at] = widths[at % 12] + (int) at;
    }
    int *lists[] = {line.sig, line.data, line.touch_calibration, line.init_spi, line.keys, line.expander_bus,
                    line.expander_pins, line.coprocessor_pins, line.battery};
    static const int counts[] = {8, 16, 5, 3, 6, 2, 7, 7, 4};
    for (int list = 0; list < 9; list++) {
        for (int item = 0; item < counts[list]; item++) {
            lists[list][item] = 50 * list + item + 1;
        }
    }
    bool *flags[] = {&line.backlight_active_low, &line.swap_xy, &line.mirror_x, &line.mirror_y, &line.bgr, &line.swap_bytes,
                     &line.invert, &line.rgb.hsync_idle_low, &line.rgb.vsync_idle_low, &line.rgb.de_idle_high,
                     &line.rgb.pclk_neg, &line.rgb.restart_vsync, &line.touch_swap_axes, &line.touch_mirror_x,
                     &line.touch_mirror_y};
    for (size_t flag = 0; flag < sizeof(flags) / sizeof(*flags); flag++) {
        *flags[flag] = true;
    }
    line.bus = PANEL_BUS_QSPI;
    strcpy(line.id, "m5stack-tab5"), strcpy(line.controller, "st7701"), strcpy(line.rotate_by, "madctl");
    strcpy(line.touch_controller, "gt911"), strcpy(line.shape, "round"), strcpy(line.pixel_by, "ppa");
    strcpy(line.dsi_copy, "cpu"), strcpy(line.expander, "tca9554"), strcpy(line.src, "page");
    strcpy(line.epd, "tricolour"), strcpy(line.epd_opt, "1");
    strcpy(line.expander_holds, "0x20:1:0"), strcpy(line.power_enable, "4:1"), strcpy(line.charge_holds, "0x44:7:1");
    line.from_nvs = true;
    fake_nvs_reset();
    nvs_flash_init();
    s_unconfirmed = false;
    check(panel_config_store(&line) == ESP_OK && reads_as(NS, &line), "every field comes back from the blob as stored");

    fake_nvs_reset();
    fake_nvs_put_str(NS, "id", "nm-epd-420");
    fake_nvs_put_i32(NS, "w", 400), fake_nvs_put_i32(NS, "h", 300), fake_nvs_put_i32(NS, "s0", 5);
    fake_nvs_put_i32(NS, "rotm", 90);
    nvs_flash_init();
    blank(&want);
    strcpy(want.id, "nm-epd-420");
    want.width = 400, want.height = 300, want.sig[0] = 5, want.rotation_mount = want.rotation = 90;
    want.bus = PANEL_BUS_I80, want.expander_low = BOARD_IO_EXPANDER_LOW_DEFAULT, want.from_nvs = true;
    want.keys[0] = 45, want.keys[1] = 0;   /* the board file's (board_keys.h): no k0 stored */
    strcpy(want.parts, "aht20:39.38:0x38:-:40:1");   /* the same, @req HW-172 @req DEV-67 */
    check(reads_as(NS, &want), "a key never written reads its default: rot as mounted, bat -1,0,-1,0, the board file's keys and parts");
    panel_config_settle();
    check(fake_nvs_blob(NS, BLOB_KEY, &size) && reads_as(NS, &want), "and the same from the blob it moved into");
}

/* @req HW-186. A stored chg= keeps a pin its board file marks and loses any other, whole and said. */
static void stored_charge_holds_need_a_marked_pin(void)
{
    panel_config_t got;
    static const char *const STORED[] = {"0x44:7:1,0x44:5:0", "0x44:0:1", "0x44:7:1,0x44:0:1"};
    static const bool KEPT[] = {true, false, false};
    for (size_t stored = 0; stored < sizeof STORED / sizeof STORED[0]; stored++) {
        fake_nvs_reset();
        fake_nvs_put_str(NS, "id", "m5stack-tab5");
        fake_nvs_put_i32(NS, "w", 720), fake_nvs_put_i32(NS, "h", 1280), fake_nvs_put_i32(NS, "s0", -1);
        fake_nvs_put_str(NS, "chg", STORED[stored]);
        nvs_flash_init();
        check(read_ns(NS, &got) == ESP_OK && (KEPT[stored] ? !strcmp(got.charge_holds, STORED[stored]) : !got.charge_holds[0]),
              KEPT[stored] ? "a stored chg of the Tab5's switches is read" : "a stored chg with a pin no board file marks is dropped");
    }
}

/* The preferences namespace: what nothing stored answers, what a store then a load gives back, and that a store reports
 * an NVS that will not open. Pinned on the code before the stores shared one helper, then kept. */
static void preferences_round_trip(void)
{
    char navigation[16];
    bool fps = true;
    fake_nvs_reset();
    nvs_flash_init();
    panel_pref_nav_load(navigation, sizeof navigation);
    check(!strcmp(navigation, "gesture"), "navigation: gesture when nothing is stored");
    check(panel_pref_nav_store("buttons") == ESP_OK && fake_nvs_has(PREFS_NS, "nav"), "navigation: a store is written");
    panel_pref_nav_load(navigation, sizeof navigation);
    check(!strcmp(navigation, "buttons"), "navigation: and read back");
    panel_pref_fps_load(&fps);
    check(!fps, "fps chart: off when nothing is stored");
    check(panel_pref_fps_store(true) == ESP_OK, "fps chart: on is stored");
    panel_pref_fps_load(&fps);
    check(fps, "fps chart: and read back");
    check(panel_pref_fps_store(false) == ESP_OK, "fps chart: off is stored");
    panel_pref_fps_load(&fps);
    check(!fps, "fps chart: and read back off");
    check(panel_preference_backlight_load() == 0, "backlight: 0 when nothing is stored");
    check(panel_preference_backlight_store(37) == ESP_OK && panel_preference_backlight_load() == 37, "backlight: 37 round trips");
    check(panel_preference_backlight_store(-5) == ESP_OK && panel_preference_backlight_load() == -5, "backlight: the raw value is kept, the caller judges it");
    fake_nvs_refuse_writes(1);
    check(panel_pref_nav_store("gesture") != ESP_OK, "a store reports a write that was refused");
    fake_nvs_refuse_writes(0);
    panel_pref_nav_load(navigation, sizeof navigation);
    check(!strcmp(navigation, "buttons"), "and the value before it is what is read");
    fake_nvs_restart();
    check(panel_pref_nav_store("gesture") == ESP_ERR_NVS_NOT_INITIALIZED && panel_pref_fps_store(true) == ESP_ERR_NVS_NOT_INITIALIZED
          && panel_preference_backlight_store(1) == ESP_ERR_NVS_NOT_INITIALIZED, "a store reports the open that failed");
    panel_pref_nav_load(navigation, sizeof navigation);
    check(!strcmp(navigation, "gesture"), "and a load with NVS down answers the default");
}

/* A board set up without a shape: a 240x240 GC9A01 is round glass, any other is taken for rectangular. */
static void an_unstated_shape(void)
{
    panel_config_t board = { .width = 240, .height = 240 };
    snprintf(board.controller, sizeof(board.controller), "GC9A01");
    check(!strcmp(panel_shape(&board), "round"), "a 240x240 GC9A01 that states no shape is round");
    snprintf(board.shape, sizeof(board.shape), "rect");
    check(!strcmp(panel_shape(&board), "rect"), "a stated shape wins");
    board.shape[0] = '\0';
    board.width = 320;
    check(!strcmp(panel_shape(&board), "rect"), "another resolution is taken for rectangular");
    board.width = 240;
    snprintf(board.controller, sizeof(board.controller), "ST7789");
    check(!strcmp(panel_shape(&board), "rect"), "another controller is taken for rectangular");
}

int main(void)
{
    an_unstated_shape();
    preferences_round_trip();
    stored_charge_holds_need_a_marked_pin();
    every_field_round_trips_and_defaults();
    update_moves_every_key();
    cut_while_moving(false, "a cut after each write of the move, keys in the order the image wrote them");
    cut_while_moving(true, "the same, keys in the reverse order (ESP-IDF names no order)");
    cut_while_keeping_and_restoring();
    restore_swaps();
    unreadable_blob_falls_back();
    variant_rewrites_one_record();
    recoverable_answer_erases_once_and_reports_it(ESP_ERR_NVS_NO_FREE_PAGES, "ESP_ERR_NVS_NO_FREE_PAGES", true);
    recoverable_answer_erases_once_and_reports_it(ESP_ERR_NVS_NEW_VERSION_FOUND, "ESP_ERR_NVS_NEW_VERSION_FOUND", false);
    unusable_answer_leaves_the_panel_running(ESP_ERR_NVS_NO_FREE_PAGES, false, 1, "an erase does not cure it");
    unusable_answer_leaves_the_panel_running(ESP_ERR_NOT_FOUND, true, 0, "no NVS partition");
    unusable_answer_leaves_the_panel_running(ESP_FAIL, true, 0, "a flash error");
    printf(s_failures ? "%d FAILED\n" : "all passed\n", s_failures);
    return s_failures != 0;
}
