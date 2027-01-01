/* @req WEB-16 @req OTA-3 @req SEC-10 @req DEV-16 @req HW-31 @req DEV-29 @req SEC-24 @req HW-147
 * The serial door against the keep double: `keep`, `wifi` and `setup` (secrets never echoed, straps and flash/PSRAM pins refused, `restore`,
 * parts applied live, `confirm=skip`, `updates=`);
 * said_by() and remote() fail on any MAC. Run by build.yml's "The serial door's keep and Wi-Fi verbs".
 */
#include "../main/panel_setup.c"
#include "../main/screen_confirm.c"
#include "fake_panel_nvs.h"
#include "tab5_line.h"

#include <ctype.h>
#include <pthread.h>
#include <unistd.h>

#include "fakes.h"
#include "platform.h"

void host_timers_run(void);     /* host_shim.c */
void fake_keep_reset(void);   /* fake_cap_keep.c; fake_reset.c calls it */

static int fails;
static const char *s_ident = "certified";
static int s_ident_resets;
const char *cap_ident_state_name(void) { return s_ident; }
esp_err_t cap_ident_reset(void) { s_ident_resets++; s_ident = "none"; return ESP_OK; }
static const uint8_t SELF[5] = {0x30, 0x03, 0x02, 0x01, 0xff};   /* stands for the certificate */
esp_err_t cap_ident_id(char *out)
{
    if (!strcmp(s_ident, "none")) {
        return ESP_ERR_NOT_FOUND;
    }
    strcpy(out, "5cd252fb0ce8932436faf8ccd1040981");
    return ESP_OK;
}
esp_err_t cap_ident_self(uint8_t *out, size_t cap, size_t *len)
{
    if (!strcmp(s_ident, "none")) {
        return ESP_ERR_NOT_FOUND;
    }
    memcpy(out, SELF, cap < sizeof SELF ? cap : sizeof SELF);
    *len = sizeof SELF;
    return ESP_OK;
}
#define CHECK(c, what) do { if (!(c)) { printf("  FAIL  %s\n", what); fails++; } } while (0)

/* ---- what panel_setup.c reaches outside itself ------------------------- */

static char s_ssid[64], s_pass[96];
static int s_wifi_stores, s_restarts;
static esp_err_t s_wifi_store_result = ESP_OK;
bool panel_wifi_have_creds(void) { return s_wifi_stores > 0; }
esp_err_t panel_wifi_store(const char *ssid, const char *pass)
{
    if (s_wifi_store_result != ESP_OK) return s_wifi_store_result;
    strlcpy(s_ssid, ssid, sizeof(s_ssid));
    strlcpy(s_pass, pass, sizeof(s_pass));
    s_wifi_stores++;
    return ESP_OK;
}
void panel_wifi_forget(void) {}

static const panel_wifi_ap_t HEARD[] = {   /* strongest first, as panel_wifi.c hands them over */
    {"Home Net \"5G\"", -41, false, false}, {"Caf\xc3\xa9", -60, true, false}, {"Cellar", -80, false, false},
};
static int s_scans;
bool panel_wifi_scan_start(void) { return ++s_scans < 3; }
bool panel_wifi_scan_busy(void) { return false; }
int panel_wifi_scan_take(panel_wifi_ap_t **rows)
{
    *rows = malloc(sizeof(HEARD));
    memcpy(*rows, HEARD, sizeof(HEARD));
    return (int) (sizeof(HEARD) / sizeof(HEARD[0]));
}

static bool s_no_radio, s_mac_unread;   /* the P4, which has no Wi-Fi of its own; an address the chip does not give */
esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type)
{
    bool wifi = type == ESP_MAC_WIFI_STA || type == ESP_MAC_WIFI_SOFTAP;
    if (s_mac_unread || (wifi && s_no_radio)) {
        return s_mac_unread ? ESP_FAIL : ESP_ERR_NOT_SUPPORTED;   /* mac_addr.c leaves `mac` as it was */
    }
    memset(mac, 0xAB, 6);
    return ESP_OK;
}
void esp_restart(void) {}
static int s_restarts_now;
void panel_restart_planned(void) { s_restarts++; }
void panel_restart_now(void) { s_restarts_now++; }

/* @req DEV-29 @req DEV-67: the sensors as part_attach.c sees them; the VEML7700's opens and closes are counted. */
static int s_light_opens, s_light_closes;
static char s_light_parts[BOARD_IO_PART_TEXT];
void sensor_attach_open(const char *line_parts, board_io_part_chip_t chip, int touch_sda, int touch_scl)
{
    if (chip == BOARD_IO_PART_VEML7700) {
        s_light_opens++;
        snprintf(s_light_parts, sizeof(s_light_parts), "%s@%d,%d", line_parts, touch_sda, touch_scl);
    }
}
void sensor_attach_close(board_io_part_chip_t chip) { s_light_closes += chip == BOARD_IO_PART_VEML7700; }

static panel_config_t s_stored;
static int s_config_stores;
esp_err_t panel_config_store(const panel_config_t *c) { s_stored = *c; s_config_stores++; return ESP_OK; }
/* Like the real one: no id stored means no board and an error. */
esp_err_t panel_config_load(panel_config_t *c)
{
    *c = s_stored;
    return s_stored.id[0] ? ESP_OK : ESP_ERR_NOT_FOUND;
}
esp_err_t panel_config_forget(void) { return ESP_OK; }
/* @req DEV-29: one previous configuration, swapped by restore like the real one. */
static panel_config_t s_prev;
static bool s_prev_kept;
static bool on_trial(void) { return panel_nvs_byte_get("setuprvt", "pend", 0) != 0; }
static int s_confirm_lines;
void panel_confirm_command(char *args) { (void) args; s_confirm_lines++; }
void panel_ota_confirm(void) {}
void panel_ota_confirm_by_hand(char *reply, size_t size) { (void) reply; (void) size; }
void panel_trial_guard_start(int seconds) { (void) seconds; }
void panel_trial_guard_stop(void) {}
void panel_confirm_wake(void) {}
void panel_confirm_restart(void) {}
void panel_setup_mqtt_connected(void) {}
const char *panel_confirm_firmware(void) { return "test"; }
bool panel_ota_unconfirmed(void) { return false; }   /* a USB flash: no probation */
bool panel_ota_source_named(const char *name, update_source_t *source)
{
    static const char *const NAMES[] = {"lumilang", "server", "off"};
    for (int index = 0; name && index < 3; index++) {
        if (!strcmp(name, NAMES[index])) {
            *source = (update_source_t) index;
            return true;
        }
    }
    return false;
}
static update_source_t s_source;   /* panel_ota.c's NVS ota/src */
void panel_ota_source_set(update_source_t source) { s_source = source; }
const char *panel_ota_source_name(void) { return s_source == UPDATE_SOURCE_SERVER ? "server" : s_source == UPDATE_SOURCE_OFF ? "off" : "lumilang"; }
void panel_confirm_random(uint8_t *out, size_t size) { memset(out, 7, size); }
esp_err_t panel_config_keep_previous(void)
{
    s_prev = s_stored;
    s_prev_kept = true;
    return ESP_OK;
}
esp_err_t panel_config_restore(char *id, size_t n)
{
    if (!s_prev_kept) {
        return ESP_ERR_NOT_FOUND;
    }
    panel_config_t t = s_stored;
    s_stored = s_prev;
    s_prev = t;
    strlcpy(id, s_stored.id, n);
    return ESP_OK;
}
esp_err_t panel_config_previous(panel_config_t *config)
{
    *config = s_prev;
    return s_prev_kept && s_prev.id[0] ? ESP_OK : ESP_ERR_NOT_FOUND;
}
esp_err_t panel_config_forget_previous(void)
{
    memset(&s_prev, 0, sizeof(s_prev));
    s_prev_kept = true;
    return ESP_OK;
}
#include "store_stubs.h"

/* ---- driving it --------------------------------------------------------- */

static char s_said[4096];

/* Six hex pairs joined by `separator` start at `at`, and no hex digit follows. */
static bool mac_at(const char *at, char separator)
{
    for (int pair = 0; pair < 6; pair++) {
        const char *cursor = at + pair * 3;
        if (!isxdigit((unsigned char) cursor[0]) || !isxdigit((unsigned char) cursor[1])
            || (pair < 5 && cursor[2] != separator)) {
            return false;
        }
    }
    return !isxdigit((unsigned char) at[17]);
}

/* Whether `text` holds a MAC in print: six hex pairs joined by ':' or '-'. */
static bool has_mac_shape(const char *text)
{
    for (const char *at = text; *at; at++) {
        if ((at == text || !isxdigit((unsigned char) at[-1])) && (mac_at(at, ':') || mac_at(at, '-'))) {
            return true;
        }
    }
    return false;
}

/* Runs `fn` with everything it prints kept in s_said. */
static const char *said_by(void (*fn)(void *), void *arg)
{
    fflush(stdout);
    FILE *cap = tmpfile(), *out = stdout;
    stdout = cap;
    fn(arg);
    fflush(cap);
    stdout = out;
    rewind(cap);
    size_t n = fread(s_said, 1, sizeof(s_said) - 1, cap);
    s_said[n] = '\0';
    fclose(cap);
    CHECK(!has_mac_shape(s_said), "a line the door printed holds a MAC");
    return s_said;
}

static void run_line(void *line) { dispatch(line); }

static const char *door(const char *line)
{
    static char buf[SETUP_LINE_MAX];
    strlcpy(buf, line, sizeof(buf));
    return said_by(run_line, buf);
}

static const char *kept(const char *key, bool *secret)
{
    return fake_keep_peek("mqtt-link", key, secret);
}

/* @req HW-52: the page's gate opens on this line (tools/fpflow.js onHello). */
static void test_hello(void)
{
    const char *said = door("hello");
    CHECK(strstr(said, "{\"t\":\"hello\",\"fwk\":\"panel\",\"fw\":\"") && strstr(said, "\"build\":\"0000000000000000\"}"),
          "hello names the panel firmware and a 16-hex build");
}

static void test_keep(void)
{
    fake_keep_reset();
    const char *said = door("keep secret mqtt-link pass s3cret with space");
    bool secret = false;
    const char *pass = kept("pass", &secret);
    CHECK(strstr(said, "\"ok\":true"), "a secret is stored");
    CHECK(pass && secret && !strcmp(pass, "s3cret with space"),
          "the value is the rest of the line, kept as a secret");
    CHECK(!strstr(said, "s3cret"), "a secret is not echoed");
    said = door("keep get mqtt-link pass");
    CHECK(strstr(said, "ESP_ERR_NOT_ALLOWED") && !strstr(said, "s3cret"), "nor read back");

    said = door("keep set mqtt-link uri mqtt://10.0.0.2:1883");
    CHECK(strstr(said, "\"ok\":true") && kept("uri", NULL)
          && !strcmp(kept("uri", NULL), "mqtt://10.0.0.2:1883"), "a plain value is stored");
    said = door("keep get mqtt-link uri");
    CHECK(strstr(said, "\"value\":\"mqtt://10.0.0.2:1883\""), "and read back");
    door("keep erase mqtt-link uri");
    CHECK(!kept("uri", NULL), "erase removes it");
    static const char *const SECRETS[] = {"uri mqtt://me:s3cret@10.0.0.2:1883", "pass s3cret", "token s3cret"};   /* @req SEC-60 */
    for (size_t index = 0; index < sizeof SECRETS / sizeof SECRETS[0]; index++) {
        char line[96];
        snprintf(line, sizeof line, "keep set mqtt-link %s", SECRETS[index]);
        said = door(line);
        CHECK(strstr(said, "ESP_ERR_NOT_ALLOWED") && !strstr(said, "s3cret"), "a secret is not kept as a readable value");
    }
    CHECK(strstr(door("keep get mqtt-link uri"), "ESP_ERR_NOT_FOUND"), "and says so");

    CHECK(strstr(door("keep set mqtt-link"), "\"t\":\"err\""), "a key is required");
    CHECK(strstr(door("keep set mqtt-link a\"b x"), "\"t\":\"err\""), "a key that is not plain is refused");
    CHECK(strstr(door("keep put mqtt-link uri x"), "\"t\":\"err\""), "an unknown action is refused");
    door("keep secret mqtt-link pass ends in a space ");
    CHECK(!strcmp(kept("pass", NULL), "ends in a space "), "a value keeps its trailing space");
    CHECK(!strstr(door("s3cret-rest-of-a-line"), "s3cret"), "a line that is no verb is not echoed back");
}

/* The generic `keep` takes none of `secret`'s rows: written or erased there, a row kept its name and lost its value. @req SEC-67 */
static void test_secret_rows(void)
{
    fake_keep_reset();
    CHECK(strstr(door("secret set gh api https://api.example.com made-up-1"), "\"ok\":true"), "a secret is stored");
    static const char *const TRIED[] = {"keep secret secret-0 value made-up-2", "keep erase secret-0 value", "keep erase secret-0 app", "keep set secret-0 origin https://evil.example",
                                        "keep set secret-5 app gh", "keep get secret-0 origin"};
    for (size_t index = 0; index < sizeof TRIED / sizeof TRIED[0]; index++) {
        const char *said = door(TRIED[index]);
        CHECK(strstr(said, "ESP_ERR_NOT_ALLOWED") && !strstr(said, "\"ok\""), TRIED[index]);
    }
    char value[CAP_SECRET_VALUE_BYTES] = "";
    CHECK(cap_secret_use("gh", "api", "https://api.example.com", value, sizeof value) == ESP_OK && !strcmp(value, "made-up-1"), "and the secret is what it was");
    CHECK(strstr(door("secret list"), "\"kept\":1") && !fake_keep_peek("secret-5", "app", NULL), "one row, whole");
    CHECK(strstr(door("secret erase gh"), "\"ok\":true") && strstr(door("secret list"), "\"kept\":0"), "its own door erases it whole");
}

static void announce(void *cfg) { panel_setup_announce(cfg); }

/* @req HW-275. Every target the firmware builds for, and what the flashing page and the board catalogue call its chip.
 * One table: tools/chipname.py holds it against plugin/targets.json, the page's chip families and the catalogue's names. */
