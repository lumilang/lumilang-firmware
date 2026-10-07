/* @req WEB-3
 * @req WEB-16
 *
 * The serial door: one command per console line, one JSON line back. It takes
 * a board's configuration (`setup`, addressed by MAC so another board refuses
 * the pin map), Wi-Fi (`wifi`) and a plugin's keep (`keep`, the broker). The
 * probe image wipes NVS, so the browser holds the configuration and resends
 * it here. key=value text, not JSON: a truncated line must not parse short.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "panel.h"
#include "panel_st7701.h"
#include "store_url.h"

/* cap_keep ships with the capability; weak so an image without it links. */
__attribute__((weak)) esp_err_t cap_keep_get(const char *plugin, const char *key,
                                             char *out, size_t n);
__attribute__((weak)) esp_err_t cap_keep_set(const char *plugin, const char *key,
                                             const char *value);
__attribute__((weak)) esp_err_t cap_keep_set_secret(const char *plugin,
                                                    const char *key,
                                                    const char *value);
__attribute__((weak)) esp_err_t cap_keep_erase(const char *plugin, const char *key);

/* cap_ident likewise. @req SEC-10 */
__attribute__((weak)) const char *cap_ident_state_name(void);
__attribute__((weak)) esp_err_t cap_ident_reset(void);

static const char *TAG = "setup";

#define SETUP_UART      UART_NUM_0
#define SETUP_LINE_MAX  512

static SemaphoreHandle_t s_arrived;
static bool s_have_config;

/* Structured, one object per line, for the same reason the probe's output is:
 * a page can drive its UI from it, and a person reading a plain terminal can
 * still see what happened. */