static const struct { const char *target; const char *name; } CHIP_NAMES[] = {
    {"esp32", "ESP32"},      {"esp32s2", "ESP32-S2"}, {"esp32s3", "ESP32-S3"}, {"esp32c3", "ESP32-C3"},
    {"esp32c5", "ESP32-C5"}, {"esp32c6", "ESP32-C6"}, {"esp32h2", "ESP32-H2"}, {"esp32p4", "ESP32-P4"},
};

static void test_chip_name(void)
{
    char key[BFP_CHIP_KEY_BYTES], want[BFP_CHIP_KEY_BYTES];
    for (size_t row = 0; row < sizeof(CHIP_NAMES) / sizeof(CHIP_NAMES[0]); row++) {
        memset(key, 'x', sizeof(key));
        snprintf(want, sizeof(want), "\"chip\":\"%s\",", CHIP_NAMES[row].name);
        CHECK(!strcmp(bfp_chip_key_json(CHIP_NAMES[row].target, key, sizeof(key)), want), CHIP_NAMES[row].target);
    }
    /* A target of another shape, or none at all: named by nobody here, so the line carries no key rather than a word. */
    static const char *const UNNAMED[] = {"", "esp", "esp8266", "esp32-s3", "esp32foo", "esp32c612", "linux"};
    for (size_t row = 0; row < sizeof(UNNAMED) / sizeof(UNNAMED[0]); row++) {
        CHECK(!bfp_chip_key_json(UNNAMED[row], key, sizeof(key))[0], UNNAMED[row]);
    }
    CHECK(!bfp_chip_key_json(NULL, key, sizeof(key))[0], "no target at all names no chip");
    CHECK(!bfp_chip_key_json("esp32s3", key, sizeof(key) - 1)[0], "nor does a buffer that could not hold a key");

    /* The announce of an image whose target has no name - this host build - says nothing of the chip. */
    panel_config_t config = {.width = 480, .height = 320, .from_nvs = true};
    strlcpy(config.id, "dlc35010r", sizeof(config.id));
    const char *said = said_by(announce, &config);
    CHECK(!strstr(said, "\"chip\""), "an image that cannot name its chip leaves the key out");
    CHECK(!strstr(said, "unknown"), "and puts no word in its place");
}

static void test_announce(void)
{
    s_wifi_stores = 0;
    panel_config_t c = {.width = 480, .height = 320, .from_nvs = true};
    strlcpy(c.id, "dlc35010r", sizeof(c.id));
    CHECK(strstr(said_by(announce, &c), "\"wifi\":false"), "the announce says no network is kept");
    s_wifi_stores = 1;
    CHECK(strstr(said_by(announce, &c), "\"wifi\":true"), "and that one is");
    CHECK(!strstr(said_by(announce, &c), "pwr_refused"), "a configuration with nothing refused says nothing of pwr");
    CHECK(!strstr(said_by(announce, &c), "\"mac\""), "the announce names no MAC; the chip and the id say what this is");
    c.power_refused = true;   /* @req HW-83 */
    CHECK(strstr(said_by(announce, &c), "\"pwr_refused\":true"), "a refused stored pwr is reported at boot");
}

static void test_wifi(void)
{
    s_wifi_stores = s_restarts = 0;
    s_wifi_store_result = ESP_ERR_NO_MEM;
    CHECK(strstr(door("wifi Home%20Net%25 pa ss"), "\"stored\":false") && s_restarts == 0, "a network that is not stored is said, with no restart");
    s_wifi_store_result = ESP_OK;
    CHECK(strstr(door("wifi Home%20Net%25 pa ss"), "\"stored\":true") && s_restarts == 1, "a stored one is said and restarted into");
    CHECK(s_wifi_stores == 1 && !strcmp(s_ssid, "Home Net%") && !strcmp(s_pass, "pa ss"),
          "a %XX ssid is decoded and the password is the rest of the line");

    static const char *const bad[] = {"wifi Net%2 pw", "wifi Net%00 pw", "wifi %zz pw", "wifi"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        s_wifi_stores = 0;
        const char *said = door(bad[i]);
        CHECK(s_wifi_stores == 0 && strstr(said, "no network name"), bad[i]);
    }
}

static void test_scan(void)
{
    s_scans = 0;
    s_wifi_stores = 0;
    const char *said = door("wifi scan");
    const char *strong = strstr(said, "\"ap\":\"Home%20Net%20%225G%22\",\"rssi\":-41");
    const char *mid = strstr(said, "\"ap\":\"Caf%C3%A9\",\"rssi\":-60,\"open\":true");
    const char *weak = strstr(said, "\"ap\":\"Cellar\",\"rssi\":-80,\"open\":false");
    CHECK(strong && mid && weak, "every network heard is a line, its name one escaped word");
    CHECK(strong && mid && weak && strong < mid && mid < weak, "strongest first");
    CHECK(strstr(said, "\"scan\":3}"), "and the count closes the list");
    CHECK(s_wifi_stores == 0, "a scan stores nothing");
    s_scans = 5;
    CHECK(strstr(door("wifi scan"), "already running"), "a scan that cannot start says so");
    s_wifi_stores = 0;
    door("wifi Home%20Net%20%225G%22 pw");
    CHECK(s_wifi_stores == 1 && !strcmp(s_ssid, "Home Net \"5G\""), "and the listed word joins as it is");
}

static void test_ident(void)
{
    CHECK(strstr(door("ident state"), "\"state\":\"certified\",\"id\":\"5cd252fb0ce8932436faf8ccd1040981\""),
          "ident state names the state and the id");
    CHECK(strstr(door("ident cert"), "{\"t\":\"ident\",\"cert\":\"MAMCAf8=\"}"), "ident cert prints it in base64");
    CHECK(strstr(door("ident reset"), "\"reset\":true,\"state\":\"none\"") && s_ident_resets == 1, "ident reset erases it");
    CHECK(strstr(door("ident cert"), "ESP_ERR_NOT_FOUND"), "and after it, no certificate");
    CHECK(strstr(door("ident state"), "\"state\":\"none\",\"id\":null,\"why\":\"ESP_ERR_NOT_FOUND\""),
          "and no id: null, nothing in its place");
    CHECK(strstr(door("ident pub"), "\"t\":\"err\"") && s_ident_resets == 1, "and nothing else is a verb");
}

static void feed(void *line) { panel_setup_feed(line); }

static void test_dispatch(void)
{
    CHECK(strstr(door("  keep get mqtt-link id"), "\"t\":\"keep\""), "a verb is found past leading spaces");
    CHECK(strstr(door("keepx"), "unknown command"), "a verb is matched whole");
    CHECK(strstr(door("who"), "\"t\":\"panel\""), "who is id");
    CHECK(door("")[0] == '\0', "an empty line says nothing");
    CHECK(!panel_setup_feed("ALIVE") && !panel_setup_feed("keepx a b"),
          "feed leaves a line that is not a door command to its caller");
    CHECK(strstr(said_by(feed, "keep get mqtt-link id"), "\"t\":\"keep\""), "and takes one that is");
}

/* The line the flashing page builds from boards/esp32-4848s040c.yml. */
static void test_setup_st7701(void)
{
    static const char *LINE = "setup id=esp32-4848s040c ctrl=ST7701 bus=rgb w=480 h=480 dw=16 "
        "sig=18,17,16,21,38,-1,-1 data=4,5,6,7,15,8,20,3,46,9,10,11,12,13,14,0 blhz=5000 "
        "tsda=19 tscl=45 tctrl=GT911 thz=400000 dmm=102 shape=rect "
        "rgb=12500000,8,50,10,8,20,10,0 rgbrst=1 bb=0 ispi=39,48,47";
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(LINE), "\"stored\":true"), "an ST7701 line with its init bus is stored");
    CHECK(s_stored.bus == PANEL_BUS_RGB && s_stored.init_spi[0] == 39 && s_stored.init_spi[1] == 48
          && s_stored.init_spi[2] == 47, "with cs 39, sck 48, sda 47");
    CHECK(s_stored.rgb.pclk_hz == 12500000 && s_stored.rgb.hbp == 50 && !s_stored.rgb.hsync_idle_low
          && s_stored.sig[4] == 38 && s_stored.data[15] == 0 && s_stored.touch_scl == 45 && s_stored.touch_clock_hz == 400000,
          "and its timing, backlight, data bus and touch bus at 400 kHz");
    CHECK(s_stored.rgb.restart_vsync && s_stored.rgb.bb_lines == 0,
          "and the DMA guards: restart every VSYNC, no bounce buffers");
    CHECK(s_stored.backlight_pwm_hz == 5000, "and the backlight's 5 kHz, so the sheet offers a slider (HW-198)");

    char cut[SETUP_LINE_MAX];
    strlcpy(cut, LINE, sizeof(cut));
    *strstr(cut, " ispi=") = '\0';
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(cut), "no init bus") && !s_stored.id[0], "without ispi it is refused, not stored");

    strlcpy(cut, LINE, sizeof(cut));   /* @req HW-201: a cs on neither a GPIO nor the expander */
    memcpy(strstr(cut, " ispi=") + 6, "-1", 2);
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(cut), "no init bus") && !s_stored.id[0], "with cs on neither a GPIO nor the expander it is refused");
}

/* The line the flashing page builds from boards/trmnl-og-75.yml: an SPI e-paper's eighth pin is BUSY. @req WEB-24 */
/* The rotation keys of the setup line: stored as given, any other value refused with nothing stored. @req HW-70 */
static void test_setup_rotation(void)
{
    static const char *LINE = "setup id=waveshare-p4-7b ctrl=EK79007 bus=dsi w=1024 h=600 sig=33,32 bl_low=1 "
        "rgb=52000000,10,160,160,1,23,12,0 dsi=2,1000,3,2500 tsda=7 tscl=8 tctrl=GT911 rotm=180";
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(LINE), "\"stored\":true") && s_stored.rotation_mount == 180 && s_stored.rotation == 180 &&
              !s_stored.rotate_by[0] && s_stored.madctl == -1,
          "rotm=180 alone: shown as mounted, path auto, no raw MADCTL");
    char line[SETUP_LINE_MAX];
    snprintf(line, sizeof line, "%s rot=90 rotby=cpu madctl=0x02", LINE);
    CHECK(strstr(door(line), "\"stored\":true") && s_stored.rotation == 90 && s_stored.rotation_mount == 180 &&
              !strcmp(s_stored.rotate_by, "cpu") && s_stored.madctl == 2,
          "rot=90 rotby=cpu madctl=0x02 are stored as given");
    CHECK(strstr(door("setup rot=270"), "\"stored\":true") && s_stored.rotation == 270 &&
              !strcmp(s_stored.rotate_by, "cpu"), "a partial line turns only the rotation");
    static const char *const BAD[] = {"setup rot=45", "setup rotm=360", "setup rot=-90", "setup rotby=sideways", "setup rotby=ppas",
                                      "setup rotby=controllers", "setup madctl=256", "setup madctl=-2"};
    for (size_t index = 0; index < sizeof BAD / sizeof BAD[0]; index++) {
        int before = s_config_stores;
        CHECK(strstr(door(BAD[index]), "a value this field does not take") && s_config_stores == before &&
                  s_stored.rotation == 270, BAD[index]);
    }
}

/* pwr=: stored as given, every other form and a pin with another role refused, nothing stored. @req HW-83 */
static void test_setup_power(void)
{
    static const char *LINE = "setup id=waveshare-p4-7b ctrl=EK79007 bus=dsi w=1024 h=600 sig=33,32 bl_low=1 "
        "rgb=52000000,10,160,160,1,23,12,0 dsi=2,1000,3,2500 tsda=7 tscl=8 tctrl=GT911";
    char line[SETUP_LINE_MAX];
    s_chip = SETUP_CHIP_NONE;
    memset(&s_stored, 0, sizeof(s_stored));
    snprintf(line, sizeof line, "%s pwr=15:1,16:0", LINE);
    CHECK(strstr(door(line), "\"stored\":true") && !strcmp(s_stored.power_enable, "15:1,16:0"),
          "pwr=15:1,16:0 is stored as given");
    static const char *const BAD[] = {"setup pwr=15", "setup pwr=15:2", "setup pwr=15:1,15:0", "setup pwr=49:1",
                                      "setup pwr=1:1,2:1,3:1,4:1,5:1", "setup pwr=015:1", "setup pwr=15:1,"};
    for (size_t index = 0; index < sizeof BAD / sizeof BAD[0]; index++) {
        int before = s_config_stores;
        CHECK(strstr(door(BAD[index]), "a value this field does not take") && s_config_stores == before &&
                  !strcmp(s_stored.power_enable, "15:1,16:0"), BAD[index]);
    }
    int before = s_config_stores;
    CHECK(strstr(door("setup pwr=7:1"), "a power enable the line also uses") && s_config_stores == before,
          "a power enable on the touch bus is refused");
    before = s_config_stores;
    CHECK(strstr(door("setup part=veml7700:20.21:0x10:- pwr=21:1"), "a power enable the line also uses") && s_config_stores == before,
          "a power enable on a part's own bus is refused (HW-172)");
    CHECK(strstr(door("setup pwr="), "\"stored\":true") && !s_stored.power_enable[0], "pwr= with nothing clears it");
    static const char *const KNOBS[] = {"setup knob=7,4", "setup knob=4,7", "setup knob=4,4", "setup keys=4 knob=4,5", "setup keys=5 knob=4,5",
                                        "setup pwr=4:1 knob=4,5", "setup out=relay:5:1:off knob=4,5"};
    for (size_t at = 0; at < sizeof KNOBS / sizeof KNOBS[0]; at++) {   /* @req HW-42 */
        before = s_config_stores;
        char knob_line[64];
        strcpy(knob_line, KNOBS[at]);
        CHECK(strstr(door(knob_line), "a knob pin the line also uses") && s_config_stores == before, KNOBS[at]);
    }
}

/* The keys= field of the e-paper setup lines. @req HW-42 */
static void test_setup_keys(void)
{
    static const char *LINE = "setup id=trmnl-og-75 ctrl=UC8179 bus=spi w=800 h=480 dw=0 "
        "sig=7,9,-1,44,10,38,-1,4 "
        "wmm=163 hmm=98 dmm=190 shape=rect keys=2,3,5 pwr=43:1";
    memset(&s_stored, 0, sizeof(s_stored));
    door(LINE);
    CHECK(s_stored.keys[0] == 2 && s_stored.keys[1] == 3 && s_stored.keys[2] == 5 && s_stored.keys[3] == -1,
          "keys=2,3,5: TRMNL's previous, next and act (K2, K3, K4), the rest unwired (HW-42)");
    char bare[SETUP_LINE_MAX];
    strlcpy(bare, LINE, sizeof(bare));
    *strstr(bare, " keys=") = '\0';
    memset(&s_stored, 0, sizeof(s_stored));
    door(bare);
    CHECK(s_stored.keys[0] == -1 && s_stored.keys[5] == -1, "a line with no keys= registers no keys (HW-33)");

    /* boards/nm-epd-420.yml: USER 45 steps, BOOT 0 acts. @req HW-42 */
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door("setup id=nm-epd-420 ctrl=SSD1683 bus=spi w=400 h=300 sig=2,1,-1,46,4,5,-1,6 keys=45,0"),
                 "\"stored\":true") && s_stored.keys[0] == 45 && s_stored.keys[1] == 0 && s_stored.keys[2] == -1,
          "keys=45,0 stores the step key 45 and the act key 0");
    CHECK(strstr(door("setup id=nm-epd-420 ctrl=SSD1683 bus=spi w=400 h=300 sig=2,1,-1,46,4,5,-1,6 keys=1,2,3,4,5,6"),
                 "\"stored\":true") && s_stored.keys[5] == 6, "six keys, a direction pad with back, are stored");
    CHECK(strstr(door("setup id=nm-epd-420 ctrl=SSD1683 bus=spi w=400 h=300 sig=2,1,-1,46,4,5,-1,6 keys=1,2,3,4,5,6,7"),
                 "\"field\":\"keys\""), "and a seventh is refused by name");
    CHECK(strstr(door("setup id=nm-epd-420 ctrl=SSD1683 bus=spi w=400 h=300 sig=2,1,-1,46,4,5,-1,6 keys=x"),
                 "\"field\":\"keys\""), "and keys=x is refused by name");
}

static epd_check_t s_epd_check;
static bool s_epd_running;
bool panel_display_epd_check(epd_check_t *out)
{
    *out = s_epd_check;
    return s_epd_running;
}

/* @req HW-133: `epd` says the bring-up's facts, or that no e-paper runs. */
static void test_epd_door(void)
{
    s_epd_running = false;
    CHECK(strstr(door("epd"), "\"ok\":false"), "without an e-paper the answer says so");
    epd_check_clear(&s_epd_check, false);
    s_epd_running = true;
    const char *said = door("epd");
    CHECK(strstr(said, "\"ok\":true") && strstr(said, "\"check\":{\"first\":\"none\",\"verdict\":\"no_refresh\""),
          "an e-paper that has drawn nothing says no refresh yet");
    s_epd_check.first = EPD_FIRST_SETTLED;
    s_epd_check.pull_up = s_epd_check.pull_down = 1;
    s_epd_check.busy_ms = 3560;
    CHECK(strstr(door("epd"), "\"verdict\":\"busy_ok\""), "a refresh that held BUSY for seconds is as expected");
}

static void test_setup_epd(void)
{
    static const char *LINE = "setup id=trmnl-og-75 ctrl=UC8179 bus=spi w=800 h=480 dw=0 "
        "sig=7,9,-1,44,10,38,-1,4 bl_low=0 swap_xy=0 mirror_x=0 mirror_y=0 bgr=0 swap_bytes=0 invert=0 "
        "wmm=163 hmm=98 dmm=190 shape=rect keys=2,3,5 pwr=43:1";
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(LINE), "\"stored\":true"), "a UC8179 e-paper line is stored");
    CHECK(s_stored.bus == PANEL_BUS_SPI && s_stored.sig[3] == 44 && s_stored.sig[5] == 38
          && s_stored.sig[7] == 4, "with CS 44, RST 38 and BUSY 4 in the busy slot");
    CHECK(!strcmp(s_stored.power_enable, "43:1") && !s_stored.power_refused, "and its power enable, GPIO 43 high, from pwr=");   /* a test glass run */
    char lcd[SETUP_LINE_MAX];
    strlcpy(lcd, LINE, sizeof(lcd));
    memcpy(strstr(lcd, ",4 "), "  ", 2);
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(lcd), "\"stored\":true") && s_stored.sig[7] == -1, "seven pins leave BUSY unwired, not GPIO 0");
    CHECK(s_stored.gap_x == 0 && s_stored.gap_y == 0, "no gap= is no window offset");

    /* @req HW-4: the window offset the probe's geometry step confirmed. */
    char gap[SETUP_LINE_MAX];
    strlcpy(gap, lcd, sizeof(gap));
    strlcat(gap, " gap=0,80", sizeof(gap));
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(gap), "\"stored\":true") && s_stored.gap_x == 0 && s_stored.gap_y == 80,
          "gap=0,80 is stored as the window offset");
}

#define SPI_LINE "setup id=t ctrl=ST7789 bus=spi w=240 h=320 sig=1,2,3,4,5,6,7 "

/* The door's answer to SPI_LINE + `tail`; s_said holds it, the stores are counted afresh. */
static const char *setup_with(const char *tail)
{
    static char line[SETUP_LINE_MAX];
    snprintf(line, sizeof(line), SPI_LINE "%s", tail);
    s_wifi_stores = 0;
    memset(&s_stored, 0, sizeof(s_stored));
    memset(s_pass, 0, sizeof(s_pass));
    return door(line);
}

static void test_setup_wifi(void)
{
    const char *said = setup_with("ssid=My%20Net%20%22x%22%3D%C3%A9 pass=p%20a=s%22s%25%3D");
    CHECK(s_wifi_stores == 1 && !strcmp(s_ssid, "My Net \"x\"=\xc3\xa9") && !strcmp(s_pass, "p a=s\"s%="),
          "ssid= and pass= are %XX-decoded: space, quote, =, % and UTF-8");
    CHECK(strstr(said, "\"stored\":true") && strstr(said, "\"wifi\":\"My%20Net%20%22x%22%3D%C3%A9\"")
          && s_stored.width == 240, "and stored with the configuration, the ssid answered as one word");
    CHECK(!strstr(said, "p a=s") && !strstr(said, "p%20a"), "the password is never echoed");
}

static void test_setup_wifi_absent(void)
{
    const char *said = setup_with("");
    CHECK(s_wifi_stores == 0 && strstr(said, "\"wifi\":null") && s_stored.width == 240,
          "a line without ssid= stores the configuration and leaves Wi-Fi alone");
    said = setup_with("ssid=Open pass=");
    CHECK(s_wifi_stores == 1 && !strcmp(s_pass, "") && strstr(said, "\"stored\":true"), "pass= empty is an open network");
    setup_with("ssid=Open");
    CHECK(s_wifi_stores == 1 && !strcmp(s_ssid, "Open") && !s_pass[0], "and so is no pass=");
}

static void test_setup_wifi_limits(void)
{
    static const struct { const char *tail; bool ok; } LIMITS[] = {
        {"ssid=abcdefghijklmnopqrstuvwxyz012345 pass=12345678", true},                 /* 32 bytes */
        {"ssid=abcdefghijklmnopqrstuvwxyz0123456 pass=12345678", false},               /* 33 */
        {"ssid=%C3%A9%C3%A9%C3%A9%C3%A9%C3%A9%C3%A9%C3%A9%C3%A9%C3%A9%C3%A9%C3%A9%C3%A9"
         "%C3%A9%C3%A9%C3%A9%C3%A9", true},                                             /* 32 decoded */
        {"ssid= pass=12345678", false},
        {"ssid=Net%2 pass=12345678", false},
        {"ssid=Net%00 pass=12345678", false},
        {"ssid=Net pass=1234567", false},
        {"ssid=Net pass=123456789012345678901234567890123456789012345678901234567890123", true},
        {"ssid=Net pass=0123456789abcdef0123456789ABCDEF0123456789abcdef0123456789abcdef", true},
        {"ssid=Net pass=0123456789abcdef0123456789ABCDEF0123456789abcdef0123456789abcdeg", false},
        {"ssid=Net pass=0123456789abcdef0123456789ABCDEF0123456789abcdef0123456789abcdef0", false},
        {"ssid=Net pass=secret%zz", false},
        {"pass=12345678", false},
    };
    for (size_t i = 0; i < sizeof(LIMITS) / sizeof(LIMITS[0]); i++) {
        const char *said = setup_with(LIMITS[i].tail);
        bool stored = s_wifi_stores == 1 && s_stored.width == 240;
        bool refused = s_wifi_stores == 0 && !s_stored.id[0] && strstr(said, "Nothing was stored.")
                       && strstr(said, "\"stored\":false");
        CHECK(LIMITS[i].ok ? stored : refused, LIMITS[i].tail);
        const char *pw = strstr(LIMITS[i].tail, "pass=");
        CHECK(!pw || !pw[5] || !strstr(said, pw + 5), "and the password is not in the answer");
    }
}

/* A line sent to a board that already holds SPI_LINE's configuration; s_said holds the answer. */
static const char *change(const char *line)
{
    setup_with("");
    s_config_stores = s_wifi_stores = 0;
    return door(line);
}

/* @req HW-31. The DMA guards are table fields: accepted alone, and kept when rgb= follows. */
static void test_setup_rgb_guards(void)
{
    const char *said = change("setup rgbrst=1 bb=4");
    CHECK(s_config_stores == 1 && s_stored.rgb.restart_vsync && s_stored.rgb.bb_lines == 4
          && strstr(said, "\"changed\":\"rgbrst bb\"") && s_stored.width == 240,
          "setup rgbrst=1 bb=4 is accepted, stored, and keeps the rest (@req HW-31)");

    change("setup rgbrst=1 bb=4 rgb=12500000,8,50,10,8,20,10,0");
    CHECK(s_stored.rgb.restart_vsync && s_stored.rgb.bb_lines == 4 && s_stored.rgb.pclk_hz == 12500000,
          "rgb= after the guards does not reset them");
}

static void test_setup_partial(void)
{
    const char *said = change("setup w=128 tctrl=CST816");
    CHECK(s_config_stores == 1 && s_stored.width == 128 && !strcmp(s_stored.touch_controller, "CST816")
          && s_stored.height == 320 && s_stored.sig[6] == 7 && !strcmp(s_stored.controller, "ST7789"),
          "a line without id= changes the fields it names and keeps the rest");
    CHECK(strstr(said, "\"changed\":\"w tctrl\""), "and names them");

    said = change("setup ssid=Net pass=s3cretpw");
    CHECK(s_wifi_stores == 1 && s_config_stores == 0 && strstr(said, "\"changed\":\"ssid pass=***\"")
          && !strstr(said, "s3cretpw"), "a Wi-Fi-only line stores Wi-Fi alone and answers pass=***");

    said = change(SPI_LINE);
    CHECK(s_config_stores == 1 && !s_stored.touch_controller[0] && s_stored.touch_sda == -1,
          "a line with id= replaces the configuration, absent fields reset");

    s_stored.id[0] = '\0';
    s_config_stores = s_wifi_stores = 0;
    said = door("setup w=100");
    CHECK(s_config_stores == 0 && strstr(said, "no stored configuration to change"),
          "a board with nothing stored refuses a partial line");
    door("setup ssid=Net pass=s3cretpw");
    CHECK(s_wifi_stores == 1, "but takes its Wi-Fi");
    CHECK(strstr(change("setup"), "nothing to change") && !s_config_stores, "an empty line changes nothing");
}

static void test_setup_refused(void)
{
    static const char *const BAD[] = {
        "setup bogus=1", "setup bb=x", "setup rgbrst=2", "setup 4", "setup w=abc", "setup w=", "setup sig=1,x", "setup sig=1,2,3,4,5,6,7,8,9",
        "setup bl_low=2", "setup shape=oval", "setup bus=dsi", "setup rgb=1,2,3", "setup id=a\"b",
        "setup id=abcdefghijklmnopqrstuvwxyz0123456", "setup w=0", "setup sig=1,2,3", "setup w=abc ssid=Net pass=s3cretpw",
        "setup w=64 ssid=Net pass=short", "setup epd=tricolour", "setup epd=bwr", "setup epd=",
    };
    for (size_t i = 0; i < sizeof(BAD) / sizeof(BAD[0]); i++) {
        const char *said = change(BAD[i]);
        CHECK(s_config_stores == 0 && s_wifi_stores == 0 && strstr(said, "\"stored\":false")
              && s_stored.width == 240 && strstr(said, "\"note\":\""), BAD[i]);
    }
    CHECK(strstr(change("setup bogus=1"), "not a field setup takes"), "an unknown key is named as one");
    CHECK(strstr(change("setup epd=tricolour"), "declares no variant"), "tricolour is refused where the file declares none");
    CHECK(strstr(change("setup epdopt=bwr epd=tricolour"), "\"stored\":true") && !strcmp(s_stored.epd, "tricolour")
          && !strcmp(s_stored.epd_opt, "bwr"), "and taken once it does (HW-46)");
    CHECK(strstr(change("setup epd=proven"), "\"stored\":true") && !strcmp(s_stored.epd, "proven"), "proven is the way back");
}

/* The line the flashing page builds from boards/esp32-2424s012.yml (tools/test_mksite.py holds it). @req HW-32 */
static void test_setup_gc9a01(void)
{
    static const char *LINE = "setup id=esp32-2424s012 ctrl=GC9A01 bus=spi w=240 h=240 dw=0 sig=6,7,-1,10,2,-1,3 "
        "mirror_x=1 bgr=1 invert=1 tsda=4 tscl=5 tctrl=CST816 "
        "trst=1 wmm=32 hmm=32 dmm=45 shape=round keys=9 tmirror_x=1";
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(LINE), "\"stored\":true"), "the round GC9A01 line is stored");
    CHECK(s_stored.bus == PANEL_BUS_SPI && s_stored.sig[6] == 3 && s_stored.mirror_x && s_stored.invert
          && s_stored.touch_sda == 4 && s_stored.touch_rst == 1 && s_stored.touch_mirror_x && !strcmp(s_stored.shape, "round"),
          "with its backlight, transform, touch bus, touch reset and shape");
    CHECK(s_stored.keys[0] == 9 && s_stored.keys[1] < 0, "and the one key a touch board has (HW-42)");
    char cut[SETUP_LINE_MAX];
    strlcpy(cut, LINE, sizeof(cut));
    *strstr(cut, " trst=") = '\0';
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(cut), "\"stored\":true") && s_stored.touch_rst == -1, "a line without trst has no touch reset");
}