static void emit(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void emit(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    printf("%s\n", buf);
    fflush(stdout);
}

/* A value safe to print inside a JSON string without escaping. */
static bool json_plain(const char *s)
{
    for (; *s; s++) {
        if ((unsigned char) *s < 0x20 || *s == '"' || *s == '\\') {
            return false;
        }
    }
    return true;
}

static const char *printable(const char *s) { return json_plain(s) ? s : "?"; }

/* Cuts `s` at its first space and returns what follows, or "". */
static char *split(char *s)
{
    while (*s && *s != ' ') {
        s++;
    }
    if (*s) {
        *s++ = '\0';
    }
    return s;
}

void panel_setup_mac(char *out, size_t n)
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(out, n, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

/* Who this board is, said out loud at boot.
 *
 * Without it the page reconnecting after a flash has to assume that the
 * device on the port is the one it just flashed. That is usually true. When
 * it is not - two boards on one bench, a hub that re-enumerates, a cable
 * moved while a dialog was open - the page would write the configuration it
 * is holding onto whichever board answered. So the board says its MAC first
 * and the page matches against it rather than assuming.
 */
void panel_setup_announce(const panel_config_t *cfg)
{
    char mac[18];
    panel_setup_mac(mac, sizeof(mac));

    esp_chip_info_t chip;
    esp_chip_info(&chip);
    const char *model = chip.model == CHIP_ESP32S3 ? "ESP32-S3"
                      : chip.model == CHIP_ESP32   ? "ESP32"
                      : chip.model == CHIP_ESP32S2 ? "ESP32-S2"
                      : chip.model == CHIP_ESP32C3 ? "ESP32-C3" : "unknown";

    const esp_app_desc_t *app = esp_app_get_description();

    /* `wifi` says whether a re-install kept a network. @req WEB-16 */
    emit("{\"t\":\"panel\",\"mac\":\"%s\",\"chip\":\"%s\",\"version\":\"%s\","
         "\"cfg\":\"%s\",\"id\":\"%s\",\"panel\":\"%dx%d\",\"wifi\":%s}",
         mac, model, app ? app->version : "unknown",
         cfg->from_nvs ? "stored" : "fallback", printable(cfg->id),
         cfg->width, cfg->height, panel_wifi_have_creds() ? "true" : "false");
}

/* ---- parsing ------------------------------------------------------------ */

/* Returns the value for key, or NULL. The line is chopped in place: every
 * token is NUL-terminated where its space was, so a value is a pointer into
 * the line and nothing is copied twice. */
static char *field(char *line, const char *key)
{
    size_t klen = strlen(key);
    char *p = line;
    while (*p) {
        while (*p == ' ') {
            p++;
        }
        char *tok = p;
        while (*p && *p != ' ') {
            p++;
        }
        if (*p) {
            *p++ = '\0';
        }
        if (strncmp(tok, key, klen) == 0 && tok[klen] == '=') {
            return tok + klen + 1;
        }
    }
    return NULL;
}

static int int_field(char *line, const char *key, int dflt)
{
    char *v = field(line, key);
    return v ? (int) strtol(v, NULL, 0) : dflt;
}

static bool bool_field(char *line, const char *key)
{
    char *v = field(line, key);
    return v && (v[0] == '1' || v[0] == 't' || v[0] == 'y');
}

/* A comma-separated list of integers into a fixed array. Returns how many were
 * read; anything not supplied keeps `dflt`, so a short list is a short list
 * rather than a silently zeroed one. */
static int int_list(char *v, int *out, int max, int dflt)
{
    for (int i = 0; i < max; i++) {
        out[i] = dflt;
    }
    if (!v) {
        return 0;
    }
    int n = 0;
    while (*v && n < max) {
        char *end = NULL;
        long x = strtol(v, &end, 0);
        if (end == v) {
            break;
        }
        out[n++] = (int) x;
        v = end;
        if (*v == ',') {
            v++;
        }
    }
    return n;
}

/* ---- the command ------------------------------------------------------- */

/* An rgb configuration the next boot would refuse, refused here, where there
 * is somebody to tell: no timing (there is no controller holding the
 * geometry), or an ST7701 without its 3-wire init bus (@req HW-31). */
static bool rgb_refused(const panel_config_t *c, int nispi)
{
    if (c->rgb.pclk_hz <= 0 || c->sig[1] < 0 || c->sig[2] < 0 || c->sig[3] < 0) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"an rgb panel with no "
             "timing\",\"pclk_hz\":%d,\"vsync\":%d,\"hsync\":%d,\"pclk\":%d,"
             "\"note\":\"an rgb panel has no controller holding its geometry - "
             "the timing is the driver, so a configuration without one has "
             "nothing to send\"}",
             c->rgb.pclk_hz, c->sig[1], c->sig[2], c->sig[3]);
        return true;
    }
    if (panel_st7701_wants(c->controller) && nispi < 3) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"an ST7701 with no "
             "init bus\",\"ispi\":%d,\"note\":\"this controller scans nothing "
             "until its init arrives over 3-wire SPI - send ispi=cs,sck,sda\"}",
             nispi);
        return true;
    }
    return false;
}