/* The CrowPanel 1.28 rotary's line as the page builds it (boards/reference): esp_lcd_gc9a01 scans mirrored where the vendor's
 * library does not, so the picture flips back while the touch keeps its frame. @req HW-32 @req HW-191 */
static void test_setup_gc9a01_rotary(void)
{
    static const char *LINE = "setup id=elecrow_crowpanel_128_rotary ctrl=GC9A01 bus=spi w=240 h=240 dw=0 sig=10,11,-1,9,3,14,46 "
        "mirror_x=1 bgr=1 invert=1 tsda=6 tscl=7 trst=13 tctrl=CST816 dmm=46 pwr=1:1 tmirror_x=1";
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(LINE), "\"stored\":true"), "the rotary's line is stored");
    CHECK(s_stored.mirror_x && !s_stored.mirror_y && !s_stored.swap_xy && s_stored.bgr && s_stored.invert && s_stored.touch_mirror_x
          && !s_stored.touch_mirror_y && !s_stored.touch_swap_axes, "with the picture mirrored, red and blue swapped, inverted, the touch mirrored alone");
    board_io_flip_t wiring = {s_stored.swap_xy, s_stored.mirror_x, s_stored.mirror_y};
    board_io_flip_t touch = board_io_touch_flip(wiring, (board_io_flip_t) {s_stored.touch_swap_axes, s_stored.touch_mirror_x, s_stored.touch_mirror_y}, 0, 0);
    CHECK(!touch.swap_xy && !touch.mirror_x && !touch.mirror_y, "so the touch reads the CST816's own point, as the vendor's sketch does");
}

/* ---- the same door over MQTT (@req DEV-29) ------------------------------ */

static char s_heard[4096];
static void heard(const char *line)
{
    strlcat(s_heard, line, sizeof(s_heard));
    strlcat(s_heard, "\n", sizeof(s_heard));
}

static void run_remote(void *fields) { panel_setup_remote(fields, heard); }

/* A line from dn/setup/line; s_heard holds what went back on up/setup. */
static const char *remote(const char *fields)
{
    s_heard[0] = '\0';
    s_config_stores = s_wifi_stores = 0;
    static char line[1024];   /* the door cuts the line up in place, as it does dn/setup's buffer */
    snprintf(line, sizeof(line), "%s", fields);
    said_by(run_remote, line);
    CHECK(!has_mac_shape(s_heard), "a line sent over MQTT holds a MAC");
    return s_heard;
}

/* An S3 board with octal PSRAM that holds the dlc35010r line (dc on strap 45, backlight on strap 46). */
#define DLC "id=dlc35010r ctrl=ILI9488 bus=i80 w=480 h=320 dw=16 sig=18,48,45,-1,-1,46,-1 " \
            "data=47,21,14,13,12,11,10,9,3,8,16,15,7,6,5,4 swap_xy=1 mirror_y=1 bgr=1 tsda=38 tscl=39 dmm=89"

static void stored_dlc(void)
{
    s_chip = SETUP_CHIP_S3;
    s_ext = true;
    memset(&s_stored, 0, sizeof(s_stored));
    door("setup " DLC);
    s_prev_kept = false;
    fake_nvs_reset();   /* as if the glass had confirmed it */
}

static void test_remote(void)
{
    stored_dlc();
    memset(&s_stored, 0, sizeof(s_stored));
    door("setup " DLC);
    CHECK(!strcmp(s_stored.src, "serial") && on_trial(), "a console line is src serial, on trial like every change");
    stored_dlc();
    const char *said = remote("mirror_x=1");
    char source[16] = "";
    panel_nvs_text_get("setuprvt", "src", source, sizeof(source));
    CHECK(s_config_stores == 1 && s_stored.mirror_x && !strcmp(s_stored.src, "mqtt") && on_trial() && !strcmp(source, "mqtt"),
          "a field from MQTT is stored as src mqtt and put on trial, its source kept for the report");
    CHECK(strstr(said, "\"stored\":true") && strstr(said, "\"changed\":\"mirror_x\""), "and answered on up/setup");
    CHECK(s_prev_kept && !s_prev.mirror_x && !strcmp(s_prev.id, "dlc35010r"), "the one it replaced is kept");
    CHECK(!s_say, "and the console is the console again afterwards");

    stored_dlc();
    said = remote("sig=18,48,45,-1,-1,46,-1 tsda=38 tscl=39 trst=0");
    CHECK(s_config_stores == 0 && strstr(said, "\"gpio\":0") && strstr(said, "boot strap"),
          "a strap the stored configuration does not drive is refused over MQTT");
    said = remote("sig=18,48,45,-1,-1,46,-1");
    CHECK(s_config_stores == 1, "the straps it already drives (45, 46, 3) are not");
    stored_dlc();
    CHECK(strstr(door("setup trst=0"), "\"stored\":true"), "and on the console a new strap is taken");

}

/* rotby=ppa through the console, the line said back (the id output) and the MQTT line: stored alike, refused alike. @req HW-70 */
static void test_rotation_by_ppa(void)
{
    char line[SETUP_LINE_MAX];
    stored_dlc();
    CHECK(strstr(door("setup rotby=ppa"), "\"stored\":true") && !strcmp(s_stored.rotate_by, "ppa") &&
              panel_setup_line(&s_stored, line, sizeof line) > 0 && strstr(line, " rotby=ppa"),
          "rotby=ppa on the console is stored and said back");
    CHECK(strstr(door("setup rot=90"), "\"stored\":true") && !strcmp(s_stored.rotate_by, "ppa"), "a later partial line keeps it");
    stored_dlc();
    const char *said = remote("rot=90 rotby=ppa");
    CHECK(s_config_stores == 1 && strstr(said, "\"changed\":\"rot rotby\"") && s_stored.rotation == 90 &&
              !strcmp(s_stored.rotate_by, "ppa") && !strcmp(s_stored.src, "mqtt") && on_trial(),
          "rot and rotby=ppa from MQTT are stored on trial, as src mqtt, like any field");
    said = remote("rotby=sideways");
    CHECK(s_config_stores == 0 && strstr(said, "\"stored\":false") && !strcmp(s_stored.rotate_by, "ppa"),
          "a rotby the panel does not take is refused over MQTT, nothing stored");
}

static void test_remote_refused(void)
{
    stored_dlc();
    const char *said = remote("ssid=Net pass=s3cretpw");
    CHECK(s_wifi_stores == 0 && s_config_stores == 0 && strstr(said, "Wi-Fi over MQTT") && !strstr(said, "s3cret"),
          "Wi-Fi over MQTT is refused, the password nowhere");
    said = remote("w=320 ssid=Net");
    CHECK(s_config_stores == 0 && strstr(said, "Wi-Fi over MQTT"), "and refuses the whole line it rides in");

    stored_dlc();
    said = remote(DLC " mac=00:00:00:00:00:01");
    CHECK(s_config_stores == 0 && strstr(said, "wrong board"), "a line addressed to another board is refused");
    CHECK(strstr(door("setup " DLC " mac=ab:ab:ab:ab:ab:ab"), "\"stored\":true"), "and one addressed to this board is taken");
    stored_dlc();
    said = remote("id=other ctrl=ILI9341 bus=spi w=320 h=240 sig=12,11,-1,10,9,8,7");
    CHECK(s_config_stores == 1 && !strcmp(s_stored.id, "other") && !strcmp(s_prev.id, "dlc35010r"),
          "a whole line from MQTT replaces it, the old one kept");
}

/* @req SEC-24. A line for this board is taken and one for another refused, on a chip with Wi-Fi and on one without (the P4). */
static void test_addressed(void)
{
    for (int no_radio = 0; no_radio < 2; no_radio++) {
        s_no_radio = no_radio;
        stored_dlc();
        CHECK(strstr(door("setup " DLC " mac=AB:AB:AB:AB:AB:AB"), "\"stored\":true"), "a line addressed to this board is taken");
        static const char *const OTHERS[] = {"setup " DLC " mac=AB:AB:AB:AB:AB:AC", "setup " DLC " mac=00:00:00:00:00:00"};
        for (size_t at = 0; at < sizeof(OTHERS) / sizeof(OTHERS[0]); at++) {
            stored_dlc();
            s_config_stores = 0;
            CHECK(strstr(door(OTHERS[at]), "wrong board") && s_config_stores == 0, "a line for another board, or for none, is refused");
        }
    }
    stored_dlc();
    s_config_stores = 0;
    s_mac_unread = true;
    CHECK(strstr(door("setup " DLC " mac=00:00:00:00:00:00"), "own address unread") && s_config_stores == 0,
          "a board that cannot read its own address takes no addressed line");
    s_mac_unread = s_no_radio = false;
}

static void test_pins(void)
{
    stored_dlc();
    CHECK(strstr(door("setup tsda=30"), "own flash bus") && s_stored.touch_sda == 38,
          "an S3 flash pin is refused on the console too");
    stored_dlc();
    CHECK(strstr(door("setup batt=30,200,-1,0"), "own flash bus") && s_stored.battery[0] != 30, "a cell read on an S3 flash pin is refused");
    stored_dlc();
    CHECK(strstr(door("setup batt=4,200,31,0"), "own flash bus") && s_stored.battery[2] != 31, "and a cell switched by one");
    CHECK(strstr(door("setup light=30,2,1000000,1000000,-1,1"), "own flash bus") && s_stored.light_sensor[0] != 30, "a light sensor read on an S3 flash pin is refused");
    CHECK(strstr(door("setup knob=30,4"), "own flash bus") && s_stored.knob[0] != 30, "a knob on an S3 flash pin is refused");   /* @req HW-42 */
    CHECK(strstr(door("setup light=4,2,1000000,1000000,31,1"), "own flash bus") && s_stored.light_sensor[4] != 31, "and one powered by one");
    stored_dlc();
    CHECK(strstr(door("setup tsda=35"), "own PSRAM bus") && s_stored.touch_sda == 38, "35 with octal PSRAM");
    s_ext = false;
    CHECK(strstr(door("setup tsda=35"), "\"stored\":true"), "and taken with quad");
    stored_dlc();
    CHECK(strstr(door("setup tscl=49"), "not a GPIO"), "a pin the S3 does not have");
    s_chip = SETUP_CHIP_C3;
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door("setup id=c ctrl=GC9A01 bus=spi w=240 h=240 sig=6,7,-1,10,2,-1,3 tsda=13"), "own flash bus"),
          "a C3 flash pin");
    s_chip = SETUP_CHIP_ESP32;
    s_ext = true;
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door("setup id=e ctrl=ILI9341 bus=spi w=320 h=240 sig=14,13,12,15,2,-1,16"), "own PSRAM bus"),
          "a classic ESP32's PSRAM pin");
    /* Every board on file, on its own chip, from the console: none drives a reserved pin. */
    static const struct { setup_chip_t chip; const char *line; } BOARDS[] = {
        {SETUP_CHIP_S3, DLC},
        {SETUP_CHIP_S3, "id=esp32-4848s040c ctrl=ST7701 bus=rgb w=480 h=480 dw=16 sig=18,17,16,21,38,-1,-1 "
                        "data=4,5,6,7,15,8,20,3,46,9,10,11,12,13,14,0 tsda=19 tscl=45 rgb=12500000,8,50,10,8,20,10,0 "
                        "ispi=39,48,47"},
        {SETUP_CHIP_S3, "id=dis08070h ctrl=EK9716BD3+EK73002ACGB bus=rgb w=800 h=480 dw=16 sig=41,40,39,0,2,-1,-1 "
                        "data=15,7,6,5,4,9,46,3,8,16,1,14,21,47,48,45 tsda=19 tscl=20 rgb=15000000,48,40,40,31,13,1,8"},
        {SETUP_CHIP_S3, "id=trmnl-og-75 ctrl=UC8179 bus=spi w=800 h=480 sig=7,9,-1,44,10,38,-1,4"},
        {SETUP_CHIP_S3, "id=nm-epd-420 ctrl=SSD1683 bus=spi w=400 h=300 sig=2,1,-1,46,4,5,-1,6"},
        {SETUP_CHIP_S3, "id=m5dial ctrl=GC9A01 bus=spi w=240 h=240 sig=6,5,-1,7,4,8,9 tsda=11 tscl=12"},
        {SETUP_CHIP_C3, "id=esp32-2424s012 ctrl=GC9A01 bus=spi w=240 h=240 sig=6,7,-1,10,2,-1,3 tsda=4 tscl=5 trst=1"},
    };
    s_ext = true;
    for (size_t i = 0; i < sizeof(BOARDS) / sizeof(BOARDS[0]); i++) {
        s_chip = BOARDS[i].chip;
        memset(&s_stored, 0, sizeof(s_stored));
        char line[SETUP_LINE_MAX];
        snprintf(line, sizeof(line), "setup %s", BOARDS[i].line);
        CHECK(strstr(door(line), "\"stored\":true"), BOARDS[i].line);
    }
    s_chip = SETUP_CHIP_NONE;
    s_ext = false;
}

static void test_restore(void)
{
    stored_dlc();
    CHECK(strstr(door("setup restore"), "nothing to restore"), "nothing kept: nothing to restore");
    door("setup w=320");
    const char *said = door("setup restore");
    CHECK(strstr(said, "\"restored\":true") && s_stored.width == 480 && !on_trial(),
          "setup restore on trial puts the confirmed one back and ends the trial");
    door("setup restore");
    CHECK(s_stored.width == 320 && on_trial(), "and again proposes the other, on trial");
    said = remote("restore");
    CHECK(strstr(said, "\"restored\":true") && s_stored.width == 480, "dn/setup/restore is the same verb");
    s_chip = SETUP_CHIP_NONE;
}