static void cmd_setup(char *args)
{
    /* field() consumes the line, so every lookup is made against a fresh
     * copy. 512 bytes twice on a task stack sized for it; the alternative is
     * an index built up front, which is more code for the same answer. */
    static char work[SETUP_LINE_MAX];
    panel_config_t c;
    memset(&c, 0, sizeof(c));

    char mine[18];
    panel_setup_mac(mine, sizeof(mine));

    strlcpy(work, args, sizeof(work));
    char *mac = field(work, "mac");
    if (mac && strcasecmp(mac, mine) != 0) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"wrong board\","
             "\"addressed_to\":\"%s\",\"i_am\":\"%s\",\"note\":\"refused. This "
             "configuration was measured on a different board, and a pin map "
             "belongs to the board it was measured on - writing it here would "
             "drive sixteen pins according to a map of some other "
             "hardware.\"}", mac, mine);
        return;
    }
    if (!mac) {
        emit("{\"t\":\"setup\",\"warn\":\"unaddressed\",\"i_am\":\"%s\","
             "\"note\":\"no mac= field, so this cannot be checked against the "
             "board it was measured on. Accepting it on the sender's word.\"}",
             mine);
    }

    strlcpy(work, args, sizeof(work));
    char *v = field(work, "id");
    if (!v || !*v) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"no id\"}");
        return;
    }
    strlcpy(c.id, v, sizeof(c.id));

    strlcpy(work, args, sizeof(work));
    v = field(work, "ctrl");
    strlcpy(c.controller, v ? v : "unknown", sizeof(c.controller));

    strlcpy(work, args, sizeof(work));
    v = field(work, "bus");
    c.bus = (v && strcmp(v, "spi") == 0) ? PANEL_BUS_SPI
          : (v && strcmp(v, "rgb") == 0) ? PANEL_BUS_RGB
          : PANEL_BUS_I80;

    strlcpy(work, args, sizeof(work));
    c.width = int_field(work, "w", 0);
    strlcpy(work, args, sizeof(work));
    c.height = int_field(work, "h", 0);
    strlcpy(work, args, sizeof(work));
    c.data_width = int_field(work, "dw", 0);
    strlcpy(work, args, sizeof(work));
    c.touch_sda = int_field(work, "tsda", -1);
    strlcpy(work, args, sizeof(work));
    c.touch_scl = int_field(work, "tscl", -1);
    strlcpy(work, args, sizeof(work));
    v = field(work, "tctrl");
    strlcpy(c.touch_controller, v ? v : "", sizeof(c.touch_controller));

    /* @req HW-11
     *
     * The panel's physics. Optional in the way every other field here is not:
     * a configuration missing `w` is not a configuration, and one missing
     * `wmm` is a board whose glass nobody has published a size for - which is
     * a real state, is most boards, and is announced by panel_dpi() rather
     * than refused here. A sender that predates these simply sends none, and
     * lands as a board with no stated physics. An unrecognised shape is
     * dropped rather than stored: rect is the assumption everything else
     * already makes, and a typo that survives into NVS is a panel laying out
     * for a shape it does not have until somebody re-probes it. */
    strlcpy(work, args, sizeof(work));
    c.width_mm = int_field(work, "wmm", 0);
    strlcpy(work, args, sizeof(work));
    c.height_mm = int_field(work, "hmm", 0);
    strlcpy(work, args, sizeof(work));
    c.diagonal_mm = int_field(work, "dmm", 0);
    strlcpy(work, args, sizeof(work));
    v = field(work, "shape");
    if (v && (strcmp(v, "rect") == 0 || strcmp(v, "round") == 0)) {
        strlcpy(c.shape, v, sizeof(c.shape));
    }

    /* The rgb timing, as one list for the same reason sig and data are lists:
     * eight numbers that are meaningless apart and that must arrive together
     * or not at all. The last is a bit set, because four flags with four
     * field names is four more chances to carry three of them. */
    strlcpy(work, args, sizeof(work));
    int rgb[8] = {0};
    int nrgb = int_list(field(work, "rgb"), rgb, 8, 0);
    if (nrgb >= 8) {
        c.rgb.pclk_hz = rgb[0];
        c.rgb.hpw = rgb[1];
        c.rgb.hbp = rgb[2];
        c.rgb.hfp = rgb[3];
        c.rgb.vpw = rgb[4];
        c.rgb.vbp = rgb[5];
        c.rgb.vfp = rgb[6];
        c.rgb.hsync_idle_low = (rgb[7] & 1) != 0;
        c.rgb.vsync_idle_low = (rgb[7] & 2) != 0;
        c.rgb.de_idle_high   = (rgb[7] & 4) != 0;
        c.rgb.pclk_neg       = (rgb[7] & 8) != 0;
    }

    /* @req HW-31. cs,sck,sda of the controller's 3-wire init bus. */
    strlcpy(work, args, sizeof(work));
    int nispi = int_list(field(work, "ispi"), c.init_spi, 3, -1);

    strlcpy(work, args, sizeof(work));
    int nsig = int_list(field(work, "sig"), c.sig, 8, -1);   /* @req WEB-24: SPI's eighth is the e-paper BUSY */
    strlcpy(work, args, sizeof(work));
    int_list(field(work, "data"), c.data, 16, -1);

    strlcpy(work, args, sizeof(work));
    c.backlight_active_low = bool_field(work, "bl_low");
    strlcpy(work, args, sizeof(work));
    c.swap_xy = bool_field(work, "swap_xy");
    strlcpy(work, args, sizeof(work));
    c.mirror_x = bool_field(work, "mirror_x");
    strlcpy(work, args, sizeof(work));
    c.mirror_y = bool_field(work, "mirror_y");
    strlcpy(work, args, sizeof(work));
    c.bgr = bool_field(work, "bgr");
    strlcpy(work, args, sizeof(work));
    c.swap_bytes = bool_field(work, "swap_bytes");
    strlcpy(work, args, sizeof(work));
    c.invert = bool_field(work, "invert");

    /* The same three checks panel_config_load makes of what it reads back,
     * made here instead, where there is somebody to tell. A configuration
     * that fails them would be stored, read back, rejected at the next boot
     * and replaced by the fallback - which looks like the send having worked
     * and the probe having been wrong. */
    /* An rgb map fills five of the seven signal slots - de, vsync, hsync,
     * pclk, backlight - so demanding six of them would refuse every one of
     * them. The count that matters is per bus. */
    int need_sig = (c.bus == PANEL_BUS_RGB) ? 5 : 6;
    if (c.width <= 0 || c.height <= 0 || nsig < need_sig || c.sig[0] < 0) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"does not describe a "
             "panel\",\"w\":%d,\"h\":%d,\"sig0\":%d,\"nsig\":%d,\"need\":%d}",
             c.width, c.height, c.sig[0], nsig, need_sig);
        return;
    }
    if (c.bus != PANEL_BUS_SPI && c.data_width <= 0) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"a parallel bus with "
             "no data lines\"}");
        return;
    }
    if (c.bus == PANEL_BUS_RGB && rgb_refused(&c, nispi)) {
        return;
    }

    esp_err_t err = panel_config_store(&c);
    if (err != ESP_OK) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"%s\"}",
             esp_err_to_name(err));
        return;
    }

    emit("{\"t\":\"setup\",\"stored\":true,\"id\":\"%s\",\"mac\":\"%s\","
         "\"panel\":\"%dx%d\",\"note\":\"saved. Restarting into it - the screen "
         "comes up on the next boot.\"}", c.id, mine, c.width, c.height);
    ESP_LOGI(TAG, "stored a configuration for %s (%dx%d) - restarting",
             c.id, c.width, c.height);

    /* Restarting rather than reconfiguring in place. panel_display_start()
     * binds the panel to LVGL once and there is no unbind; a boot is the
     * shortest path to "the screen comes up", and it also proves the stored
     * copy is readable rather than only that it was written. */
    if (s_arrived) {
        xSemaphoreGive(s_arrived);
    }
    vTaskDelay(pdMS_TO_TICKS(250));
    esp_restart();
}

/* `wifi <ssid> <pass>`: pass is the rest of the line; ssid is one %XX-escaped word. @req WEB-16 */
static int nibble(char c)
{
    return c >= '0' && c <= '9' ? c - '0'
         : c >= 'a' && c <= 'f' ? c - 'a' + 10
         : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static bool percent_decode(char *s)
{
    char *out = s;
    for (; *s; s++) {
        if (*s != '%') {
            *out++ = *s;
            continue;
        }
        int hi = nibble(s[1]), lo = hi < 0 ? -1 : nibble(s[2]);
        if (lo < 0 || (hi | lo) == 0) {
            return false;
        }
        *out++ = (char) (hi << 4 | lo);
        s += 2;
    }
    *out = '\0';
    return true;
}

/* `ssid` as one word the `wifi` verb takes back: bytes outside [A-Za-z0-9._-]
 * as %XX, so a page echoes it without a second escaping of its own. */
static void ssid_word(char *out, size_t n, const char *ssid)
{
    size_t o = 0;
    for (const unsigned char *c = (const unsigned char *) ssid; *c && o + 4 <= n; c++) {
        bool plain = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') ||
                     (*c >= '0' && *c <= '9') || *c == '.' || *c == '_' || *c == '-';
        o += (size_t) (plain ? snprintf(out + o, n - o, "%c", *c) : snprintf(out + o, n - o, "%%%02X", *c));
    }
    out[o] = '\0';
}

/* `wifi scan`: a line per network the radio hears, strongest first, then the
 * count. Waits here, on the console's task, never where a widget is drawn.
 * @req WEB-16 */
static void wifi_scan(void)
{
    if (!panel_wifi_scan_start()) {
        emit("{\"t\":\"wifi\",\"scan\":0,\"err\":\"a scan is already running\"}");
        return;
    }
    for (int waited = 0; panel_wifi_scan_busy() && waited < 10000; waited += 100) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    panel_wifi_ap_t aps[PANEL_WIFI_SCAN_MAX];   /* 576 B, on a console task of 6 KB or more */
    int n = panel_wifi_scan_result(aps, PANEL_WIFI_SCAN_MAX);
    for (int i = 1; i < n; i++) {                /* strongest first; n is at most 16 */
        for (int j = i; j > 0 && aps[j].rssi > aps[j - 1].rssi; j--) {
            panel_wifi_ap_t t = aps[j];
            aps[j] = aps[j - 1];
            aps[j - 1] = t;
        }
    }
    for (int i = 0; i < n; i++) {
        char word[3 * 32 + 1];
        ssid_word(word, sizeof(word), aps[i].ssid);
        emit("{\"t\":\"wifi\",\"ap\":\"%s\",\"rssi\":%d,\"open\":%s}", word, aps[i].rssi,
             aps[i].open ? "true" : "false");
    }
    emit("{\"t\":\"wifi\",\"scan\":%d}", n);
}

static void cmd_wifi(char *args)
{
    if (strcmp(args, "scan") == 0) {
        wifi_scan();
        return;
    }
    if (strcmp(args, "forget") == 0) {
        panel_wifi_forget();
        emit("{\"t\":\"wifi\",\"stored\":false,\"note\":\"credentials "
             "erased. Restart and the panel asks again - on screen, or here.\"}");
        return;
    }
    char *pass = split(args);
    if (!args[0] || !percent_decode(args) || strlen(args) > 32) {
        emit("{\"t\":\"err\",\"msg\":\"no network name\",\"note\":\"wifi "
             "<ssid> <password> - the ssid is one word with %%XX escapes "
             "(Home%%20Net), at most 32 bytes; the password is the rest of the "
             "line. 'wifi forget' erases what is stored.\"}");
        return;
    }
    emit("{\"t\":\"wifi\",\"stored\":true,\"ssid\":\"%s\",\"note\":\"saved. "
         "Restarting into it - the same path the on-screen setup and the "
         "access point take, so there is one way this is stored and not "
         "three.\"}", printable(args));
    /* Does not return. */
    panel_wifi_provision(args, pass);
}

/* `keep get|set|secret|erase <plugin> <key> [value]`: value is the rest of the line; a secret is never printed. @req WEB-16 */
static void cmd_keep(char *args)
{
    char *plugin = split(args);
    char *key = split(plugin);
    char *value = split(key);
    if (!cap_keep_set) {                   /* one object file: all four or none */
        emit("{\"t\":\"keep\",\"err\":\"this image has no keep capability\"}");
        return;
    }
    if (!plugin[0] || !key[0] || !json_plain(plugin) || !json_plain(key)) {
        emit("{\"t\":\"err\",\"msg\":\"keep get|set|secret|erase <plugin> <key> "
             "[value]\"}");
        return;
    }
    char got[257];                         /* CAP_KEEP_VALUE_MAX and its NUL */
    esp_err_t e;
    if (strcmp(args, "get") == 0) {
        e = cap_keep_get(plugin, key, got, sizeof(got));
    } else if (strcmp(args, "set") == 0) {
        e = cap_keep_set(plugin, key, value);
    } else if (strcmp(args, "secret") == 0) {
        e = cap_keep_set_secret(plugin, key, value);
    } else if (strcmp(args, "erase") == 0) {
        e = cap_keep_erase(plugin, key);
    } else {
        emit("{\"t\":\"err\",\"msg\":\"keep get|set|secret|erase\"}");
        return;
    }
    if (e != ESP_OK) {
        emit("{\"t\":\"keep\",\"plugin\":\"%s\",\"key\":\"%s\",\"err\":\"%s\"}",
             plugin, key, esp_err_to_name(e));
    } else if (strcmp(args, "get") == 0) {
        emit("{\"t\":\"keep\",\"plugin\":\"%s\",\"key\":\"%s\",\"value\":\"%s\"}",
             plugin, key, printable(got));
    } else {
        emit("{\"t\":\"keep\",\"plugin\":\"%s\",\"key\":\"%s\",\"ok\":true}", plugin, key);
    }
}

/* `ident state|reset`: the identity's state, or erase its key (a new key is a new identity); never key bytes. @req SEC-10 */
static void cmd_ident(char *args)
{
    if (!cap_ident_reset) {
        emit("{\"t\":\"ident\",\"err\":\"this image has no ident capability\"}");
    } else if (strcmp(args, "state") == 0) {
        emit("{\"t\":\"ident\",\"state\":\"%s\"}", cap_ident_state_name());
    } else if (strcmp(args, "reset") == 0) {
        esp_err_t e = cap_ident_reset();
        emit("{\"t\":\"ident\",\"reset\":%s,\"state\":\"%s\"}", e == ESP_OK ? "true" : "false",
             cap_ident_state_name());
    } else {
        emit("{\"t\":\"err\",\"msg\":\"ident state|reset\"}");
    }
}

/* Which set this panel follows, and how that is changed.
 *
 * The same door the pin map comes in through, for the same reason: the browser
 * is holding the thing the board needs, the board is on the end of a cable,
 * and a second transport would be a second thing to get right. The store page
 * writes one line here - `follow <url>` - and everything after it is the
 * update path this firmware already had.
 *
 * @req PLG-1
 * @req PLG-5
 * @req OTA-5 - `held` in the status, because the flashing page reads this. */
static void cmd_follow(char *args)
{
    char url[256], set[32], why[256] = "";
    const esp_app_desc_t *app = esp_app_get_description();

    if (!args[0] || strcmp(args, "?") == 0) {
        panel_store_channel(url, sizeof(url));
        bool composed = panel_store_set(set, sizeof(set));
        emit("{\"t\":\"store\",\"following\":\"%s\",\"store\":%s,"
             "\"app\":\"%s\",\"version\":\"%s\",\"held\":%s,"
             "\"set\":%s%s%s,"
             "\"note\":\"installing a plugin here is following a different "
             "manifest. The image is composed on a build machine and arrives "
             "down the update path this panel already has.\"}",
             url, panel_store_following_store() ? "true" : "false",
             app ? app->project_name : "?", app ? app->version : "?",
             panel_ota_held() ? "true" : "false",
             composed ? "\"" : "null", composed ? set : "",
             composed ? "\"" : "");
        return;
    }
    if (strcmp(args, "default") == 0) {
        esp_err_t err = panel_store_unfollow();
        panel_store_channel(url, sizeof(url));
        emit("{\"t\":\"store\",\"stored\":%s,\"following\":\"%s\","
             "\"note\":\"back on the compiled-in channel.\"}",
             err == ESP_OK ? "true" : "false", url);
        return;
    }
    if (panel_store_follow(args, why, sizeof(why)) != ESP_OK) {
        emit("{\"t\":\"store\",\"stored\":false,\"err\":\"%s\"}", why);
        return;
    }
    panel_store_channel(url, sizeof(url));
    emit("{\"t\":\"store\",\"stored\":true,\"following\":\"%s\","
         "\"version\":\"%s\",\"note\":\"saved. Nothing is downloaded "
         "now: the once-a-minute check installs whatever this manifest names, "
         "signed and on probation like any other image.\"}",
         url, app ? app->version : "?");
    ESP_LOGI(TAG, "following %s", url);
}

static void cmd_id(char *args)
{
    (void) args;
    panel_config_t cur;
    panel_config_load(&cur);
    panel_setup_announce(&cur);
}

static void cmd_forget(char *args)
{
    (void) args;
    esp_err_t err = panel_config_forget();
    emit("{\"t\":\"forget\",\"ok\":%s,\"err\":\"%s\"}",
         err == ESP_OK ? "true" : "false", esp_err_to_name(err));
}

static void cmd_restart(char *args)
{
    (void) args;
    emit("{\"t\":\"note\",\"msg\":\"restarting\"}");
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

static void cmd_help(char *args)
{
    (void) args;
    emit("{\"t\":\"help\",\"cmd\":\"id                 who this board is, "
         "and whether it has a stored configuration\"}");
    emit("{\"t\":\"help\",\"cmd\":\"setup <fields>     store a "
         "configuration and restart into it\"}");
    emit("{\"t\":\"help\",\"cmd\":\"forget             erase the stored "
         "configuration\"}");
    emit("{\"t\":\"help\",\"cmd\":\"wifi <ssid> <pass>  join a network "
         "without using the screen; %%20 for a space in the ssid; 'wifi "
         "forget' erases it; 'wifi scan' lists the networks in reach\"}");
    emit("{\"t\":\"help\",\"cmd\":\"keep get|set|secret|erase <plugin> "
         "<key> [value]  a plugin's keep; a secret is never printed\"}");
    emit("{\"t\":\"help\",\"cmd\":\"ident state|reset   the cloud identity's "
         "state; 'reset' erases its key, a new key is a new identity\"}");
    emit("{\"t\":\"help\",\"cmd\":\"follow [url]       which set this "
         "panel follows; 'follow default' returns to the compiled-in "
         "channel. Installing a plugin is following a different "
         "manifest - see the store.\"}");
    emit("{\"t\":\"help\",\"cmd\":\"restart            reboot\"}");
    emit("{\"t\":\"help\",\"fields\":\"mac id ctrl bus w h dw sig=a,b,.. "
         "data=a,b,.. bl_low swap_xy mirror_x mirror_y bgr swap_bytes "
         "invert tsda tscl\"}");
}

static const struct {
    const char *name;
    void (*run)(char *args);
} COMMANDS[] = {
    {"setup", cmd_setup},   {"id", cmd_id},         {"who", cmd_id},
    {"forget", cmd_forget}, {"wifi", cmd_wifi},     {"keep", cmd_keep}, {"ident", cmd_ident},
    {"follow", cmd_follow}, {"restart", cmd_restart}, {"help", cmd_help},
    {"?", cmd_help},
};

static char *skip_spaces(char *s)
{
    while (*s == ' ') {
        s++;
    }
    return s;
}

/* The command whose name is the first `n` bytes of `word`, or NULL. */
static void (*command(const char *word, size_t n))(char *)
{
    for (size_t i = 0; i < sizeof(COMMANDS) / sizeof(COMMANDS[0]); i++) {
        if (strlen(COMMANDS[i].name) == n && strncmp(word, COMMANDS[i].name, n) == 0) {
            return COMMANDS[i].run;
        }
    }
    return NULL;
}

static void dispatch(char *line)
{
    line = skip_spaces(line);
    char *args = skip_spaces(split(line));
    void (*run)(char *) = command(line, strlen(line));
    if (run) {
        run(args);
    } else if (line[0]) {
        /* Not echoed: a line that is not a verb may be the rest of a secret. @req BIZ-4 */
        emit("{\"t\":\"err\",\"msg\":\"unknown command\",\"note\":\"try help\"}");
    }
}

bool panel_setup_feed(const char *line)
{
    static char copy[SETUP_LINE_MAX];
    if (!command(line, strcspn(line, " "))) {
        return false;
    }
    if (strlcpy(copy, line, sizeof(copy)) >= sizeof(copy)) {
        emit("{\"t\":\"err\",\"msg\":\"line over %d characters\"}", (int) sizeof(copy) - 1);
    } else {
        dispatch(copy);
    }
    return true;
}

static void setup_task(void *arg)
{
    (void) arg;
    static char line[SETUP_LINE_MAX];
    size_t len = 0;

    for (;;) {
        uint8_t ch;
        if (uart_read_bytes(SETUP_UART, &ch, 1, portMAX_DELAY) != 1) {
            continue;
        }
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            line[len] = '\0';     /* a value keeps its trailing spaces (WEB-16) */
            dispatch(line);
            len = 0;
        } else if (len < sizeof(line) - 1) {
            line[len++] = (char) ch;
        }
    }
}

void panel_setup_start(bool have_config)
{
    s_have_config = have_config;
    s_arrived = xSemaphoreCreateBinary();

    if (uart_driver_install(SETUP_UART, 1024, 0, 0, NULL, 0) != ESP_OK) {
        ESP_LOGW(TAG, "console uart install failed - this board can only be "
                      "configured by reflashing");
        return;
    }
    /* Sized for two 512-byte copies of a line plus an NVS write. */
    xTaskCreate(setup_task, "panel_setup", 6144, NULL, 4, NULL);
}

/* Waits, but not forever, and says which it is doing.
 *
 * A board with no stored configuration must not quietly start driving the
 * compiled-in one: that pin map is correct for exactly one board, and on any
 * other it is sixteen pins driven on a guess. So the boot stops here and asks.
 *
 * It stops for a bounded time rather than indefinitely, because the same
 * firmware runs on a panel on a wall whose store was erased by a bad update.
 * That panel has nobody to answer and is better off showing the fallback and
 * saying so than showing nothing at all.
 */
bool panel_setup_wait(int seconds)
{
    if (s_have_config || !s_arrived) {
        return s_have_config;
    }
    char mac[18];
    panel_setup_mac(mac, sizeof(mac));
    emit("{\"t\":\"needcfg\",\"mac\":\"%s\",\"wait_s\":%d,\"note\":\"this board "
         "has no stored configuration. Send one with 'setup ...' and it will "
         "restart into it. After the wait it starts the compiled-in board "
         "description instead, which is correct for exactly one board and is a "
         "guess on any other.\"}", mac, seconds);
    ESP_LOGW(TAG, "no stored configuration - waiting %d s for one on the "
                  "console before falling back to the compiled-in board",
             seconds);

    if (xSemaphoreTake(s_arrived, pdMS_TO_TICKS(seconds * 1000)) == pdTRUE) {
        return true;    /* cmd_setup is restarting; this return is academic */
    }
    emit("{\"t\":\"needcfg\",\"mac\":\"%s\",\"timeout\":true,\"note\":\"nothing "
         "arrived. Starting the compiled-in board description - if this is not "
         "that board, what appears on the glass means nothing.\"}", mac);
    ESP_LOGW(TAG, "nothing arrived - starting the compiled-in board");
    return false;
}