/* @req HW-73 @req HW-72. `share=` and `fp=` are the page's choices: taken beside the fields, alone without a restart. */
static void test_preferences(void)
{
    stored_dlc();
    s_config_stores = 0;
    const char *said = door("setup share=0");
    CHECK(strstr(said, "\"share\":false") && s_config_stores == 0 && !screen_confirm_sharing() && !on_trial(),
          "share=0 alone turns sharing off and changes nothing about the board");
    said = door("setup w=320 share=1 fp=skipped");
    char state[16] = "";
    panel_nvs_text_get("fp", "state", state, sizeof(state));
    CHECK(strstr(said, "\"stored\":true") && s_stored.width == 320 && screen_confirm_sharing() && !strcmp(state, "skipped"),
          "beside fields they are taken too, fp=skipped as HW-51's state, never refused as a field");
    door("screen ack 00");
    CHECK(s_confirm_lines == 1, "`screen` is panel_confirm.c's");
}

/* @req DEV-29 @req HW-172. A line changing only part= is applied in place, on every path: the simulated light sensor is
 * detached and attached, nothing restarts or is tried; a part only boot starts, or any other field, restarts. */
static void test_parts_live(void)
{
    stored_dlc();
    screen_confirm_bench_kept();
    s_restarts = s_light_opens = s_light_closes = 0;
    const char *said = remote("part=veml7700:touch:0x10:-");
    CHECK(strstr(said, "\"applied\":\"live\"") && s_restarts == 0 && !on_trial() && !strcmp(s_stored.parts, "veml7700:touch:0x10:-"),
          "a part-only line over MQTT is stored and applied live: no restart, no trial");
    CHECK(s_light_closes == 1 && s_light_opens == 1 && !strcmp(s_light_parts, "veml7700:touch:0x10:-@38,39"),
          "the light sensor is attached from the new line on the touch pair");
    said = door("setup part=veml7700:touch:0x10:-,pcf85063:touch:0x51:-");
    CHECK(strstr(said, "\"applied\":\"live\"") && s_light_opens == 1 && s_restarts == 0,
          "a clock added beside it is stored, the light sensor left attached");
    said = door("setup part=pcf85063:touch:0x51:-");
    CHECK(strstr(said, "\"applied\":\"live\"") && s_light_closes == 2 && s_restarts == 0, "the light sensor removed is detached");
    said = door("setup part=pcf85063:touch:0x51:-,ina226:touch:0x41:-:5000:1:1");
    CHECK(strstr(said, "\"applied\":\"restart\"") && s_restarts == 1 && s_light_closes == 2,
          "an INA226, which only boot starts, restarts");
    stored_dlc();
    s_restarts = 0;
    said = remote("part=veml7700:touch:0x10:- mirror_x=1");
    CHECK(strstr(said, "\"applied\":\"restart\"") && s_restarts == 1 && on_trial(), "a part beside a display field restarts, on trial");
    s_chip = SETUP_CHIP_NONE;
}

/* @req OTA-3. `updates=` names the source, from the console, the page or the broker; another word stores nothing. */
static void test_updates_source(void)
{
    stored_dlc();
    s_config_stores = 0;
    const char *said = door("setup updates=server");
    CHECK(strstr(said, "\"updates\":\"server\"") && s_source == UPDATE_SOURCE_SERVER && s_config_stores == 0 && !on_trial(),
          "updates=server alone takes updates from the server and changes nothing about the board");
    said = door("setup updates=off");
    CHECK(strstr(said, "\"updates\":\"off\"") && s_source == UPDATE_SOURCE_OFF, "updates=off turns them off");
    CHECK(strstr(door("setup updates=never mirror_x=1"), "updates takes lumilang, server or off") && s_source == UPDATE_SOURCE_OFF
              && !s_stored.mirror_x,
          "another word is refused, and the line stores nothing");
    said = remote("updates=lumilang");
    CHECK(strstr(said, "\"updates\":\"lumilang\"") && s_source == UPDATE_SOURCE_SITE, "updates=lumilang over MQTT returns to the firmware site");
    s_chip = SETUP_CHIP_NONE;
}

/* @req DEV-29 @req HW-73. confirm=skip, from the broker like the console: nothing is tried on the glass, a display change still
 * restarts, and dn/setup/restore still brings the previous configuration back. */
static void test_confirm_skip(void)
{
    stored_dlc();
    screen_confirm_bench_kept();
    CHECK(strstr(door("setup confirm=maybe mirror_x=1"), "confirm takes skip or ask") && !screen_confirm_skipping() && !s_stored.mirror_x,
          "confirm= takes skip or ask, and a line with another value stores nothing");
    const char *said = remote("confirm=skip");
    CHECK(strstr(said, "\"confirm\":\"skip\"") && screen_confirm_skipping() && s_config_stores == 0,
          "confirm=skip over MQTT is stored, the board unchanged");
    s_restarts = 0;
    said = remote("mirror_x=1");
    CHECK(strstr(said, "\"applied\":\"restart\"") && s_restarts == 1 && s_stored.mirror_x && !on_trial() && digest_is("kept", &s_stored),
          "under it a display change restarts and is kept untried, so the next boot asks nothing");
    said = remote("restore");
    CHECK(strstr(said, "\"restored\":true") && !s_stored.mirror_x && !on_trial() && digest_is("kept", &s_stored),
          "dn/setup/restore brings the previous one back, asking nobody");
    remote("confirm=ask mirror_x=1");
    CHECK(!screen_confirm_skipping() && s_stored.mirror_x && on_trial(), "confirm=ask ends it, and the change beside it is tried again");
    s_chip = SETUP_CHIP_NONE;
}

/* @req DEV-29. `show` reads the stored line back over the broker, so it can be recorded before a change. */
static void test_setup_show(void)
{
    stored_dlc();
    const char *said = remote("show");
    CHECK(strstr(said, "{\"t\":\"setup\",\"line\":\"id=dlc35010r ") && strstr(said, " mirror_y=1") && strstr(said, "\"confirm\":\"ask\"}")
          && s_config_stores == 0, "show answers the stored line and the choice over MQTT, storing nothing");
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door("setup show"), "\"line\":null"), "with nothing stored it says so");
    s_chip = SETUP_CHIP_NONE;
}

/* @req DEV-49. `devpy=` arms the dev Python session from the console or the broker, and exists only in a dev image. */
#if PANEL_DEV_PYTHON
static int s_armed_minutes = -1;
bool cap_python_dev_arm(unsigned minutes)
{
    if (minutes > 60) {
        return false;
    }
    s_armed_minutes = (int) minutes;
    return true;
}

static void test_dev_python(void)
{
    stored_dlc();
    s_config_stores = 0;
    const char *said = door("setup devpy=15");
    CHECK(strstr(said, "\"devpy\":15") && s_armed_minutes == 15 && s_config_stores == 0 && !on_trial(),
          "devpy=15 from the console arms the session and changes nothing about the board");
    said = door("setup devpy=0");
    CHECK(strstr(said, "\"devpy\":0") && s_armed_minutes == 0, "devpy=0 disarms it");
    s_armed_minutes = -1;
    said = door("setup devpy=61");
    CHECK(strstr(said, "devpy takes 0..60") && s_armed_minutes == -1, "devpy=61 is refused, nothing armed");
    said = door("setup devpy=5x");
    CHECK(strstr(said, "devpy takes 0..60") && s_armed_minutes == -1, "devpy=5x is refused");
    said = remote("devpy=30");
    CHECK(strstr(said, "\"devpy\":30") && s_armed_minutes == 30, "devpy=30 over dn/setup/line arms it as the console does");
}
#else
static void test_dev_python(void)
{
    stored_dlc();
    const char *said = door("setup devpy=15");
    CHECK(strstr(said, "not a field setup takes") && !on_trial(), "an image without PANEL_DEV_PYTHON takes no devpy=");
}
#endif

/* @req HW-72. A stored configuration reads back as the line that stores the same one again. */
static void test_line_round_trip(void)
{
    static const char *LINES[] = {
        DLC,
        DLC " rot=90 rotby=cpu madctl=40",
        DLC " pwr=17:1,40:0",   /* @req HW-83 */
        DLC " bsense=current_sign,current_sign,12:0",   /* @req HW-183 */
        DLC " tswap_xy=1 tmirror_x=1 tmirror_y=1",   /* @req HW-191 */
        "id=esp32-4848s040c ctrl=ST7701 bus=rgb w=480 h=480 dw=16 sig=18,17,16,21,38,-1,-1 "
        "data=4,5,6,7,15,8,20,3,46,9,10,11,12,13,14,0 tsda=19 tscl=45 rgb=12500000,8,50,10,8,20,10,9 ispi=39,48,47 rgbrst=1 bb=4",
        "id=dis03024h ctrl=ILI9341V bus=spi w=240 h=320 sig=14,13,-1,15,2,-1,27 mirror_x=1 bgr=1 tctrl=XPT2046 tcs=33 tmiso=12 dmm=61 shape=rect",
        "id=nm-epd-420 ctrl=SSD1683 bus=spi w=400 h=300 sig=2,1,-1,46,4,5,-1,6 epd=tricolour epdopt=bwr keys=0,1,2",
        "id=waveshare-p4-7b ctrl=EK79007 bus=dsi w=1024 h=600 sig=33,32 bl_low=1 dsi=2,1000,3,2500 rgb=52000000,10,160,160,1,23,12,0",
    };
    s_chip = SETUP_CHIP_NONE;
    for (size_t at = 0; at < sizeof(LINES) / sizeof(LINES[0]); at++) {
        char line[SETUP_LINE_MAX + 8], back[SETUP_LINE_MAX];
        memset(&s_stored, 0, sizeof(s_stored));
        snprintf(line, sizeof(line), "setup %s", LINES[at]);
        door(line);
        panel_config_t first = s_stored;
        int length = panel_setup_line(&first, back, sizeof(back));
        CHECK(length > 0 && length < SETUP_LINE_MAX && !strstr(back, "mac=") && !strstr(back, "ssid"), "it fits a line, no mac or Wi-Fi");
        memset(&s_stored, 0, sizeof(s_stored));
        snprintf(line, sizeof(line), "setup %s", back);
        CHECK(strstr(door(line), "\"stored\":true") && !memcmp(&first, &s_stored, sizeof(first)), LINES[at]);
    }
    CHECK(panel_setup_line(&s_stored, (char[8]){0}, 8) < 0, "a buffer too short refuses, never cuts");
    CHECK(strstr(door("setup " DLC " bsense=-,12:2"), "a value this field does not take") && strstr(door("setup " DLC " bsense=-,-"), "a value this field does not take"),
          "a battery reading in no form board_io takes is refused");   /* @req HW-183 */
}

/* @req HW-147. A USB packet lost from the longest line (the Tab5's) is refused for a field it did carry; len= names it. */
static void test_line_cut_short(void)
{
    char sealed[SETUP_LINE_MAX], hole[SETUP_LINE_MAX], tail[SETUP_LINE_MAX];
    size_t whole = strlen(TAB5_LINE), verb = strlen("setup ");
    CHECK(whole == 438 && strstr(TAB5_LINE, "expbus") == TAB5_LINE + 217, "the line is the one the board service sends");
    snprintf(sealed, sizeof(sealed), "setup len=%zu %s", whole - verb, TAB5_LINE + verb);

    memset(&s_stored, 0, sizeof(s_stored));
    s_config_stores = 0;
    CHECK(strstr(door(TAB5_LINE), "\"stored\":true") && s_stored.expander_bus[1] == 32, "the whole line is stored");
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(sealed), "\"stored\":true") && s_stored.expander_bus[0] == 31, "and so is the whole line with its length");

    memset(&s_stored, 0, sizeof(s_stored));
    s_config_stores = 0;
    snprintf(hole, sizeof(hole), "%.178s%s", TAB5_LINE, TAB5_LINE + 242);   /* a 64-byte USB packet lost, from inside dsi= */
    CHECK(strstr(door(hole), "a value this field does not take\",\"field\":\"dsi\"") && !s_config_stores, "a line missing a packet is refused, for a field it did carry");
    snprintf(hole, sizeof(hole), "%.178s%s", sealed, sealed + 242);
    const char *said = door(hole);
    CHECK(strstr(said, "the line arrived cut short") && strstr(said, "\"sent\":432") && strstr(said, "\"got\":368") && !s_config_stores,
          "with its length first the same loss is named, with both counts, and nothing is stored");
    snprintf(tail, sizeof(tail), "%.241s", sealed);
    CHECK(strstr(door(tail), "the line arrived cut short") && !s_config_stores, "a lost tail is named too");
    CHECK(strstr(door("setup len=4 w=1"), "cut short") && strstr(door("setup len= w=1"), "cut short") && !s_config_stores,
          "a wrong or empty count is a loss");
}

/* @req HW-69. The first signal is mandatory on every bus but DSI, where it is a reset that may sit behind the expander. */
static void test_first_signal_by_bus(void)
{
    panel_config_t config = {.width = 720, .height = 1280, .bus = PANEL_BUS_DSI};
    config.sig[0] = -1;
    CHECK(panel_config_describes_panel(&config), "a dsi panel with no reset pin describes a panel");
    config.bus = PANEL_BUS_SPI;
    CHECK(!panel_config_describes_panel(&config), "an spi panel with no first signal does not");
    config.sig[0] = 7;
    CHECK(panel_config_describes_panel(&config), "and with one it does");
    config.width = 0;
    CHECK(!panel_config_describes_panel(&config), "a width of 0 never does");
}

/* @req OTA-16 @req HW-72. A stored e-paper configuration reads as the same line after the loader fills a field the image added. */
static void test_digest_survives_new_field(void)
{
    static const char PAPER_LINE[] = "setup id=trmnl-og-75 ctrl=UC8179 bus=spi w=800 h=480 dw=0 sig=7,9,-1,44,10,38,-1,4 bl_low=0 "
            "swap_xy=0 mirror_x=0 mirror_y=0 bgr=0 swap_bytes=0 invert=0 wmm=163 hmm=98 dmm=190 shape=rect keys=2,3,5 pwr=43:1";
    char before[9], after[9], line[SETUP_LINE_MAX];
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(PAPER_LINE), "\"stored\":true"), "the e-paper line is stored");
    panel_config_t loaded = s_stored;
    static const int LOADER_BATTERY[4] = {-1, 0, -1, 0};   /* panel_config.c's value for a key the stored blob lacks */
    memcpy(loaded.battery, LOADER_BATTERY, sizeof(loaded.battery));
    CHECK(config_digest(&s_stored, before) && config_digest(&loaded, after) && !strcmp(before, after),
          "a battery nobody declared leaves the digest as the older image wrote it");
    CHECK(panel_setup_line(&loaded, line, sizeof(line)) > 0 && !strstr(line, "batt="), "and the line says nothing of it");
}

/* @req HW-143
 * Each key of the field table has the class the register gives it; a key added or reclassified fails here. */
static void test_field_classes(void)
{
    static const char CONFIRM_KEYS[] = " id ctrl bus w h dw sig data bl_low swap_xy mirror_x mirror_y swap_bytes rot rotm rotby madctl "
            "tsda tscl trst tctrl tirq tadr tcs tmiso tsck tmosi tcal pxby dsicopy epd rgb rgbrst bb gap ispi keys dsi exp expa expbus expio explow expup "
            "exhold pwr sdio knob blhz thz tswap_xy tmirror_x tmirror_y ";
    static const char FREE_KEYS[] = " bgr invert wmm hmm dmm pxa shape epdopt batt out wake part bsense chg colink light ";
    size_t listed = 0;
    for (const char *at = CONFIRM_KEYS; *at; at++) {
        listed += *at == ' ' && at[1] ? 1 : 0;
    }
    for (const char *at = FREE_KEYS; *at; at++) {
        listed += *at == ' ' && at[1] ? 1 : 0;
    }
    CHECK(listed == NFIELDS, "the lists name every field once and no other");
    for (size_t field_index = 0; field_index < NFIELDS; field_index++) {
        char word[24];
        snprintf(word, sizeof(word), " %s ", FIELDS[field_index].key);
        bool confirm = strstr(CONFIRM_KEYS, word) != NULL, free_field = strstr(FREE_KEYS, word) != NULL;
        CHECK(confirm != free_field && FIELDS[field_index].confirm == confirm, FIELDS[field_index].key);
    }
}

/* @req HW-143
 * With the real field table: a field that does not ask starts no trial and moves no digest; one that does, does both. */
static void test_free_fields_start_no_trial(void)
{
    char before[9], after[9];
    stored_dlc();
    screen_confirm_bench_kept();   /* the glass confirmed it */
    CHECK(config_digest(&s_stored, before), "the stored line has a digest");
    CHECK(strstr(door("setup bgr=0 invert=1 dmm=61 shape=rect"), "\"stored\":true") && !on_trial() && s_stored.diagonal_mm == 61,
          "colour order, inversion, size and shape: stored, no trial");
    CHECK(config_digest(&s_stored, after) && !strcmp(before, after), "and the digest of what was kept has not moved");
    CHECK(strstr(door("setup invert=0"), "\"asks\":false"), "the answer says that the glass will not ask");
    CHECK(strstr(door("setup mirror_x=1"), "\"asks\":true") && on_trial(), "and that it will, for a field that asks");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "its restart asks");
    char again[SETUP_LINE_MAX + 8] = "setup ";
    CHECK(panel_setup_line(&s_stored, again + 6, SETUP_LINE_MAX) > 0, "the line on trial");
    s_restarts = 0;
    CHECK(strstr(door(again), "\"asks\":true") && s_restarts == 0 && screen_confirm_boot() == CONFIRM_BOOT_REVERT,
          "sent again it restarts nothing, and a crash after it still goes back");
    trial_end();
    memset(&s_stored, 0, sizeof(s_stored));
    door("setup id=dlc35010r ctrl=ILI9488 bus=i80 w=480 h=320 dw=16 sig=18,48,45,-1,-1,46,-1 "
         "data=47,21,14,13,12,11,10,9,3,8,16,15,7,6,5,4 swap_xy=1 mirror_y=1 tsda=38 tscl=39");   /* a line whose last word asks */
    screen_confirm_bench_kept();
    trial_end();
    CHECK(config_digest(&s_stored, before) && strstr(door("setup batt=4,0,-1,0"), "\"stored\":true") && !on_trial() &&
          config_digest(&s_stored, after) && !strcmp(before, after), "a free word after the last word that asks leaves its digest as it was");
    s_chip = SETUP_CHIP_NONE;
}

/* @req HW-143 @req HW-186
 * chg= is FREE: a charging-only line starts no trial and moves no digest, beside an exhold= that stays as stored; a pin the board
 * file does not mark is refused, and exhold= still asks. */
static void test_charge_field_starts_no_trial(void)
{
    static const char OLD_HOLDS[] = "0x44:0:1,0x44:3:1,0x44:5:0,0x44:7:1";
    char before[9], after[9], back[SETUP_LINE_MAX];
    memset(&s_stored, 0, sizeof(s_stored));
    door(TAB5_LINE);
    strcpy(s_stored.expander_holds, OLD_HOLDS);   /* a Tab5 set up before chg= */
    s_stored.charge_holds[0] = '\0';
    s_prev_kept = false;
    fake_nvs_reset();
    screen_confirm_bench_kept();
    CHECK(config_digest(&s_stored, before), "the Tab5 has a kept digest");
    CHECK(strstr(door("setup chg=0x44:7:1,0x44:5:0"), "\"stored\":true") && !on_trial() && !strcmp(s_stored.charge_holds, "0x44:7:1,0x44:5:0"),
          "a line of chg= alone is stored, no trial");
    CHECK(!strcmp(s_stored.expander_holds, OLD_HOLDS) && config_digest(&s_stored, after) && !strcmp(before, after),
          "the stored exhold= is as it was, and the digest of what was kept has not moved");
    CHECK(panel_setup_line(&s_stored, back, sizeof(back)) > 0 && strstr(back, " chg=0x44:7:1,0x44:5:0"), "and the line says chg= back");
    CHECK(strstr(door("setup chg=0x44:7:0"), "\"stored\":true") && !on_trial() && !strcmp(s_stored.charge_holds, "0x44:7:0"), "so is a switch held low");
    static const char *const REFUSED[] = {"setup chg=0x44:0:1", "setup chg=0x44:3:1", "setup chg=0x44:7:1,0x44:0:1", "setup chg=0x43:7:1"};
    for (size_t refused = 0; refused < sizeof REFUSED / sizeof REFUSED[0]; refused++) {
        CHECK(strstr(door(REFUSED[refused]), "no charger switch of this board") && !on_trial() && !strcmp(s_stored.charge_holds, "0x44:7:0"), REFUSED[refused]);
    }
    CHECK(strstr(door("setup chg=0x44:7"), "\"stored\":false") && strcmp(s_stored.charge_holds, "0x44:7"), "a malformed chg= is refused");
    CHECK(strstr(door("setup exhold=0x44:0:0,0x44:3:1") , "\"stored\":true") && on_trial(), "while a changed exhold= goes on trial");
    stored_dlc();
    CHECK(strstr(door("setup chg=0x44:7:1"), "no charger switch of this board") && !s_stored.charge_holds[0], "and a board that marks none takes none");
    s_chip = SETUP_CHIP_NONE;
}

static void test_asking_fields_start_a_trial(void)
{
    char before[9], after[9];
    stored_dlc();
    screen_confirm_bench_kept();
    CHECK(config_digest(&s_stored, before), "the stored line has a digest");
    CHECK(strstr(door("setup mirror_x=1"), "\"stored\":true") && on_trial(), "a mirrored axis is on trial");
    CHECK(config_digest(&s_stored, after) && strcmp(before, after), "and moves the digest");
    CHECK(strstr(door("setup restore"), "\"restored\":true") && !on_trial(), "cancelled at once");
    CHECK(strstr(door("setup tsda=40"), "\"stored\":true") && on_trial(), "so is a touch pin");
    CHECK(panel_setup_key_confirms("tsda") && !panel_setup_key_confirms("batt") && panel_setup_key_confirms("not-a-field"),
          "and a key the table lacks asks");
    s_chip = SETUP_CHIP_NONE;
}

/* The line the flashing page builds from boards/dis08070h.yml (tools/test_mksite.py holds it). @req HW-40 */
static const char *const EK9716_LINE = "setup id=dis08070h ctrl=EK9716BD3+EK73002ACGB bus=rgb w=800 h=480 dw=16 "
        "sig=41,40,39,0,2,-1,-1 data=15,7,6,5,4,9,46,3,8,16,1,14,21,47,48,45 "
        "tsda=19 tscl=20 tctrl=GT911 wmm=154 hmm=86 dmm=176 pxa=1078 shape=rect "
        "rgb=15000000,48,40,40,31,13,1,8 rgbrst=1 bb=4";

static void test_setup_ek9716(void)
{
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(EK9716_LINE), "\"stored\":true"), "the CrowPanel 7.0 line is stored: a TCON needs no init bus");
    CHECK(s_stored.bus == PANEL_BUS_RGB && !strcmp(s_stored.controller, "EK9716BD3+EK73002ACGB")
          && s_stored.sig[3] == 0 && s_stored.sig[4] == 2 && s_stored.init_spi[0] == -1,
          "with its whole controller name, PCLK on GPIO 0, backlight 2 and no init bus");
    CHECK(s_stored.rgb.pclk_hz == 15000000 && s_stored.rgb.hpw == 48 && s_stored.rgb.vbp == 13
          && !s_stored.rgb.hsync_idle_low && s_stored.rgb.pclk_neg && s_stored.rgb.restart_vsync
          && s_stored.rgb.bb_lines == 4 && s_stored.touch_sda == 19 && s_stored.touch_scl == 20,
          "and Elecrow's timing, the DMA guards and the GT911 bus");
}

/* @req HW-180. The backlight's PWM rate rides the line as hertz, goes on trial, and is said back only when stated. */
static void test_setup_backlight_pwm(void)
{
    char back[SETUP_LINE_MAX], line[600];
    stored_dlc();
    screen_confirm_bench_kept();
    CHECK(strstr(door("setup blhz=5000"), "\"stored\":true") && s_stored.backlight_pwm_hz == 5000 && on_trial(),
          "blhz=5000 goes on trial: a PWM on a backlight that cannot take one can leave the glass dark");
    CHECK(panel_setup_line(&s_stored, back, sizeof(back)) > 0 && strstr(back, " blhz=5000"), "and said back");
    CHECK(strstr(door("setup restore"), "\"restored\":true") && s_stored.backlight_pwm_hz == 0 && !on_trial(),
          "and a rate the glass did not keep is undone");
    CHECK(strstr(door("setup blhz=0"), "\"stored\":true") && s_stored.backlight_pwm_hz == 0 &&
              panel_setup_line(&s_stored, back, sizeof(back)) > 0 && !strstr(back, "blhz"), "blhz=0 is a switch and says nothing back");
    snprintf(line, sizeof(line), "%s", door("setup blhz=fast"));
    CHECK(strstr(line, "\"field\":\"blhz\"") && s_stored.backlight_pwm_hz == 0, "a word is refused, naming blhz");
    s_chip = SETUP_CHIP_NONE;
}

/* A kept DLC board, then a line of touch keys alone: `kept` is the configuration before it. */
static void touch_keys_proposed(panel_config_t *kept)
{
    stored_dlc();
    screen_confirm_bench_kept();
    *kept = s_stored;
    door("setup tswap_xy=1 tmirror_y=1");
}

/* @req HW-191. The touch-only keys ask, so a line of them goes on trial with the keys it names set and the others clear. */
static void test_touch_keys_go_on_trial(void)
{
    panel_config_t kept;
    CHECK(panel_setup_key_confirms("tswap_xy") && panel_setup_key_confirms("tmirror_x") && panel_setup_key_confirms("tmirror_y"),
          "the three keys ask, so a setting that does not fix the touch is reverted by the corner taps");
    touch_keys_proposed(&kept);
    CHECK(on_trial(), "a line of touch keys alone is on trial");
    CHECK(s_stored.touch_swap_axes && !s_stored.touch_mirror_x && s_stored.touch_mirror_y, "with the keys it names set and the others clear");
    s_chip = SETUP_CHIP_NONE;
}

/* @req HW-191. The picture's wiring, rotation and pins stay as stored. */
static void test_touch_keys_leave_the_picture(void)
{
    panel_config_t kept;
    touch_keys_proposed(&kept);
    CHECK(s_stored.swap_xy == kept.swap_xy && s_stored.mirror_x == kept.mirror_x && s_stored.mirror_y == kept.mirror_y,
          "the picture's wiring is as stored");
    CHECK(s_stored.rotation == kept.rotation && s_stored.rotation_mount == kept.rotation_mount && !memcmp(s_stored.sig, kept.sig, sizeof kept.sig),
          "and so are its rotation and pins");
    s_chip = SETUP_CHIP_NONE;
}

/* @req HW-191. Said back as set, the clear ones not; keys the glass did not keep are undone; a key already clear is no change. */
static void test_touch_keys_said_back_and_undone(void)
{
    char back[SETUP_LINE_MAX];
    panel_config_t kept;
    touch_keys_proposed(&kept);
    CHECK(panel_setup_line(&s_stored, back, sizeof(back)) > 0 && strstr(back, " tswap_xy=1") && strstr(back, " tmirror_y=1"), "said back as set");
    CHECK(!strstr(back, "tmirror_x"), "and the clear one not");
    CHECK(strstr(door("setup restore"), "\"restored\":true") && !on_trial(), "a trial the glass did not keep is cancelled");
    CHECK(!s_stored.touch_swap_axes && !s_stored.touch_mirror_y, "and the keys are undone");
    CHECK(strstr(door("setup tswap_xy=0"), "\"stored\":true") && !on_trial(), "a key already clear is no change");
    CHECK(panel_setup_line(&s_stored, back, sizeof(back)) > 0 && !strstr(back, "tswap_xy"), "and says nothing back");
    s_chip = SETUP_CHIP_NONE;
}

/* @req HW-191. Anything but 0 or 1 is refused, naming the key, and nothing is stored. */
static void test_setup_touch_only_keys_refused(void)
{
    static const char *const REFUSED[] = {"setup tswap_xy=2", "setup tmirror_x=yes", "setup tmirror_y="};
    stored_dlc();
    screen_confirm_bench_kept();
    for (size_t refused = 0; refused < sizeof REFUSED / sizeof REFUSED[0]; refused++) {
        char line[600];
        snprintf(line, sizeof(line), "%s", door(REFUSED[refused]));
        CHECK(strstr(line, "\"stored\":false") && strstr(line, "\"field\":\"t"), REFUSED[refused]);
        CHECK(!s_stored.touch_swap_axes && !s_stored.touch_mirror_x && !s_stored.touch_mirror_y, "and nothing is stored");
    }
    s_chip = SETUP_CHIP_NONE;
}

/* @req HW-64. The touch I2C clock rides the line as hertz, goes on trial, and is said back only when stated. */
static void test_setup_touch_clock(void)
{
    char back[SETUP_LINE_MAX], line[600];
    stored_dlc();
    screen_confirm_bench_kept();
    CHECK(strstr(door("setup thz=400000"), "\"stored\":true") && s_stored.touch_clock_hz == 400000 && on_trial(),
          "thz=400000 goes on trial: a clock the touch controller cannot take leaves it deaf");
    CHECK(panel_setup_line(&s_stored, back, sizeof(back)) > 0 && strstr(back, " thz=400000"), "and said back");
    CHECK(strstr(door("setup restore"), "\"restored\":true") && s_stored.touch_clock_hz == 0 && !on_trial(),
          "and a clock the glass did not keep is undone");
    CHECK(strstr(door("setup thz=0"), "\"stored\":true") && s_stored.touch_clock_hz == 0 &&
              panel_setup_line(&s_stored, back, sizeof(back)) > 0 && !strstr(back, "thz"), "thz=0 is each driver's default and says nothing back");
    snprintf(line, sizeof(line), "%s", door("setup thz=fast"));
    CHECK(strstr(line, "\"field\":\"thz\"") && s_stored.touch_clock_hz == 0, "a word is refused, naming thz");
    s_chip = SETUP_CHIP_NONE;
}

/* @req HW-95. Its pixel is 1078/1000 as wide as tall. */
static void test_setup_aspect(void)
{
    memset(&s_stored, 0, sizeof(s_stored));
    door(EK9716_LINE);
    char back[SETUP_LINE_MAX];
    CHECK(s_stored.pixel_aspect == 1078 && panel_setup_line(&s_stored, back, sizeof(back)) > 0 && strstr(back, " pxa=1078 "),
          "a pixel 1078/1000 as wide as tall is stored and said back (HW-95)");
    const char *aspect = strstr(EK9716_LINE, "pxa=1078");
    char wide[600];
    snprintf(wide, sizeof(wide), "%.*spxa=1334%s", (int) (aspect - EK9716_LINE), EK9716_LINE, aspect + 8);
    CHECK(strstr(door(wide), "\"field\":\"pxa\"") && s_stored.pixel_aspect == 1078, "a pixel past 4:3 is refused, naming pxa");
    /* @req HW-95. pxby: who corrects a tall pixel, a word of its own. */
    snprintf(wide, sizeof(wide), "%s pxby=stretch", EK9716_LINE);
    CHECK(strstr(door(wide), "\"stored\":true") && !strcmp(s_stored.pixel_by, "stretch") && panel_setup_line(&s_stored, back, sizeof(back)) > 0 &&
              strstr(back, " pxby=stretch"), "pxby=stretch is stored and said back");
    snprintf(wide, sizeof(wide), "%s pxby=off", EK9716_LINE);
    CHECK(strstr(door(wide), "\"stored\":true") && !strcmp(s_stored.pixel_by, "off"), "pxby=off is stored");
    door(EK9716_LINE);
    CHECK(!s_stored.pixel_by[0] && panel_setup_line(&s_stored, back, sizeof(back)) > 0 && !strstr(back, "pxby"),
          "a line without pxby is auto, and says nothing back");
    snprintf(wide, sizeof(wide), "%s pxby=ppa", EK9716_LINE);
    CHECK(strstr(door(wide), "\"stored\":true") && !strcmp(s_stored.pixel_by, "ppa"), "pxby=ppa is stored");
    door(EK9716_LINE);   /* back to auto, so a refusal below shows nothing was stored */
    snprintf(wide, sizeof(wide), "%s pxby=draw", EK9716_LINE);
    CHECK(strstr(door(wide), "\"field\":\"pxby\"") && !s_stored.pixel_by[0], "pxby=draw is refused, naming pxby, nothing stored");
    snprintf(wide, sizeof(wide), "%s pxby=stretchstretch", EK9716_LINE);
    CHECK(strstr(door(wide), "\"field\":\"pxby\"") && !s_stored.pixel_by[0], "a word longer than the field is refused");
}

/* @req HW-93. dsicopy: who copies a DSI flush into the framebuffer. */
static void test_setup_dsicopy(void)
{
    char back[SETUP_LINE_MAX], wide[600];
    snprintf(wide, sizeof(wide), "%s dsicopy=cpu", EK9716_LINE);
    CHECK(strstr(door(wide), "\"stored\":true") && !strcmp(s_stored.dsi_copy, "cpu") && panel_setup_line(&s_stored, back, sizeof(back)) > 0 &&
              strstr(back, " dsicopy=cpu"), "dsicopy=cpu is stored and said back");
    snprintf(wide, sizeof(wide), "%s dsicopy=ppa", EK9716_LINE);
    CHECK(strstr(door(wide), "\"stored\":true") && !strcmp(s_stored.dsi_copy, "ppa"), "dsicopy=ppa is stored");
    door(EK9716_LINE);
    CHECK(!s_stored.dsi_copy[0] && panel_setup_line(&s_stored, back, sizeof(back)) > 0 && !strstr(back, "dsicopy"),
          "a line without dsicopy is auto, and says nothing back");
    snprintf(wide, sizeof(wide), "%s dsicopy=dma", EK9716_LINE);
    CHECK(strstr(door(wide), "\"field\":\"dsicopy\"") && !s_stored.dsi_copy[0], "dsicopy=dma is refused, naming dsicopy, nothing stored");
    snprintf(wide, sizeof(wide), "%s dsicopy=cpucpucpu", EK9716_LINE);
    CHECK(strstr(door(wide), "\"field\":\"dsicopy\"") && !s_stored.dsi_copy[0], "a dsicopy word longer than the field is refused");
}

/* @req HW-39. The glass proves itself by its targets: the page's old proof line is an unknown command. */
static void test_proof(void)
{
    CHECK(strstr(door("proof - 07"), "unknown command"), "no screen proof is drawn");
}

/* The line the flashing page builds from boards/dis03024h.yml (tools/test_mksite.py holds it). @req HW-40 */
static void test_setup_xpt2046(void)
{
    static const char *LINE = "setup id=dis03024h ctrl=ILI9341V bus=spi w=240 h=320 dw=0 sig=14,13,-1,15,2,-1,27 "
        "mirror_x=1 bgr=1 tctrl=XPT2046 "
        "tcs=33 tmiso=12 dmm=61 shape=rect";
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(LINE), "\"stored\":true"), "the CrowPanel 2.4 line is stored");
    CHECK(s_stored.bus == PANEL_BUS_SPI && s_stored.sig[2] == -1 && s_stored.touch_cs == 33
          && s_stored.touch_miso == 12 && s_stored.touch_sda == -1 && !strcmp(s_stored.touch_controller, "XPT2046"),
          "with its XPT2046 on the panel's bus: cs 33, the bus's MISO 12, no I2C");
    char cut[SETUP_LINE_MAX];
    strlcpy(cut, LINE, sizeof(cut));
    *strstr(cut, " tcs=") = '\0';
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(cut), "\"stored\":true") && s_stored.touch_cs == -1 && s_stored.touch_miso == -1,
          "a line without tcs has no SPI touch");
    CHECK(s_stored.touch_calibration[0] == -1 && s_stored.touch_calibration[4] == -1, "nor a fit: none was said");
}

/* @req HW-281: each pin of a touch bus is judged as any other pin, and none is the display's. */
static void test_setup_touch_pins(void)
{
    memset(&s_stored, 0, sizeof(s_stored));
    s_chip = SETUP_CHIP_S3;
    CHECK(strstr(door("setup id=s3 ctrl=ILI9341V bus=spi w=240 h=320 sig=14,13,-1,15,2,-1,21 tctrl=XPT2046 tcs=33 tmiso=39 tsck=30 tmosi=12"),
                 "\"gpio\":30") && !s_stored.id[0], "a clock on an S3 flash pin is refused");
    CHECK(strstr(door("setup id=s3 ctrl=ILI9341V bus=spi w=240 h=320 sig=14,13,-1,15,2,-1,21 tctrl=XPT2046 tcs=33 tmiso=30 tsck=4 tmosi=12"),
                 "\"gpio\":30") && !s_stored.id[0], "and its data line");
    CHECK(strstr(door("setup id=s3 ctrl=ILI9341V bus=spi w=240 h=320 sig=14,13,-1,15,2,-1,21 tctrl=XPT2046 tcs=29 tmiso=39"),
                 "\"gpio\":29") && !s_stored.id[0], "and a chip select, on the display's bus too");
    CHECK(strstr(door("setup id=s3 ctrl=ILI9341V bus=spi w=240 h=320 sig=14,13,-1,15,2,-1,21 tctrl=XPT2046 tcs=33 tmiso=39 tsck=14 tmosi=13"),
                 "none of them a display pin") && !s_stored.id[0], "the display's own clock is no second bus");
    s_chip = SETUP_CHIP_NONE;
}

/* @req HW-281: a touch chip on SPI pins of its own, whole or refused, on any display bus. */
static void test_setup_touch_bus(void)
{
    static const char *LINE = "setup id=glass ctrl=ILI9341V bus=spi w=240 h=320 sig=14,13,-1,15,2,-1,27 tctrl=XPT2046 tcs=33 tmiso=39 ";
    char line[SETUP_LINE_MAX], back[SETUP_LINE_MAX];
    memset(&s_stored, 0, sizeof(s_stored));
    snprintf(line, sizeof(line), "%stsck=25 tmosi=32", LINE);
    CHECK(strstr(door(line), "\"stored\":true") && s_stored.touch_sck == 25 && s_stored.touch_mosi == 32 && s_stored.touch_miso == 39,
          "the touch chip's own bus is stored");
    CHECK(panel_setup_line(&s_stored, back, sizeof(back)) > 0 && strstr(back, " tsck=25 tmosi=32"), "and said back");
    CHECK(strstr(door("setup tmosi=26"), "\"stored\":true") && s_stored.touch_mosi == 26 && s_stored.touch_sck == 25, "one of its pins can be corrected alone");
    CHECK(strstr(door("setup tmosi=-1"), "half a touch bus") && s_stored.touch_mosi == 26, "but not taken away alone");
    memset(&s_stored, 0, sizeof(s_stored));
    snprintf(line, sizeof(line), "%stsck=25", LINE);
    CHECK(strstr(door(line), "half a touch bus") && !s_stored.id[0], "a clock with no data out is refused");
    snprintf(line, sizeof(line), "%stmosi=32", LINE);
    CHECK(strstr(door(line), "half a touch bus") && !s_stored.id[0], "and data out with no clock");
    snprintf(line, sizeof(line), "%.*s", (int) strlen(LINE) - 1, LINE);
    CHECK(strstr(door(line), "\"stored\":true") && s_stored.touch_sck == -1 && s_stored.touch_mosi == -1, "without the two the touch is on the display's bus");
}

/* @req HW-40: tcal=, as the probe's xpt2046 fit reports it. */
static void test_setup_touch_fit(void)
{
    static const char *LINE = "setup id=dis03024h ctrl=ILI9341V bus=spi w=240 h=320 sig=14,13,-1,15,2,-1,27 tctrl=XPT2046 "
        "tcs=33 tmiso=12";
    char fitted[SETUP_LINE_MAX], line[SETUP_LINE_MAX];
    snprintf(fitted, sizeof(fitted), "%s tcal=369,3862,3820,557,0", LINE);
    memset(&s_stored, 0, sizeof(s_stored));
    CHECK(strstr(door(fitted), "\"stored\":true") && s_stored.touch_calibration[0] == 369 && s_stored.touch_calibration[1] == 3862
          && s_stored.touch_calibration[2] == 3820 && s_stored.touch_calibration[3] == 557 && s_stored.touch_calibration[4] == 0,
          "tcal= stores the fit's five numbers");
    CHECK(panel_setup_line(&s_stored, line, sizeof(line)) > 0 && strstr(line, " tcal=369,3862,3820,557,0"),
          "and the line the configuration makes says it back");
    static const char *const REFUSED[] = {"tcal=369,3862,3820,557", "tcal=369,3862,3820,557,0,1", "tcal=369,500,3820,557,0",
                                          "tcal=369,3862,3820,557,2", "tcal=a,3862,3820,557,0"};
    for (size_t index = 0; index < sizeof(REFUSED) / sizeof(REFUSED[0]); index++) {
        snprintf(fitted, sizeof(fitted), "%s %s", LINE, REFUSED[index]);
        snprintf(line, sizeof(line), "%s is refused: four numbers, six, a span under 400, a swap of 2, a word", REFUSED[index]);
        CHECK(strstr(door(fitted), "\"field\":\"tcal\"") != NULL, line);
    }
}

/* The lines tools/experimental_boards.py prints ("<chip>\t<line>"), when GENERATED_SETUP_LINES names them: each is stored
 * on its own chip, with the S3's octal PSRAM in use and the classic ESP32's free, as the images are built. @req HW-74 */
static void test_generated_lines(void)
{
    const char *path = getenv("GENERATED_SETUP_LINES");
    FILE *file = path ? fopen(path, "r") : NULL;
    if (!file) {
        return;
    }
    static const struct { const char *name; setup_chip_t chip; } CHIPS[] = {
        {"ESP32", SETUP_CHIP_ESP32}, {"S2", SETUP_CHIP_S2}, {"S3", SETUP_CHIP_S3}, {"C3", SETUP_CHIP_C3}, {"P4", SETUP_CHIP_P4}};
    setup_chip_t chip_was = s_chip;
    bool psram_was = s_ext;
    char row[SETUP_LINE_MAX], line[SETUP_LINE_MAX];
    int stored = 0;
    while (fgets(row, sizeof(row), file)) {
        char *tab = strchr(row, 9);
        row[strcspn(row, "\n")] = 0;
        CHECK(tab, "a row is <chip>[+psram], a tab, the line");
        if (!tab) {
            continue;
        }
        *tab = 0;
        char *held = strchr(row, '+');   /* "<chip>+psram": the chip's PSRAM bus is held (HW-94) */
        s_ext = held != NULL;
        if (held) {
            *held = 0;
        }
        s_chip = SETUP_CHIP_NONE;
        for (size_t entry = 0; entry < sizeof(CHIPS) / sizeof(CHIPS[0]); entry++) {
            if (!strcmp(CHIPS[entry].name, row)) {
                s_chip = CHIPS[entry].chip;
            }
        }
        snprintf(line, sizeof(line), "setup %s", tab + 1);
        memset(&s_stored, 0, sizeof(s_stored));
        const char *said = door(line);
        CHECK(strstr(said, "\"stored\":true"), tab + 1);
        stored += strstr(said, "\"stored\":true") != NULL;
    }
    fclose(file);
    s_chip = chip_was;
    s_ext = psram_was;
    printf("  generated lines stored: %d\n", stored);
}

static void run_feed(void *line) { panel_setup_feed(line); }
static void run_tab5(void *unused) { (void) unused; static char line[SETUP_LINE_MAX]; strlcpy(line, TAB5_LINE, sizeof(line)); dispatch(line); }
static void run_tab5_sealed(void *unused)
{
    (void) unused;
    static char line[SETUP_LINE_MAX];
    snprintf(line, sizeof(line), "setup len=%zu %s", strlen(TAB5_LINE) - 6, TAB5_LINE + 6);
    dispatch(line);
}

/* What `run` logs (ESP_LOGx goes to stderr on the host) is kept in s_logged. */
static char s_logged[1024];
static void logged_by(void (*run)(void *), void *argument)
{
    fflush(stderr);
    int saved = dup(2);
    FILE *cap = tmpfile();
    dup2(fileno(cap), 2);
    run(argument);
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    rewind(cap);
    size_t length = fread(s_logged, 1, sizeof(s_logged) - 1, cap);
    s_logged[length] = '\0';
    fclose(cap);
}

/* @req HW-11 @req HW-147. An expected field the stored line lacks is logged once and listed; the caps say which keys this image reads. */
static void test_announce_lacks(void)
{
    panel_config_t config = {.width = 480, .height = 320, .from_nvs = true, .bus = PANEL_BUS_SPI};
    strlcpy(config.id, "dlc35010r", sizeof(config.id));
    s_lacks_logged = false;
    logged_by(announce, &config);
    CHECK(strstr(s_logged, "no size: the panel assumes 150 dpi"), "the first announce logs what is missing and what follows");
    const char *said = said_by(announce, &config);
    CHECK(strstr(said, "\"lacks\":[\"size\"]}"), "a stored line with no size lacks it");
    CHECK(strstr(said, "\"caps\":[\"setup_batt\",\"setup_blhz\",\"setup_bsense\",\"setup_chg\",\"setup_colink\",\"setup_dsicopy\",\"setup_knob\",\"setup_light\",\"setup_out\",\"setup_part\",\"setup_pxa\",\"setup_pxby\",\"setup_rotby_ppa\",\"setup_thz\",\"setup_tmirror_x\",\"setup_tmirror_y\",\"setup_tsck\",\"setup_tswap_xy\",\"setup_wake\"]"), "and the caps name every key a sender may drop");
    logged_by(announce, &config);
    CHECK(!strstr(s_logged, "no size"), "and the log does not say it again");
    config.width_mm = 100;
    CHECK(strstr(said_by(announce, &config), "\"lacks\"") != NULL, "a width without a height is no size");
    config.height_mm = 60;
    CHECK(!strstr(said_by(announce, &config), "lacks"), "both are");
    config.width_mm = config.height_mm = 0;
    config.diagonal_mm = 61;
    CHECK(!strstr(said_by(announce, &config), "lacks"), "and so is a diagonal");
    memset(config.coprocessor_pins, 0xff, sizeof(config.coprocessor_pins));   /* -1 each: the loader's default */
    CHECK(!strstr(said_by(announce, &config), "lacks"), "a board on another bus needs no coprocessor pins");
    config.bus = PANEL_BUS_DSI;
    CHECK(strstr(said_by(announce, &config), "\"lacks\":[\"sdio\"]"), "a DSI board with no coprocessor pins lacks them");
    memset(config.coprocessor_pins, 0, sizeof(config.coprocessor_pins));
    CHECK(!strstr(said_by(announce, &config), "lacks"), "none of its seven pins is -1 then");
    config.coprocessor_pins[6] = -1;
    CHECK(strstr(said_by(announce, &config), "\"lacks\":[\"sdio\"]"), "and one is enough to start no Wi-Fi chip");
    config.coprocessor_pins[6] = 15;
    config.diagonal_mm = 0;
    CHECK(strstr(said_by(announce, &config), "\"lacks\":[\"size\"]"), "the size can lack alone");
    config.from_nvs = false;
    CHECK(!strstr(said_by(announce, &config), "lacks"), "a board with no stored line lacks nothing it was not given");
}

/* @req HW-147. 511 bytes are a line; one more is refused by name from every way in, and the next line is read. */
static void test_line_too_long(void)
{
    char longest[SETUP_LINE_MAX + 8];
    memset(longest, ' ', sizeof(longest));
    memcpy(longest, "hello", 5);
    longest[SETUP_LINE_BYTES] = '\0';
    CHECK(panel_setup_feed(longest) == true, "the feed takes a command at the limit");
    longest[SETUP_LINE_BYTES] = ' ';
    longest[SETUP_LINE_BYTES + 1] = '\0';
    memset(&s_stored, 0, sizeof(s_stored));
    s_config_stores = 0;
    const char *said = said_by(run_feed, longest);
    CHECK(strstr(said, "\"err\":\"line too long\"") && strstr(said, "\"stored\":false") && strstr(said, "\"max\":511") && !strstr(said, "hello"),
          "one byte over is refused by name and run by nothing");
    CHECK(strstr(door("hello"), "\"fwk\":\"panel\""), "and the door still answers");

    char fields[SETUP_LINE_MAX + 8];
    memset(fields, 'a', sizeof(fields));
    fields[SETUP_LINE_MAX] = '\0';
    CHECK(strstr(remote(fields), "line too long") && !s_config_stores, "a line from the broker is refused the same way");
}

static const char *s_script;
static size_t s_script_at;
static int script_read(uint8_t *bytes, size_t count)
{
    if (count && s_script[s_script_at]) {
        bytes[0] = (uint8_t) s_script[s_script_at++];
        return 1;
    }
    pthread_exit(NULL);   /* the reader has run every line it was given */
}
static void *script_reader(void *argument)
{
    static volatile bool typed;
    (void) argument;
    s_console[0] = (console_t) {.read = script_read, .typed = &typed};   /* the one console, as a board with UART0 only */
    s_consoles = 1;
    setup_task(calloc(1, sizeof(console_line_t)));
    return NULL;
}

/* @req HW-147. The serial reader used to cut at 511 and run what was left. */
static void test_serial_too_long(void)
{
    static char script[2 * SETUP_LINE_MAX + 64];
    memset(script, 'x', sizeof(script));
    memcpy(script, "setup id=", 9);
    snprintf(script + SETUP_LINE_MAX + 20, sizeof(script) - SETUP_LINE_MAX - 20, "\nhello\n");
    s_dispatch_lock = xSemaphoreCreateMutex();
    s_script = script;
    s_script_at = 0;
    memset(&s_stored, 0, sizeof(s_stored));
    s_config_stores = 0;
    fflush(stdout);
    FILE *cap = tmpfile(), *out = stdout;
    stdout = cap;
    pthread_t reader;
    pthread_create(&reader, NULL, script_reader, NULL);
    pthread_join(reader, NULL);
    fflush(cap);
    stdout = out;
    rewind(cap);
    size_t length = fread(s_said, 1, sizeof(s_said) - 1, cap);
    s_said[length] = '\0';
    fclose(cap);
    const char *refused = strstr(s_said, "line too long");
    CHECK(refused && !strstr(refused + 1, "line too long") && strstr(refused, "\"fwk\":\"panel\"") && !s_config_stores,
          "a serial line over the limit is refused once, stores nothing, and the next line is read");
}

/* Time passes: due timers run, then the tasks. */
static void pass_ms(int ms)
{
    host_clock_advance_us((int64_t) ms * 1000);
    host_timers_run();
    host_task_pump();
}

static void pass_seconds(int seconds)
{
    for (int second = 0; second < seconds; second++) {
        pass_ms(1000);
    }
}
static void pass_two_seconds(void *unused)
{
    (void) unused;
    for (int step = 0; step < 9; step++) {   /* a timer fires once a step */
        pass_ms(CONSOLE_RETRY_US / 1000);
    }
}

static void type(void *text)
{
    fake_uart_feed(text);
    pass_ms(1);   /* the start is a timer's */
}

/* @req DEV-54. The console's task is there while somebody types and gone after; the next byte starts it, also when there was
 * no room for it at first. */
static void test_console_on_demand(void)
{
    host_task_reset();
    fake_uart_reset();
    s_consoles = 0;
    panel_setup_start(NULL);
    pass_ms(1);
    CHECK(host_task_pending() == 1, "the start looks once at what came before it");
    pass_seconds(3);
    CHECK(host_task_pending() == 0 && !s_console_task, "nobody typed: no task holds a stack");

    CHECK(strstr(said_by(type, "hello\n"), "\"fwk\":\"panel\"") && host_task_pending() == 1, "a line starts the task and is answered");
    CHECK(strstr(said_by(type, "hello\n"), "\"fwk\":\"panel\"") && host_task_pending() == 1, "the next line has the same task");
    type("hel");
    pass_seconds(CONSOLE_IDLE_MS / 1000 - 2);
    CHECK(strstr(said_by(type, "lo\n"), "\"fwk\":\"panel\""), "a line typed slowly is one line");
    pass_seconds(CONSOLE_IDLE_MS / 1000 + 1);
    CHECK(host_task_pending() == 0 && !s_console_task, "a quiet minute ends it");

    host_task_refuse(2);
    CHECK(!strstr(said_by(type, "hello\n"), "fwk") && !s_console_task, "no room for the task: nothing is answered yet");
    const char *said = said_by(pass_two_seconds, NULL);
    CHECK(strstr(said, "\"fwk\":\"panel\""), "the line waited in the driver and is answered once there is room");
    pass_seconds(CONSOLE_IDLE_MS / 1000 + 1);

    host_task_refuse(100);
    type("hello\n");
    CHECK(strstr(said_by(pass_two_seconds, NULL), "out of memory"), "two seconds without room: the line is refused, not left silent");
    CHECK(strstr(said_by(type, "id\n"), "out of memory"), "the next one at once");
    type("restar\nrestarted\nno restart\n");
    CHECK(s_restarts_now == 0, "only the whole word restarts");
    type("rest");
    type("art\r\n");
    CHECK(s_restarts_now == 1, "restart works on a full panel, typed in pieces");
    type("no ");
    host_task_refuse(0);
    said = said_by(type, "hello\n");
    CHECK(strstr(said, "start was lost") && !strstr(said, "fwk"), "room comes back within a line: its rest is not run as a line");
    CHECK(strstr(said_by(type, "hello\n"), "\"fwk\":\"panel\""), "the next line is answered by the task");
    type("wifi ");
    pass_seconds(CONSOLE_IDLE_MS / 1000 + 1);
    said = said_by(type, "hello\n");
    CHECK(strstr(said, "start was lost") && !strstr(said, "fwk"), "nor the rest of a line left for over a minute");
    CHECK(strstr(said_by(type, "hello\n"), "\"fwk\":\"panel\""), "and the line after it is");
    pass_seconds(CONSOLE_IDLE_MS / 1000 + 1);
}

/* @req HW-147. A long line with no len= is the one a hole would go unnamed in. */
static void test_unsealed_warning(void)
{
    logged_by(run_tab5, NULL);
    CHECK(strstr(s_logged, "without len="), "a long serial line with no length logs a warning");
    logged_by(run_tab5_sealed, NULL);
    CHECK(!strstr(s_logged, "without len="), "one with its length does not");
}

int main(void)
{
    test_setup_backlight_pwm();
    test_setup_touch_clock();
    test_hello();
    test_setup_xpt2046();
    test_setup_touch_bus();
    test_setup_touch_pins();
    test_setup_touch_fit();
    test_remote();
    test_remote_refused();
    test_addressed();
    test_pins();
    test_restore();
    test_preferences();
    test_parts_live();
    test_confirm_skip();
    test_updates_source();
    test_setup_show();
    test_dev_python();
    test_line_round_trip();
    test_first_signal_by_bus();
    test_digest_survives_new_field();
    test_field_classes();
    test_free_fields_start_no_trial();
    test_charge_field_starts_no_trial();
    test_asking_fields_start_a_trial();
    test_touch_keys_go_on_trial();
    test_touch_keys_leave_the_picture();
    test_touch_keys_said_back_and_undone();
    test_setup_touch_only_keys_refused();
    test_setup_ek9716();
    test_setup_aspect();
    test_setup_dsicopy();
    test_proof();
    test_setup_gc9a01();
    test_setup_gc9a01_rotary();
    test_setup_st7701();
    test_line_cut_short();
    test_setup_epd();
    test_epd_door();
    test_setup_keys();
    test_generated_lines();
    test_setup_rotation();
    test_rotation_by_ppa();
    test_setup_power();
    test_setup_wifi();
    test_setup_wifi_absent();
    test_setup_wifi_limits();
    test_setup_partial();
    test_setup_rgb_guards();
    test_setup_refused();
    test_dispatch();
    test_keep();
    test_secret_rows();
    test_ident();
    test_announce_lacks();
    test_chip_name();
    test_announce();
    test_line_too_long();
    test_serial_too_long();
    test_console_on_demand();
    test_unsealed_warning();
    test_wifi();
    test_scan();
    printf("setup door: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
