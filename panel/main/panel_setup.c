/* @req WEB-3 @req WEB-16 @req DEV-29
 * The serial door: one command per line, one JSON line back: `setup` (also from the debug broker, panel_setup_remote()), `wifi`, `keep`.
 * key=value text, not JSON, so a truncated line cannot parse short; a `mac=` for another board is refused and no line prints a MAC (SEC-24).
 */
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "driver/uart.h"
#include "driver/uart_select.h"
#ifdef ESP_PLATFORM
#include "soc/soc_caps.h"
#endif
#if defined(ESP_PLATFORM) && SOC_USB_SERIAL_JTAG_SUPPORTED
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_select.h"
#include "esp_private/esp_gpio_reserve.h"
#include "esp_rom_gpio.h"
#include "soc/uart_pins.h"
#define SETUP_NATIVE_USB 1   /* a board whose USB-C is the chip's own port has no UART0 bridge */
#endif
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "board_fp.h"
#include "hex_text.h"
#include "epd_check.h"
#include "panel.h"
#include "panel_charge.h"
#include "panel_outputs_esp.h"
#include "panel_density.h"
#include "pixel_fix.h"
#if CONFIG_BOARD_IO_INIT_TABLE   /* a host build of this file has no esp_lcd headers */
#include "board_io_init_driver.h"
#endif
#include "board_io_orient.h"
#include "board_io_out.h"
#include "board_io_part.h"
#include "part_attach.h"
#include "wake_line.h"
#include "board_io_power.h"
#include "board_io.h"
#include "board_io_st7701.h"
#include "screen_confirm.h"   /* @req HW-73: a stored line is a proposal the glass confirms */
#include "xpt2046_fit.h"
#include "setup_pins.h"
#if CONFIG_SPIRAM
#include "esp_psram.h"
#endif
#include "store_url.h"
#include "plug.h"

extern void plug_stack_watch(const char *label, void *task, uint32_t size) __attribute__((weak));
extern void plug_stack_unwatch(void *task) __attribute__((weak));

/* A secret is for an app with the network: only an image that can ask for that has the door's `secret`. @req SEC-67 */
#if PANEL_NETWORK_CONSENT || !defined(ESP_PLATFORM)
#define DOOR_SECRETS 1
#endif
#include "../../plugin/caps/cap_secret/include/cap_secret.h"
#pragma weak cap_secret_put
#pragma weak cap_secret_row
#pragma weak cap_secret_erase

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
__attribute__((weak)) esp_err_t cap_ident_self(uint8_t *out, size_t cap, size_t *len);
__attribute__((weak)) esp_err_t cap_ident_id(char *out);
#define SETUP_SELF_MAX 384   /* CAP_IDENT_SELF_MAX */
#define SETUP_ID_LEN   32    /* CAP_IDENT_ID_LEN */

static const char *TAG = "setup";

#define SETUP_UART      UART_NUM_0
#define SETUP_LINE_MAX  512

static SemaphoreHandle_t s_arrived;

/* The line being run came over MQTT, and where its answers also go. @req DEV-29 */
static void (*s_say)(const char *line);

/* This image's chip, for the pin checks (setup_pins.h). */
#if CONFIG_IDF_TARGET_ESP32
static setup_chip_t s_chip = SETUP_CHIP_ESP32;
#elif CONFIG_IDF_TARGET_ESP32S2
static setup_chip_t s_chip = SETUP_CHIP_S2;
#elif CONFIG_IDF_TARGET_ESP32S3
static setup_chip_t s_chip = SETUP_CHIP_S3;
#elif CONFIG_IDF_TARGET_ESP32C3
static setup_chip_t s_chip = SETUP_CHIP_C3;
#elif CONFIG_IDF_TARGET_ESP32P4
static setup_chip_t s_chip = SETUP_CHIP_P4;
#else
static setup_chip_t s_chip = SETUP_CHIP_NONE;
#endif
/* Octal PSRAM or flash on an S3, PSRAM on a classic ESP32: more pins are the chip's. */
#if (CONFIG_IDF_TARGET_ESP32S3 && (CONFIG_SPIRAM_MODE_OCT || CONFIG_ESPTOOLPY_OCT_FLASH)) || \
    (CONFIG_IDF_TARGET_ESP32 && CONFIG_SPIRAM)
static bool s_ext = true;
#else
static bool s_ext = false;
#endif

/* @req HW-94: a PSRAM bus is the chip's only while a part came up on it; octal flash always holds 33-37. */
static bool psram_bus_held(void)
{
#if CONFIG_SPIRAM && !CONFIG_ESPTOOLPY_OCT_FLASH
    return esp_psram_is_initialized();
#else
    return true;
#endif
}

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
    if (s_say) {
        s_say(buf);
    }
}

/* @req HW-147. A line over the buffer is refused whole; a cut tail dropped fields without a word. */
static void line_refused(void)
{
    emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"line too long\",\"max\":%d,"
         "\"note\":\"nothing was run or stored; a line is at most %d bytes.\"}", SETUP_LINE_MAX - 1, SETUP_LINE_MAX - 1);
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

/* ---- parsing ------------------------------------------------------------ */

static char *skip_spaces(char *s)
{
    while (*s == ' ') {
        s++;
    }
    return s;
}

/* Returns the value for key, or NULL. The line is chopped in place: every
 * token is NUL-terminated where its space was, so a value is a pointer into
 * the line and nothing is copied twice. */
static char *field(char *line, const char *key)
{
    size_t klen = strlen(key);
    char *p = line;
    while (*p) {
        p = skip_spaces(p);
        char *tok = p;
        p = split(p);
        if (strncmp(tok, key, klen) == 0 && tok[klen] == '=') {
            return tok + klen + 1;
        }
    }
    return NULL;
}

/* field() consumes the line, so every lookup is made in a fresh copy; the value lives until the next arg(). */
static char s_work[SETUP_LINE_MAX];

static char *arg(const char *args, const char *key)
{
    strlcpy(s_work, args, sizeof(s_work));
    return field(s_work, key);
}

static bool int_of(const char *s, int *out)
{
    char *end = NULL;
    long x = strtol(s, &end, 0);
    *out = (int) x;
    return end != s && !*end;
}

/* Up to `max` comma-separated integers, the rest -1; how many were read, or -1 when malformed. */
static int list_of(char *v, int *out, int max)
{
    for (int i = 0; i < max; i++) {
        out[i] = -1;
    }
    for (int n = 0; n < max; n++) {
        char *next = strchr(v, ',');
        if (next) {
            *next++ = '\0';
        }
        if (!int_of(v, &out[n])) {
            return -1;
        }
        if (!next) {
            return n + 1;
        }
        v = next;
    }
    return -1;
}

/* ---- %XX escapes: `wifi` and `setup`'s ssid=/pass= --------------------- */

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

/* ---- the setup line: one table entry per field -------------------------- */

typedef enum { F_STR, F_INT, F_BOOL, F_LIST, F_BUS, F_SHAPE, F_RGB, F_EPD, F_ROT, F_PATH, F_BYTE, F_POWER, F_OUTPUTS, F_WAKE, F_PARTS, F_HOLDS, F_FIT, F_ASPECT, F_PIXEL_BY, F_COPY, F_SENSE } field_kind_t;

typedef enum { SETUP_FREE, SETUP_CONFIRM } field_class_t;

typedef struct {
    const char *key;
    uint8_t kind : 7, confirm : 1;       /* confirm: HW-143, a wrong value can leave the panel without function */
    uint8_t count;                       /* a string's size, a list's length */
    uint16_t off;                        /* into panel_config_t */
} setup_field_t;

#define SETUP_FIELD(class, key, kind, m, count) {key, kind, class, count, (uint16_t) offsetof(panel_config_t, m)}
#define SETUP_TEXT(class, key, m) SETUP_FIELD(class, key, F_STR, m, sizeof(((panel_config_t *) 0)->m))

/* @req WEB-16 @req HW-143 @req HW-149
 * Every key `setup` writes to NVS, from the schema (tools/setupfields.py); a new field names its class there. */
typedef struct {
    const char *name;
    uint8_t buses;          /* bit per panel_bus_t it is expected on; 0 every bus */
    const char *keys;       /* alternatives split by a space, the keys of one by a plus */
    const char *text;       /* what the panel does without it */
} setup_lack_t;

#include "setup_fields.inc"
_Static_assert(SETUP_LINE_MAX == SETUP_LINE_BYTES + 1, "the line buffer holds the schema's line limit and its NUL");
_Static_assert(offsetof(panel_config_t, gap_y) == offsetof(panel_config_t, gap_x) + sizeof(int), "gap= writes gap_x, gap_y as a pair");
_Static_assert(offsetof(panel_config_t, dsi_ldo_mv) == offsetof(panel_config_t, dsi_lanes) + 3 * sizeof(int),
               "dsi= writes lanes, Mbps, LDO channel and mV as four adjacent ints");
#define NFIELDS (sizeof(FIELDS) / sizeof(FIELDS[0]))

static const setup_field_t *field_named(const char *key)
{
    for (size_t i = 0; i < NFIELDS; i++) {
        if (strcmp(FIELDS[i].key, key) == 0) {
            return &FIELDS[i];
        }
    }
    return NULL;
}

/* @req HW-143 */
bool panel_setup_key_confirms(const char *key)
{
    const setup_field_t *field = field_named(key);
    return !field || field->confirm;
}

static bool s_lacks_logged;   /* the announce repeats; the log does not */

/* The key is wired: a number above 0, or a list with no -1 in it. */
static bool key_present(const char *key, size_t length, const panel_config_t *config)
{
    char name[16];
    if (length >= sizeof(name)) {
        return false;
    }
    memcpy(name, key, length);
    name[length] = '\0';
    const setup_field_t *field = field_named(name);
    if (!field) {
        return false;
    }
    const int *value = (const int *) ((const char *) config + field->off);
    for (int item = 0; item < (field->kind == F_LIST ? field->count : 1); item++) {
        if (field->kind == F_LIST ? value[item] < 0 : value[item] <= 0) {
            return false;
        }
    }
    return true;
}

/* @req HW-11. A stored line lacks an expected field when none of its alternatives is whole on its bus. */
static bool lack_found(const setup_lack_t *lack, const panel_config_t *config)
{
    if (lack->buses && !(lack->buses & (1u << config->bus))) {
        return false;
    }
    for (const char *at = lack->keys;;) {
        bool whole = true;
        for (;;) {
            size_t length = strcspn(at, "+ ");
            whole = key_present(at, length, config) && whole;
            at += length;
            if (*at != '+') {
                break;
            }
            at++;
        }
        if (whole) {
            return false;
        }
        if (!*at) {
            return true;
        }
        at++;
    }
}

/* @req HW-11. The names of the expected fields this stored line lacks, as JSON strings; the first call logs each. */
static void lacks_listed(const panel_config_t *config, char *out, size_t size)
{
    out[0] = '\0';
    for (size_t lack_index = 0; config->from_nvs && lack_index < sizeof(LACKS) / sizeof(LACKS[0]); lack_index++) {
        const setup_lack_t *lack = &LACKS[lack_index];
        if (lack_found(lack, config)) {
            snprintf(out + strlen(out), size - strlen(out), "%s\"%s\"", out[0] ? "," : "", lack->name);
            if (!s_lacks_logged) {
                ESP_LOGW(TAG, "no %s: %s", lack->name, lack->text);
            }
        }
    }
    s_lacks_logged = true;
}

/* @req SEC-24. What the board is, said at boot; a MAC is identity and is never printed. */
void panel_setup_announce(const panel_config_t *config)
{
    /* @req HW-275. The chip comes from the target this image was built for; a target with no name leaves the key out. */
    char chip_json[BFP_CHIP_KEY_BYTES];

    const esp_app_desc_t *app = esp_app_get_description();
    char lacking[SETUP_LACKS_JSON_BYTES];
    lacks_listed(config, lacking, sizeof(lacking));

    /* `wifi` says whether a re-install kept a network; `caps` which setup keys this image reads. @req WEB-16 @req HW-147 */
    emit("{\"t\":\"panel\",%s\"version\":\"%s\","
         "\"cfg\":\"%s\",\"id\":\"%s\",\"panel\":\"%dx%d\",\"wifi\":%s%s,\"caps\":" SETUP_CAPS "%s%s%s}",
         bfp_chip_key_json(PANEL_TARGET, chip_json, sizeof(chip_json)), app ? app->version : "unknown",
         config->from_nvs ? "stored" : "none", printable(config->id),
         config->width, config->height, panel_wifi_have_creds() ? "true" : "false",
         config->power_refused ? ",\"pwr_refused\":true" : "",   /* @req HW-83 */
         lacking[0] ? ",\"lacks\":[" : "", lacking, lacking[0] ? "]" : "");
}

/* A full line's starting point: everything absent reads as not wired. */
static void setup_defaults(panel_config_t *c)
{
    memset(c, 0, sizeof(*c));
    strlcpy(c->controller, "unknown", sizeof(c->controller));
    c->bus = PANEL_BUS_I80;
    c->touch_sda = c->touch_scl = c->touch_rst = c->touch_int = c->touch_cs = c->touch_miso = c->touch_sck = c->touch_mosi = -1;
    c->expander_low = BOARD_IO_EXPANDER_LOW_DEFAULT;   /* @req HW-67: resets active low unless explow= says */
    for (size_t field_index = 0; field_index < NFIELDS; field_index++) {
        const setup_field_t *field = &FIELDS[field_index];
        if (field->kind == F_LIST || field->kind == F_FIT) {
            for (int item = 0; item < field->count; item++) {
                ((int *) ((char *) c + field->off))[item] = -1;
            }
        }
    }
    c->battery[1] = c->battery[3] = 0;   /* panel_config.c's defaults: a different blank here changes every digest (OTA-16) */
    c->gap_x = c->gap_y = 0;
    c->dsi_lanes = c->dsi_lane_mbps = c->dsi_ldo_chan = c->dsi_ldo_mv = 0;   /* absent is no DSI link */
    c->rotation = c->madctl = -1;   /* @req HW-70: shown as mounted; no raw MADCTL */
}

static bool rgb_of(char *v, panel_rgb_timing_t *t)
{
    int r[8];
    if (list_of(v, r, 8) != 8) {
        return false;
    }
    *t = (panel_rgb_timing_t) {r[0], r[1], r[2], r[3], r[4], r[5], r[6],
                               (r[7] & 1) != 0, (r[7] & 2) != 0, (r[7] & 4) != 0, (r[7] & 8) != 0,
                               t->restart_vsync, t->bb_lines};   /* the guards keep their place in the line */
    return true;
}

static bool bus_of(const char *v, panel_bus_t *bus)
{
    *bus = !strcmp(v, "spi") ? PANEL_BUS_SPI : !strcmp(v, "rgb") ? PANEL_BUS_RGB
           : !strcmp(v, "qspi") ? PANEL_BUS_QSPI : !strcmp(v, "dsi") ? PANEL_BUS_DSI   /* @req HW-68 @req HW-69 */
           : PANEL_BUS_I80;
    return *bus != PANEL_BUS_I80 || !strcmp(v, "i80");
}

/* v is one of the two words of its field: the first pair when `first`, else the second. */
static bool one_of(bool first, const char *v, const char *a, const char *b, const char *c, const char *d)
{
    return first ? !strcmp(v, a) || !strcmp(v, b) : !strcmp(v, c) || !strcmp(v, d);
}

/* Keeps `value` as the text of its field when it passed its check and fits. */
static int text_kept(const setup_field_t *field, bool valid, const char *value, void *at)
{
    return valid && strlcpy(at, value, field->count) < field->count;
}

/* @req HW-70. rot, rotm, rotby and madctl: only the values panel_rotation.c takes. */
static int rotation_set(const setup_field_t *field, const char *value, void *at)
{
    if (field->kind == F_PATH) {
        return text_kept(field, !strcmp(value, "auto") || !strcmp(value, "controller") || !strcmp(value, "cpu") || !strcmp(value, "ppa"),
                         value, at);
    }
    int *number = at;
    return int_of(value, number) &&
           (field->kind == F_ROT ? board_io_rotation_valid(*number) : *number >= -1 && *number <= 0xff);
}

/* @req HW-40. Five numbers that make a fit: each axis spans XPT_MIN_SPAN counts, swap is 0 or 1. */
static int fit_set(char *value, int *at)
{
    int numbers[5];
    if (list_of(value, numbers, 5) != 5) {
        return 0;
    }
    xpt_cal_t fit = {numbers[0], numbers[1], numbers[2], numbers[3], numbers[4]};
    if (!xpt_cal_ok(&fit)) {
        return 0;
    }
    memcpy(at, numbers, sizeof(numbers));
    return 1;
}

/* The kinds kept as their text: pwr's enables (HW-83), out= (HW-172), wake= (HW-173), part= (HW-172), exhold's holds (HW-67)
 * and the battery readings (HW-183). */
#define BOARD_TEXT_KINDS (1u << F_POWER | 1u << F_OUTPUTS | 1u << F_WAKE | 1u << F_PARTS | 1u << F_HOLDS | 1u << F_SENSE)

/* What the parser of a BOARD_TEXT_KINDS kind makes of `value`: -1 refused. Each case's buffers in a scope of their own. */
static int board_text_parsed(field_kind_t kind, const char *value)
{
    switch (kind) {
    case F_POWER: {
        int pins[BOARD_IO_POWER_MAX], levels[BOARD_IO_POWER_MAX];
        return board_io_power_parse(value, pins, levels);
    }
    case F_OUTPUTS: {
        board_io_out_t entries[BOARD_IO_OUT_MAX];
        return board_io_out_parse(value, entries);
    }
    case F_WAKE: {
        char wake_names[WAKE_SOURCE_MAX][WAKE_LINE_NAME];
        wake_source_config_t wake_sources[WAKE_SOURCE_MAX];
        return wake_line_parse(value, wake_names, wake_sources);
    }
    case F_PARTS: {
        board_io_part_t parts[BOARD_IO_PART_MAX];
        return board_io_part_parse(value, parts);
    }
    case F_HOLDS: {
        board_io_expander_hold_t holds[BOARD_IO_HOLD_MAX];
        return board_io_expander_holds_parse(value, holds);
    }
    case F_SENSE: {
        board_io_sense_t facts[BOARD_IO_SENSE_FACTS];
        return board_io_sense_parse(value, facts);
    }
    default:
        return -1;
    }
}

/* The kinds with a parser of their own: rgb's timing, tcal's fit (HW-40), pxa, pxby and dsicopy's words, rotation's words
 * and BOARD_TEXT_KINDS. */
static int parsed_set(const setup_field_t *field, char *value, void *at)
{
    if (BOARD_TEXT_KINDS >> field->kind & 1u) {
        return text_kept(field, board_text_parsed(field->kind, value) >= 0, value, at);
    }
    switch (field->kind) {
    case F_FIT:
        return fit_set(value, at);
    case F_ASPECT:
        return int_of(value, at) && panel_aspect_plausible(*(int *) at);
    case F_PIXEL_BY:   /* @req HW-95 */
        return text_kept(field, pixel_fix_word_valid(value), value, at);
    case F_COPY:   /* @req HW-93 */
        return text_kept(field, !value[0] || !strcmp(value, "auto") || !strcmp(value, "ppa") || !strcmp(value, "cpu"), value, at);
    case F_RGB:
        return rgb_of(value, at);
    default:
        return rotation_set(field, value, at);
    }
}

/* Writes one value into c; how many list items it held (1 for a scalar), 0 when this key does not take it. */
static int field_set(panel_config_t *c, const setup_field_t *f, char *v)
{
    void *at = (char *) c + f->off;
    switch (f->kind) {
    case F_EPD:
    case F_SHAPE:
        if (!one_of(f->kind == F_SHAPE, v, "rect", "round", "proven", "tricolour")) {
            return 0;
        }
        /* fall through */
    case F_STR:
        return json_plain(v) && strlcpy(at, v, f->count) < f->count;
    case F_INT:
        return int_of(v, at);

    case F_BOOL:
        *(bool *) at = v[0] == '1';
        return (v[0] == '0' || v[0] == '1') && !v[1];
    case F_LIST: {
        int got = list_of(v, at, f->count);
        return got > 0 ? got : 0;
    }
    case F_BUS:
        return bus_of(v, at);
    default:
        return parsed_set(f, v, at);
    }
}

#define TEXT_KINDS (1u << F_STR | 1u << F_SHAPE | 1u << F_EPD | 1u << F_PATH | 1u << F_PIXEL_BY | 1u << F_COPY | BOARD_TEXT_KINDS)

/* How many bytes of panel_config_t a field's value spans. */
static size_t field_span(const setup_field_t *field)
{
    if (TEXT_KINDS >> field->kind & 1u) {
        return field->count;
    }
    switch (field->kind) {
    case F_BOOL: return sizeof(bool);
    case F_RGB: return sizeof(int) * 7 + sizeof(bool) * 4;   /* the timing; the guards are fields of their own */
    case F_LIST: case F_FIT: return sizeof(int) * field->count;
    default: return sizeof(int);
    }
}

/* Left out of a line: a field holding what setup_defaults() would, except the four a line always names. */
static bool field_unsaid(const panel_config_t *config, const panel_config_t *blank, const setup_field_t *field)
{
    bool always = field->off == offsetof(panel_config_t, id) || field->kind == F_BUS ||
                  field->off == offsetof(panel_config_t, width) || field->off == offsetof(panel_config_t, height);
    return !always && !memcmp((const char *) config + field->off, (const char *) blank + field->off, field_span(field));
}

/* @req DEV-29. The fields a stored board takes in place, without a restart; the extra I2C buses join here. */
static const char *const LIVE_KEYS[] = {"part"};

/* Whether `config` differs from `was` only in LIVE_KEYS' fields; a text compares to its end, never past it. */
static bool changes_live(const panel_config_t *config, const panel_config_t *was)
{
    for (size_t index = 0; index < NFIELDS; index++) {
        const setup_field_t *field = &FIELDS[index];
        const char *now = (const char *) config + field->off, *before = (const char *) was + field->off;
        bool same = TEXT_KINDS >> field->kind & 1u ? !strncmp(now, before, field->count) : !memcmp(now, before, field_span(field));
        bool live = false;
        for (size_t key = 0; key < sizeof(LIVE_KEYS) / sizeof(LIVE_KEYS[0]); key++) {
            live |= !strcmp(field->key, LIVE_KEYS[key]);
        }
        if (!same && !live) {
            return false;
        }
    }
    return true;
}

static int list_word(char *out, size_t size, const setup_field_t *field, const int *number)
{
    int used = snprintf(out, size, " %s=", field->key);
    for (int item = 0; item < field->count && used > 0 && (size_t) used < size; item++) {
        used += snprintf(out + used, size - (size_t) used, item ? ",%d" : "%d", number[item]);
    }
    return used;
}

static int timing_word(char *out, size_t size, const setup_field_t *field, const panel_rgb_timing_t *timing)
{
    int flags = (timing->hsync_idle_low ? 1 : 0) | (timing->vsync_idle_low ? 2 : 0) | (timing->de_idle_high ? 4 : 0) |
                (timing->pclk_neg ? 8 : 0);
    return snprintf(out, size, " %s=%d,%d,%d,%d,%d,%d,%d,%d", field->key, timing->pclk_hz, timing->hpw, timing->hbp,
                    timing->hfp, timing->vpw, timing->vbp, timing->vfp, flags);
}

static const char *bus_word(panel_bus_t bus)
{
    return bus == PANEL_BUS_SPI ? "spi" : bus == PANEL_BUS_RGB ? "rgb" : bus == PANEL_BUS_QSPI ? "qspi"
         : bus == PANEL_BUS_DSI ? "dsi" : "i80";
}

/* One field as ` key=value`, or nothing where field_unsaid(). */
static int field_word(char *out, size_t size, const panel_config_t *config, const panel_config_t *blank,
                      const setup_field_t *field)
{
    const void *at = (const char *) config + field->off;
    if (field_unsaid(config, blank, field)) {
        return 0;
    }
    switch (field->kind) {
    case F_BOOL:
        return snprintf(out, size, " %s=%d", field->key, *(const bool *) at ? 1 : 0);
    case F_BUS:
        return snprintf(out, size, " %s=%s", field->key, bus_word(*(const panel_bus_t *) at));
    case F_LIST: case F_FIT:
        return list_word(out, size, field, at);
    case F_RGB:
        return timing_word(out, size, field, at);
    case F_INT: case F_ROT: case F_BYTE: case F_ASPECT:
        return snprintf(out, size, " %s=%d", field->key, *(const int *) at);
    default:
        return ((const char *) at)[0] ? snprintf(out, size, " %s=%s", field->key, (const char *) at) : 0;
    }
}

/* Never inlined: in one frame with the blank struct these locals lie past Xtensa's short stack offsets (+120 B). */
static __attribute__((noinline)) int words_write(char *out, size_t size, const panel_config_t *config, const panel_config_t *blank)
{
    size_t used = 0;
    for (size_t field_index = 0; field_index < NFIELDS && used < size; field_index++) {
        int wrote = field_word(out + used, size - used, config, blank, &FIELDS[field_index]);
        if (wrote < 0 || (size_t) wrote >= size - used) {
            return -1;
        }
        used += (size_t) wrote;
    }
    if (used == 0 || used >= size) {
        return -1;
    }
    memmove(out, out + 1, used);   /* the leading space */
    return (int) used - 1;
}

/* @req HW-72. The setup line that would store `config`: its fields only, never mac=, Wi-Fi or share=. */
int panel_setup_line(const panel_config_t *config, char *out, size_t size)
{
    panel_config_t blank;
    setup_defaults(&blank);
    return words_write(out, size, config, &blank);
}

static int field_refused(const char *what, const char *key)
{
    emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"%s\",\"field\":\"%s\",\"note\":\"nothing was "
         "changed. 'help' lists the fields setup takes and their form; fix this one and send the "
         "line again.\"}", what, printable(key));
    return -1;
}

/* Keys the line carries that are no field: setup_prefs() and setup_wifi() take them. */
static bool not_a_field(const char *key)
{
#if PANEL_DEV_PYTHON
    static const char *const OTHERS[] = {"mac", "ssid", "pass", "share", "fp", "confirm", "updates", "devpy"};
#else
    static const char *const OTHERS[] = {"mac", "ssid", "pass", "share", "fp", "confirm", "updates"};
#endif
    for (size_t other = 0; other < sizeof(OTHERS) / sizeof(OTHERS[0]); other++) {
        if (!strcmp(key, OTHERS[other])) {
            return true;
        }
    }
    return false;
}

/* Applies the line's table fields to c, naming each in `changed`; how many, or -1 when refused. */
static int fields_apply(const char *args, panel_config_t *c, char *changed, size_t n, int *nsig)
{
    int applied = 0;
    strlcpy(s_work, args, sizeof(s_work));
    for (char *p = skip_spaces(s_work); *p; p = skip_spaces(p)) {
        char *key = p, *v = strchr(key, '=');
        p = split(p);
        if (v) {
            *v++ = '\0';
        }
        if (v && not_a_field(key)) {
            continue;
        }
        const setup_field_t *f = v ? field_named(key) : NULL;
        if (!f) {
            return field_refused("not a field setup takes", "");   /* the word is not printed: it may be a password's. @req SEC-60 */
        }
        int got = field_set(c, f, v);
        if (!got) {
            return field_refused("a value this field does not take", key);
        }
        *nsig = f->off == offsetof(panel_config_t, sig) ? got : *nsig;
        strlcat(changed, applied++ ? " " : "", n);
        strlcat(changed, f->key, n);
    }
    return applied;
}

/* @req HW-89 @req HW-201. An ST7701 whose init lines are on neither GPIOs nor the expander, nor, with the mix, each on either. */
static bool st7701_without_init_bus(const panel_config_t *config)
{
#if BOARD_IO_ST7701_MIXED_BUS
    const int *wired = config->expander[0] ? &config->expander_pins[BOARD_IO_EXPANDER_INIT_CS] : NULL;
    return board_io_st7701_wants(config->controller) && !board_io_st7701_lines_wired(config->init_spi, wired);
#else
    const int *wired = &config->expander_pins[BOARD_IO_EXPANDER_INIT_CS];
    bool expander_bus = config->expander[0] && wired[0] >= 0 && wired[1] >= 0 && wired[2] >= 0;
    return board_io_st7701_wants(config->controller) && !expander_bus &&
           (config->init_spi[0] < 0 || config->init_spi[1] < 0 || config->init_spi[2] < 0);
#endif
}

/* An rgb configuration the next boot would refuse, refused here, where there
 * is somebody to tell: no timing (there is no controller holding the
 * geometry), or an ST7701 without its 3-wire init bus (@req HW-31). */
static bool rgb_refused(const panel_config_t *c)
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
    if (st7701_without_init_bus(c)) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"an ST7701 with no "
             "init bus\",\"note\":\"this controller scans nothing "
             "until its init arrives over 3-wire SPI - send ispi=cs,sck,sda, or expio= with its expander pins\"}");
        return true;
    }
    return false;
}

/* The checks panel_config_load makes of what it reads back, made here, where
 * there is somebody to tell: a configuration failing them would be stored,
 * rejected at the next boot and left unconfigured. `nsig` is -1 when
 * the line left sig as stored. */
/* @req HW-281. A touch chip's own SPI bus is four pins or none, and opening it on a pin the display is sent on would stop the picture. */
static bool touch_bus_refused(const panel_config_t *c)
{
    if (c->touch_sck < 0 && c->touch_mosi < 0) {
        return false;
    }
    bool refused = c->touch_sck < 0 || c->touch_mosi < 0 || c->touch_miso < 0 || c->touch_cs < 0;
    for (int signal = 0; signal < 8; signal++) {
        refused |= c->sig[signal] >= 0 && (c->sig[signal] == c->touch_sck || c->sig[signal] == c->touch_mosi);
    }
    return refused;
}

/* What a line names beyond its pin map that the next boot could not use: an expander with no bus,
 * a tri-colour choice with no variant, a DSI panel with no timing or link. */
static bool parts_refused(const panel_config_t *c)
{
    if (c->expander[0] && (c->expander_bus[0] < 0 || c->expander_bus[1] < 0)) {   /* @req HW-67 */
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"an io expander with no bus\","
             "\"note\":\"exp= names the chip; expbus=sda,scl says where it is.\"}");
        return true;
    }
    if (touch_bus_refused(c)) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"half a touch bus\","
             "\"note\":\"tsck=, tmosi=, tmiso= and tcs= come together, none of them a display pin.\"}");
        return true;
    }
    board_io_expander_hold_t charge[BOARD_IO_HOLD_MAX];
    if (panel_config_charge_holds(c, charge) < 0) {   /* @req HW-186: chg= is FREE, so it may reach no supply */
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"chg= names a pin that is no charger switch of this board\","
             "\"note\":\"only the pins the board file marks charge: true; the rest go in exhold=.\"}");
        return true;
    }
    if (!strcmp(c->epd, "tricolour") && strcmp(c->epd_opt, "bwr") && strcmp(c->epd_opt, "bwy")) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"epd=tricolour on a board that declares no variant\","
             "\"note\":\"the board file's epdopt=bwr or bwy comes first.\"}");
        return true;
    }
    if (c->bus == PANEL_BUS_DSI && (c->rgb.pclk_hz <= 0 || c->dsi_lanes <= 0 || c->dsi_lane_mbps <= 0)) {   /* @req HW-69 */
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"a DSI panel with no timing or link\",\"note\":\"rgb= "
             "carries its DPI timing and dsi=lanes,mbps,ldo,ldo_mv its link; neither is ever guessed.\"}");
        return true;
    }
    return false;
}

static bool config_refused(const panel_config_t *c, int nsig)
{
    /* An rgb map fills five of the seven signal slots, so the count is per bus. */
    bool dsi = c->bus == PANEL_BUS_DSI;   /* @req HW-69: rst, backlight - either may be absent */
    int need_sig = (c->bus == PANEL_BUS_RGB) ? 5 : dsi ? 2 : 6;
    if (!c->id[0]) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"no id\",\"note\":\"a board "
             "configuration is named by its board file; start the line setup id=<board>.\"}");
        return true;
    }
    if (!panel_config_describes_panel(c) || (nsig >= 0 && nsig < need_sig)) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"does not describe a "
             "panel\",\"w\":%d,\"h\":%d,\"sig0\":%d,\"nsig\":%d,\"need\":%d,\"note\":\"the "
             "next boot would leave the panel unconfigured. Give w and h above 0 and sig= with "
             "at least need pins, the first wired unless the bus is dsi.\"}",
             c->width, c->height, c->sig[0], nsig, need_sig);
        return true;
    }
    if (parts_refused(c)) {
        return true;
    }
    if ((c->bus == PANEL_BUS_I80 || c->bus == PANEL_BUS_RGB) && c->data_width <= 0) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"a parallel bus with "
             "no data lines\",\"note\":\"i80 and rgb carry pixels on data=; give dw= and "
             "data=, or bus=spi.\"}");
        return true;
    }
    return c->bus == PANEL_BUS_RGB && rgb_refused(c);
}

/* Every GPIO a configuration drives, -1s included; how many. The outputs' pins start at `outputs_at`, the power enables' at
 * `power_at`, and they stay last. */
static int pins_of(const panel_config_t *config, int *out, int *outputs_at, int *power_at)
{
    int count = 0;
    for (int signal = 0; signal < 8; signal++) out[count++] = config->sig[signal];
    for (int line = 0; line < 16; line++) out[count++] = config->data[line];
    for (int line = 0; line < 3; line++) out[count++] = config->init_spi[line];
    out[count++] = config->touch_sda;
    out[count++] = config->touch_scl;
    out[count++] = config->touch_rst;
    out[count++] = config->touch_int;
    out[count++] = config->touch_sck;
    out[count++] = config->touch_mosi;
    out[count++] = config->touch_miso;
    out[count++] = config->touch_cs;
    out[count++] = config->expander_bus[0];   /* @req HW-67 */
    out[count++] = config->expander_bus[1];
    for (int line = 0; line < 7; line++) out[count++] = config->coprocessor_pins[line];   /* @req HW-88 */
    out[count++] = config->coprocessor_uart[0];   /* @req DEV-70 */
    out[count++] = config->coprocessor_uart[1];
    board_io_part_t parts[BOARD_IO_PART_MAX];   /* @req HW-172: a part's own bus pair and rail, -1s for none */
    int part_count = board_io_part_parse(config->parts, parts);
    for (int part = 0; part < part_count; part++) {
        for (int pin = 0; pin < BOARD_IO_PART_INTERRUPT; pin++) out[count++] = parts[part].pins[pin];
    }
    *outputs_at = count;
    board_io_out_t entries[BOARD_IO_OUT_MAX];   /* @req HW-172 */
    int outputs = board_io_out_parse(config->outputs, entries);
    for (int entry = 0; entry < outputs; entry++) {
        for (int slot = 0; slot < entries[entry].pin_count; slot++) out[count++] = entries[entry].pins[slot];
    }
    *power_at = count;
    int power_levels[BOARD_IO_POWER_MAX];   /* @req HW-83 */
    int powered = board_io_power_parse(config->power_enable, out + count, power_levels);
    return count + (powered > 0 ? powered : 0);
}

#define PINS_MAX (46 + BOARD_IO_PART_MAX * BOARD_IO_PART_INTERRUPT + BOARD_IO_OUT_MAX + 2 + BOARD_IO_POWER_MAX + 4)   /* the outputs' pins: three of the LED, one a relay; the cell's two and the light sensor's two */

/* @req HW-132 @req DEV-69. The ADC and power pins of the cell and of the light sensor appended at `count`: they may share a rail, so
 * only the reserved and strap scan reads them. */
static int adc_pins_add(const panel_config_t *config, int *out, int count)
{
    out[count++] = config->battery[0];
    out[count++] = config->battery[2];
    out[count++] = config->light_sensor[0];   /* its ADC pin and its power pin, as panel_fp.c owns them */
    out[count++] = config->light_sensor[4];
    return count;
}

/* @req HW-172. An output pin (pins_of's `pin[outputs_at..power_at)`) the line also gives another role: driving it at boot would
 * fight that role. */
static bool outputs_refused(const int *pin, int outputs_at, int power_at)
{
    for (int claimed = outputs_at; claimed < power_at; claimed++) {
        for (int other = 0; other < outputs_at; other++) {
            if (pin[claimed] == pin[other] && pin[other] >= 0) {
                emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"an output pin the line also uses\",\"gpio\":%d,"
                     "\"note\":\"out= names pins driven from boot; one of them has another role in this line.\"}", pin[other]);
                return true;
            }
        }
    }
    return false;
}

/* @req HW-83. A power enable (pins_of's `pin[power_at..count)`) the line also gives another role: driving it at boot would
 * fight that role. */
static bool power_refused(const int *pin, int power_at, int count)
{
    for (int powered = power_at; powered < count; powered++) {
        for (int other = 0; other < power_at; other++) {
            if (pin[other] == pin[powered]) {
                emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"a power enable the line also uses\",\"gpio\":%d,"
                     "\"note\":\"pwr= names pins held from boot; one of them has another role in this line.\"}", pin[powered]);
                return true;
            }
        }
    }
    return false;
}

/* The chip's own flash and PSRAM pins, on every path; over MQTT also a strap
 * the stored configuration (`was`, NULL: none) did not already drive.
 * setup_pins.h says why the two differ. @req DEV-29 */
static bool pins_refused(const panel_config_t *c, const panel_config_t *was, bool remote)
{
    int pin[PINS_MAX], old[PINS_MAX], outputs_at, power_at, old_outputs_at, old_power_at;
    int count = pins_of(c, pin, &outputs_at, &power_at), m = was ? pins_of(was, old, &old_outputs_at, &old_power_at) : 0;
    if (power_refused(pin, power_at, count) || outputs_refused(pin, outputs_at, power_at)) {
        return true;
    }
    count = adc_pins_add(c, pin, count);
    m = was ? adc_pins_add(was, old, m) : 0;
    for (int at = 0; at < count; at++) {
        if (pin[at] < 0) {
            continue;
        }
        const char *why = setup_pin_reserved(s_chip, s_ext && psram_bus_held(), pin[at]);
        bool known = false;
        for (int j = 0; j < m && !known; j++) {
            known = old[j] == pin[at];
        }
        if (!why && remote && setup_pin_strap(s_chip, pin[at]) && !known) {
            why = "a boot strap the stored configuration does not drive";
        }
        if (why) {
            emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"a pin this board cannot give the panel\","
                 "\"gpio\":%d,\"why\":\"%s\",\"note\":\"nothing was changed. A strap is taken from the serial "
                 "console, where somebody is at the board.\"}", pin[at], why);
            return true;
        }
    }
    return false;
}

static bool wifi_refused(const char *what, const char *note)
{
    emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"%s\",\"note\":\"%s Nothing was stored.\"}",
         what, note);
    return true;
}

static bool hex_digits(const char *s)
{
    for (; *s; s++) {
        if (hex_nibble(*s) < 0) {
            return false;
        }
    }
    return true;
}

/* WPA2: 8-63 characters or 64 hex digits; empty is an open network. Decodes v in place. */
static bool pass_ok(char *v)
{
    if (!percent_decode(v)) {
        return false;
    }
    size_t n = strlen(v);
    return n == 0 || (n >= 8 && n <= 63) || (n == 64 && hex_digits(v));
}

/* Optional ssid=/pass= into ssid[33]/pass[65]; true when refused, never naming the pass. @req WEB-16 */
static bool setup_wifi(const char *args, char *ssid, char *pass, bool *have)
{
    char *v = arg(args, "ssid");
    *have = v != NULL;
    if (v && (!percent_decode(v) || !v[0] || strlen(v) > 32)) {
        return wifi_refused("a network name the panel cannot use",
                            "ssid= takes 1 to 32 bytes once its %XX escapes are decoded, and every % "
                            "starts two hex digits. Write a space as %20 and a percent as %25.");
    }
    strlcpy(ssid, v ? v : "", 33);
    v = arg(args, "pass");
    if (v && !*have) {
        return wifi_refused("pass= without ssid=",
                            "a password belongs to a network. Add ssid=<name>, or leave out pass= to "
                            "keep the stored Wi-Fi.");
    }
    if (v && !pass_ok(v)) {
        return wifi_refused("a Wi-Fi password the panel cannot use",
                            "WPA2 takes 8 to 63 characters or 64 hex digits, and an open network an "
                            "empty pass=. Check the password and its %XX escapes (%20 a space, %25 a "
                            "percent).");
    }
    strlcpy(pass, v ? v : "", 65);
    return false;
}

/* The success answer: what changed, the pass only as pass=***, whether the glass asks (@req HW-73), and whether it took effect now or after a restart. */
static void setup_said(const panel_config_t *config, const char *changed, const char *ssid, bool pass, bool live)
{
    char word[3 * 32 + 3] = "null";
    if (ssid) {
        word[0] = '"';
        ssid_word(word + 1, sizeof(word) - 2, ssid);
        strlcat(word, "\"", sizeof(word));
    }
    emit("{\"t\":\"setup\",\"stored\":true,\"id\":\"%s\",\"panel\":\"%dx%d\","
         "\"changed\":\"%s%s%s\",\"wifi\":%s,\"asks\":%s,\"applied\":\"%s\",\"note\":\"%s\"}", config ? config->id : "",
         config ? config->width : 0, config ? config->height : 0, changed, ssid ? (*changed ? " ssid" : "ssid") : "",
         pass ? " pass=***" : "", word, panel_nvs_byte_get("setuprvt", "pend", 0) ? "true" : "false", live ? "live" : "restart",
         live ? "saved and applied; the parts it names are attached now." : "saved. Restarting into it.");
    ESP_LOGI(TAG, "stored%s%s - %s", config ? " a configuration" : "", ssid ? " and Wi-Fi" : "", live ? "applied live" : "restarting");
}

/* Stores config (NULL: the line changed no board field) and the line's Wi-Fi, and says so; false when it did not. */
static bool setup_store(const panel_config_t *config, const char *args, const char *changed, bool live)
{
    char ssid[33], pass[65];
    bool wifi;
    if (setup_wifi(args, ssid, pass, &wifi)) {
        return false;
    }
    if (!config && !wifi) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"nothing to change\",\"note\":\"setup "
             "id=... replaces the configuration, setup <field>=<value> ... changes those fields, "
             "setup ssid=... pass=... the Wi-Fi. 'help' lists the fields.\"}");
        return false;
    }
    /* Wi-Fi first: if it fails, the configuration is not written either. */
    esp_err_t err = wifi ? panel_wifi_store(ssid, pass) : ESP_OK;
    if (err == ESP_OK && config) {
        err = panel_settings_propose(config, s_say ? "mqtt" : "serial", false);
    }
    if (err != ESP_OK) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"%s\"}", esp_err_to_name(err));
        return false;
    }
    setup_said(config, changed, wifi ? ssid : NULL, arg(args, "pass") != NULL, live);
    return true;
}

static void setup_restore(void);

/* A reset on probation is a rollback to the probe: a line stored over the cable shows the image runs and is reachable, so it is kept first. @req OTA-11 */
static void restart_confirmed(void)
{
    panel_ota_confirm();
    vTaskDelay(pdMS_TO_TICKS(250));
    panel_restart_planned();
}

/* @req DEV-29. A line from MQTT naming Wi-Fi, refused: a network the board cannot join takes it off the broker. */
static bool remote_wifi_refused(const char *args)
{
    bool ssid = arg(args, "ssid") != NULL;
    if (!s_say || !(ssid || arg(args, "pass"))) {
        return false;
    }
    emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"Wi-Fi over MQTT\",\"field\":\"%s\",\"note\":\"nothing "
         "was changed. A network is set on the glass, the console or the page.\"}", ssid ? "ssid" : "pass");
    return true;
}

/* A choice key with a word it does not take: said, and the line stores nothing. Always true. */
static bool choice_refused(const char *key, const char *words)
{
    emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"%s takes %s\",\"field\":\"%s\",\"note\":\"nothing was changed.\"}", key, words, key);
    return true;
}

/* @req DEV-29. `confirm=` takes skip or ask; anything else is refused before the line stores. */
static bool confirm_refused(const char *args)
{
    char *word = arg(args, "confirm");
    if (!word || !strcmp(word, "skip") || !strcmp(word, "ask")) {
        return false;
    }
    return choice_refused("confirm", "skip or ask");
}

/* @req OTA-3. `updates=` names where updates come from (lumilang, server or off); anything else is refused before the line stores. */
static bool updates_refused(const char *args)
{
    update_source_t source;
    char *word = arg(args, "updates");
    return word && !panel_ota_source_named(word, &source) && choice_refused("updates", "lumilang, server or off");
}
#if PANEL_DEV_PYTHON

bool cap_python_dev_arm(unsigned minutes);   /* cap_python_dev.h; a PANEL_DEV_PYTHON=1 image always links it */

/* @req DEV-49. `devpy=<1..60>` arms the dev Python session for that many minutes, `devpy=0` disarms; RAM only, so a
 * reboot disarms. From the console, the page or the broker alike (decided 2026-10-22: the build gate and the MCP's panel
 * scope are the controls, not where the line came from). Whether one came. */
static bool setup_dev_python(const char *args)
{
    char *minutes = arg(args, "devpy");
    if (!minutes) {
        return false;
    }
    int value = -1;
    bool digits = *minutes && strspn(minutes, "0123456789") == strlen(minutes) && strlen(minutes) <= 2;
    if (digits) {
        value = atoi(minutes);
    }
    if (!digits || value > 60 || !cap_python_dev_arm((unsigned) value)) {
        emit("{\"t\":\"setup\",\"devpy\":false,\"err\":\"devpy takes 0..60 minutes\",\"field\":\"devpy\"}");
    } else {
        emit("{\"t\":\"setup\",\"devpy\":%d,\"note\":\"%s\"}", value,
             value ? "the dev Python session answers PY* lines until then or a reboot." : "the dev Python session is disarmed.");
    }
    return true;
}
#endif

/* `share=0|1` (@req HW-72), `fp=skipped` (HW-51's NVS fp/state), `confirm=skip|ask` (DEV-29) and `updates=` (OTA-3): choices, not the board's
 * wiring; whether any came. confirm= is stored first, so the fields beside it are already under it. */
static bool setup_choices(const char *args)
{
    char *share = arg(args, "share");
    if (share && (!strcmp(share, "0") || !strcmp(share, "1"))) {
        screen_confirm_share(share[0] == '1');
    }
    bool said = share != NULL;
    char *confirm = arg(args, "confirm");
    if (confirm) {
        screen_confirm_skip(!strcmp(confirm, "skip"));
        said = true;
    }
    update_source_t source;   /* @req OTA-3: updates_refused() checked the word */
    if (panel_ota_source_named(arg(args, "updates"), &source)) {
        panel_ota_source_set(source);
        said = true;
    }
    char *fingerprint = arg(args, "fp");
    if (fingerprint && !strcmp(fingerprint, "skipped")) {
        panel_nvs_text_set("fp", "state", "skipped");
    }
#if PANEL_DEV_PYTHON
    said |= setup_dev_python(args);
#endif
    return said || fingerprint != NULL;
}

/* Stores what the line changed as a proposal the glass confirms, the one replaced kept for `setup restore`. @req DEV-29 @req HW-73 */
static bool setup_commit(panel_config_t *config, int field_count, const char *args, const char *changed, bool live)
{
    strlcpy(config->src, s_say ? "mqtt" : "serial", sizeof(config->src));   /* @req DEV-28 */
    config->rotation = config->rotation < 0 ? config->rotation_mount : config->rotation;   /* @req HW-70: unsaid is as mounted */
    bool chosen = setup_choices(args);
    if (chosen && field_count == 0 && !arg(args, "ssid")) {
        emit("{\"t\":\"setup\",\"stored\":true,\"share\":%s,\"confirm\":\"%s\",\"updates\":\"%s\",\"note\":\"saved; nothing about the board changed.\"}",
             screen_confirm_sharing() ? "true" : "false", screen_confirm_skipping() ? "skip" : "ask", panel_ota_source_name());
        return false;
    }
    return setup_store(field_count > 0 ? config : NULL, args, changed, live);
}

/* @req SEC-24. False, said, when mac= names another board; neither MAC is printed. The factory address is what the page's ROM loader
 * reads, and every chip has it: the P4 has no Wi-Fi station address. */
static bool addressed_here(const char *args)
{
    char *mac = arg(args, "mac");
    if (!mac) {
        return true;
    }
    uint8_t mine[6];
    if (esp_read_mac(mine, ESP_MAC_EFUSE_FACTORY) != ESP_OK) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"own address unread\"}");
        return false;
    }
    char mine_text[18];
    snprintf(mine_text, sizeof(mine_text), "%02X:%02X:%02X:%02X:%02X:%02X",
             mine[0], mine[1], mine[2], mine[3], mine[4], mine[5]);
    if (strcasecmp(mac, mine_text) != 0) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"wrong board\","
             "\"note\":\"refused. This "
             "configuration was measured on a different board, and a pin map "
             "belongs to the board it was measured on - writing it here would "
             "drive sixteen pins according to a map of some other "
             "hardware.\"}");
        return false;
    }
    return true;
}

/* @req HW-147. `setup len=N rest`: N counts rest; a line with a hole in it is refused, not stored short. */
static bool length_kept(char **args)
{
    if (strncmp(*args, "len=", 4)) {
        return true;
    }
    char *end;
    long sent = strtol(*args + 4, &end, 10);
    char *rest = *end == ' ' ? end + 1 : end;
    long got = (long) strlen(rest);
    if (got != sent) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"the line arrived cut short\",\"got\":%ld,"
             "\"sent\":%ld,\"note\":\"bytes were lost on the way; nothing was stored. Send it again.\"}", got, sent);
        return false;
    }
    *args = rest;
    return true;
}

/* @req DEV-29. Whether a line over a stored `was` takes effect without a restart: no Wi-Fi, only parts, each attachable live. */
static bool applies_live(const char *args, const panel_config_t *config, const panel_config_t *was)
{
    return !arg(args, "ssid") && !arg(args, "pass") && changes_live(config, was) && part_attach_live(part_attach_changes(was->parts, config->parts));
}

/* Whether the line's fields over `was` (or the defaults) were stored and need a restart; a part-only change is applied here
 * instead (DEV-29). Out of line: its frame stays off restore's path. */
static __attribute__((noinline)) bool setup_change(char *args, panel_config_t *config, panel_config_t *was)
{
    bool full = arg(args, "id") != NULL;
    bool stored = panel_config_load(was) == ESP_OK;
    if (full) {
        setup_defaults(config);
    } else {
        *config = *was;
    }
    char changed[192] = "";
    int signal_count = -1;
    int field_count = fields_apply(args, config, changed, sizeof(changed), &signal_count);
    if (field_count < 0) {
        return false;
    }
    if (field_count > 0 && !full && !stored) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"no stored configuration to change\","
             "\"note\":\"this board has no stored configuration, and changing a field of nothing "
             "would store a guess as if it were measured. Send a whole line, setup id=... - the "
             "flashing page has one for every board on file.\"}");
        return false;
    }
    if (field_count > 0 && (config_refused(config, signal_count) || pins_refused(config, stored ? was : NULL, s_say != NULL))) {
        return false;
    }
    bool live = field_count > 0 && stored && applies_live(args, config, was);
    if (!setup_commit(config, field_count, args, changed, live)) {
        return false;
    }
    if (live) {
        part_attach_swap(part_attach_changes(was->parts, config->parts), config->parts, config->touch_sda, config->touch_scl);
    }
    return !live;
}

/* @req DEV-29. `setup show`: the stored line as panel_setup_line() writes it (no MAC, no Wi-Fi) and the confirm choice. Past
 * emit()'s 512 bytes: a whole line is 511. */
static void setup_show(void)
{
    enum { ANSWER_MAX = SETUP_LINE_MAX + 64 };
    panel_config_t *config = malloc(sizeof(*config));
    char *line = malloc(SETUP_LINE_MAX), *answer = malloc(ANSWER_MAX);
    if (config && line && answer && panel_config_load(config) == ESP_OK && panel_setup_line(config, line, SETUP_LINE_MAX) > 0) {
        snprintf(answer, ANSWER_MAX, "{\"t\":\"setup\",\"line\":\"%s\",\"confirm\":\"%s\"}", printable(line),
                 screen_confirm_skipping() ? "skip" : "ask");
        printf("%s\n", answer);
        fflush(stdout);
        if (s_say) {
            s_say(answer);
        }
    } else {
        emit("{\"t\":\"setup\",\"line\":null,\"note\":\"no stored configuration, or no memory to read it.\"}");
    }
    free(config);
    free(line);
    free(answer);
}

/* `setup` at any time: id= replaces the configuration, a line without it changes the fields it names. */
static void setup_line(char *args)
{
    if (!strcmp(args, "restore")) {
        setup_restore();
        return;
    }
    if (!strcmp(args, "show")) {
        setup_show();
        return;
    }
    if (remote_wifi_refused(args) || confirm_refused(args) || updates_refused(args) || !addressed_here(args)) {
        return;
    }
    panel_config_t *pair = malloc(2 * sizeof(*pair));   /* @req DEV-21: two configurations off the 6 KB task's stack */
    if (!pair) {
        emit("{\"t\":\"setup\",\"stored\":false,\"err\":\"%s\"}", esp_err_to_name(ESP_ERR_NO_MEM));
        return;
    }
    bool restarts = setup_change(args, &pair[0], &pair[1]);
    free(pair);
    if (!restarts) {
        return;
    }

    /* Restarting rather than reconfiguring in place. panel_display_start()
     * binds the panel to LVGL once and there is no unbind; a boot is the
     * shortest path to "the screen comes up", and it also proves the stored
     * copy is readable rather than only that it was written. */
    if (s_arrived) {
        xSemaphoreGive(s_arrived);
    }
    restart_confirmed();
}

static void cmd_setup(char *args)
{
    if (!s_say && strlen(args) > 64 && strncmp(args, "len=", 4)) {
        ESP_LOGW(TAG, "a setup line of %d bytes came without len=; bytes lost on the way would not be named", (int) strlen(args));   /* @req HW-147 */
    }
    if (length_kept(&args)) {
        setup_line(args);
    }
}

/* `setup restore`: the configuration the last setup line replaced, back, and restart into it. @req DEV-29 */
static void setup_restore(void)
{
    char id[32];
    esp_err_t restored = screen_confirm_restore(id, sizeof(id));
    if (restored == ESP_ERR_NOT_FOUND) {
        emit("{\"t\":\"setup\",\"restored\":false,\"err\":\"nothing to restore\",\"note\":\"no setup line "
             "has replaced a configuration on this board.\"}");
        return;
    }
    if (restored != ESP_OK) {
        emit("{\"t\":\"setup\",\"restored\":false,\"err\":\"%s\"}", esp_err_to_name(restored));
        return;
    }
    emit("{\"t\":\"setup\",\"restored\":true,\"id\":\"%s\",\"note\":\"the previous configuration is back%s. "
         "Restarting into it; setup restore again undoes this.\"}", printable(id), id[0] ? "" : " (none: not set up)");
    if (s_arrived) {
        xSemaphoreGive(s_arrived);
    }
    restart_confirmed();
}

/* One per wire; the lock keeps two lines from dispatching at once. @req WEB-16 */
static SemaphoreHandle_t s_dispatch_lock;

void panel_setup_remote(char *fields, void (*say)(const char *line))
{
    if (s_dispatch_lock) {
        xSemaphoreTake(s_dispatch_lock, portMAX_DELAY);
    }
    s_say = say;
    if (strnlen(fields, SETUP_LINE_MAX) >= SETUP_LINE_MAX) {
        line_refused();
    } else {
        cmd_setup(fields);   /* does not return when it stores a change that restarts */
    }
    s_say = NULL;
    if (s_dispatch_lock) {
        xSemaphoreGive(s_dispatch_lock);
    }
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
    panel_wifi_ap_t *rows;
    int count = panel_wifi_scan_take(&rows);
    for (int index = 0; index < count; index++) {
        char word[3 * 32 + 1];
        ssid_word(word, sizeof(word), rows[index].ssid);
        emit("{\"t\":\"wifi\",\"ap\":\"%s\",\"rssi\":%d,\"open\":%s}", word, rows[index].rssi,
             rows[index].open ? "true" : "false");
    }
    free(rows);
    emit("{\"t\":\"wifi\",\"scan\":%d}", count);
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
             "erased. After a restart the panel shows its own screen offline; Settings, or wifi here, joins again.\"}");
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
    panel_ota_confirm();   /* the provision restarts: on probation that is a rollback */
    /* Does not return. */
    panel_wifi_provision(args, pass);
}

/* What is neither kept as an ordinary value nor read back: a value named for a secret, and an address that carries a login,
 * which the MQTT client prints when it cannot read it. @req SEC-60 */
static bool keep_holds_secret(const char *key, const char *value)
{
    static const char *const SECRET[] = {"pass", "token", "claim", "secret", "psk", "pair"};
    for (size_t index = 0; index < sizeof SECRET / sizeof SECRET[0]; index++) {
        if (strstr(key, SECRET[index])) {
            return true;
        }
    }
    const char *address = strstr(value, "://");
    return address && strchr(address, '@');
}

/* `keep get|set|secret|erase <plugin> <key> [value]`: value is the rest of the line. The answer repeats no word of it, for a password may
 * stand in the wrong place. @req WEB-16 @req SEC-60 */
/* `keep`'s `action` done, its answer in `*done`; false for an action it has not. */
static bool keep_do(const char *action, const char *plugin, const char *key, const char *value, char *got, size_t room, esp_err_t *done)
{
#if DOOR_SECRETS
    if (strncmp(plugin, CAP_SECRET_OWNER, sizeof CAP_SECRET_OWNER - 1) == 0) {
        *done = ESP_ERR_NOT_ALLOWED;       /* `secret`'s rows: a half-written one would lose its value and keep its name @req SEC-67 */
        return true;
    }
#endif
    if (strcmp(action, "get") == 0) {
        *done = cap_keep_get(plugin, key, got, room);
        *done = *done == ESP_OK && keep_holds_secret(key, got) ? ESP_ERR_NOT_ALLOWED : *done;
    } else if (strcmp(action, "set") == 0) {
        *done = keep_holds_secret(key, value) ? ESP_ERR_NOT_ALLOWED : cap_keep_set(plugin, key, value);
    } else if (strcmp(action, "secret") == 0) {
        *done = cap_keep_set_secret(plugin, key, value);
    } else if (strcmp(action, "erase") == 0) {
        *done = cap_keep_erase(plugin, key);
    } else {
        return false;
    }
    return true;
}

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
    if (!keep_do(args, plugin, key, value, got, sizeof(got), &e)) {
        emit("{\"t\":\"err\",\"msg\":\"keep get|set|secret|erase\"}");
        return;
    }
    if (e != ESP_OK) {
        emit("{\"t\":\"keep\",\"err\":\"%s\"}", esp_err_to_name(e));
    } else if (strcmp(args, "get") == 0) {
        emit("{\"t\":\"keep\",\"value\":\"%s\"}", printable(got));
    } else {
        emit("{\"t\":\"keep\",\"ok\":true}");
    }
}

#if DOOR_SECRETS
#define LENT_USAGE "secret set <app> <name> <https://host> <value>, secret list, secret erase <app> [name]"

static void secret_rows(void)
{
    cap_secret_row_t row;
    unsigned count = 0;
    for (size_t index = 0; index < CAP_SECRET_ROWS; index++) {
        if (cap_secret_row(index, &row)) {
            count++;
            emit("{\"t\":\"secret\",\"app\":\"%s\",\"name\":\"%s\",\"origin\":\"%s\"}", row.app, row.name, row.origin);
        }
    }
    emit("{\"t\":\"secret\",\"kept\":%u}", count);
}

/* `secret set <app> <name> <origin> <value>`, `secret list`, `secret erase <app> [name]`: what a person lends a Python app to
 * sign in with. As `keep`, an answer repeats no word of the line and nothing reads a value back. @req SEC-67 @req SEC-60 */
static void cmd_secret(char *args)   // namecheck: ok the door's cmd_<verb> table, as every verb here
{
    char *app = split(args), *name = split(app);
    char *origin = split(name), *value = split(origin);
    esp_err_t done = ESP_ERR_INVALID_ARG;
    if (!cap_secret_put) {   /* one object file: all or none */
        done = ESP_ERR_NOT_SUPPORTED;
    } else if (strcmp(args, "list") == 0) {
        secret_rows();
        return;
    } else if (strcmp(args, "set") == 0) {
        done = cap_secret_put(app, name, origin, value);
        memset(value, 0, strlen(value));
    } else if (strcmp(args, "erase") == 0) {
        done = cap_secret_erase(app, name[0] ? name : NULL);
    }
    if (done == ESP_OK) {
        emit("{\"t\":\"secret\",\"ok\":true}");
    } else {
        emit("{\"t\":\"secret\",\"err\":\"%s\",\"note\":\"%s\"}", esp_err_to_name(done),
             cap_secret_put ? LENT_USAGE : "this image has no secret capability");
    }
}
#endif

/* RFC 4648 base64 of n bytes; out holds 4 * ceil(n / 3) + 1. */
static void base64(char *out, const uint8_t *in, size_t n)
{
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t) in[i] << 16 | (i + 1 < n ? (uint32_t) in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        *out++ = A[v >> 18 & 63];
        *out++ = A[v >> 12 & 63];
        *out++ = i + 1 < n ? A[v >> 6 & 63] : '=';
        *out++ = i + 2 < n ? A[v & 63] : '=';
    }
    *out = '\0';
}

/* The self-signed certificate, base64 DER: public, what enrolment will send. */
static void ident_cert(void)
{
    uint8_t der[SETUP_SELF_MAX];
    char b64[(SETUP_SELF_MAX + 2) / 3 * 4 + 1];
    size_t n = 0;
    esp_err_t e = cap_ident_self ? cap_ident_self(der, sizeof der, &n) : ESP_ERR_NOT_SUPPORTED;
    if (e != ESP_OK) {
        emit("{\"t\":\"ident\",\"err\":\"%s\"}", esp_err_to_name(e));
        return;
    }
    base64(b64, der, n);
    printf("{\"t\":\"ident\",\"cert\":\"%s\"}\n", b64);
    fflush(stdout);
}

/* The state and the id; before the key (no Wi-Fi yet) the id is null and says why, never a MAC. */
static void ident_state(void)
{
    char id[SETUP_ID_LEN + 1];
    esp_err_t e = cap_ident_id ? cap_ident_id(id) : ESP_ERR_NOT_SUPPORTED;
    if (e == ESP_OK) {
        emit("{\"t\":\"ident\",\"state\":\"%s\",\"id\":\"%s\"}", cap_ident_state_name(), id);
    } else {
        emit("{\"t\":\"ident\",\"state\":\"%s\",\"id\":null,\"why\":\"%s\"}", cap_ident_state_name(),
             esp_err_to_name(e));
    }
}

/* `ident state|cert|reset`: the state and id, the self-signed certificate, or erase the key (a new identity);
 * never key bytes. @req SEC-10 */
static void cmd_ident(char *args)
{
    if (!cap_ident_reset) {
        emit("{\"t\":\"ident\",\"err\":\"this image has no ident capability\"}");
    } else if (strcmp(args, "state") == 0) {
        ident_state();
    } else if (strcmp(args, "cert") == 0) {
        ident_cert();
    } else if (strcmp(args, "reset") == 0) {
        esp_err_t e = cap_ident_reset();
        emit("{\"t\":\"ident\",\"reset\":%s,\"state\":\"%s\"}", e == ESP_OK ? "true" : "false",
             cap_ident_state_name());
    } else {
        emit("{\"t\":\"err\",\"msg\":\"ident state|cert|reset\"}");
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
         "\"version\":\"%s\",\"note\":\"saved. The update check runs "
         "now and installs whatever this manifest names, "
         "signed and on probation like any other image.\"}",
         url, app ? app->version : "?");
    ESP_LOGI(TAG, "following <Redact>%s</Redact>", url);
}

static void cmd_id(char *args)
{
    (void) args;
    panel_config_t cur;
    panel_config_load(&cur);
    panel_setup_announce(&cur);
}

static void emit_outcome(const char *verb, esp_err_t error)
{
    emit("{\"t\":\"%s\",\"ok\":%s,\"err\":\"%s\"}", verb, error == ESP_OK ? "true" : "false", esp_err_to_name(error));
}

static void cmd_forget(char *args)
{
    (void) args;
    esp_err_t err = panel_config_forget();
#if CONFIG_BOARD_IO_INIT_TABLE
    esp_err_t table = board_io_init_forget();   /* @req HW-288: a stored start-up table goes with the setup */
    err = err ? err : table;
#endif
    emit_outcome("forget", err);
}

static void cmd_restart(char *args)
{
    (void) args;
    emit("{\"t\":\"note\",\"msg\":\"restarting\"}");
    vTaskDelay(pdMS_TO_TICKS(100));
    panel_restart_planned();
}

/* @req OTA-20. `confirm`: the person at the cable says the running image works, so a reset boots it and not the probe. */
static void cmd_confirm(char *args)   // namecheck: ok the door's cmd_<verb> table, as every verb here
{
    (void) args;
    char reply[48];
    panel_ota_confirm_by_hand(reply, sizeof reply);
    emit("{\"t\":\"image\",\"note\":\"%s\"}", reply);
}

static void cmd_screen(char *args)   // namecheck: ok the door's cmd_<verb> table, as every verb here
{
    panel_confirm_command(args);   /* @req HW-72 */
}

/* @req HW-52. Which firmware and build answers, for the page's gate (WEB-28): the build is the ELF sha256's first 8 bytes. */
static void cmd_hello(char *args)   // namecheck: ok COMMANDS' handler shape
{
    (void) args;
    const esp_app_desc_t *app = esp_app_get_description();
    char build[17] = "0000000000000000";
    for (int index = 0; app && index < 8; index++) {
        snprintf(build + 2 * index, 3, "%02x", app->app_elf_sha256[index]);
    }
    emit("{\"t\":\"hello\",\"fwk\":\"panel\",\"fw\":\"%s\",\"build\":\"%s\"}", app ? printable(app->version) : "?", build);
}

/* @req HW-133. `epd`: what the e-paper's bring-up showed on its pins, the object up/device carries. */
static void cmd_epd(char *args)   // namecheck: ok the door's cmd_<verb> table, as every verb here
{
    (void) args;
    epd_check_t check;
    char json[EPD_CHECK_JSON_MAX];
    if (panel_display_epd_check(&check) && epd_check_json(&check, json, sizeof(json)) > 0) {
        emit("{\"t\":\"epd\",\"ok\":true,\"check\":%s}", json);
    } else {
        emit("{\"t\":\"epd\",\"ok\":false,\"err\":\"no e-paper display is running\"}");
    }
}

static void cmd_help(char *args)
{
    (void) args;
    emit("{\"t\":\"help\",\"cmd\":\"id                 who this board is, "
         "and whether it has a stored configuration\"}");
    emit("{\"t\":\"help\",\"cmd\":\"setup <fields>     id=... replaces the "
         "configuration, without id= only the fields named change; restarts into it\"}");
    emit("{\"t\":\"help\",\"cmd\":\"setup rot=0|90|180|270 rotm=... rotby=auto|controller|cpu|ppa "
         "madctl=-1..255  the rotation shown and mounted, who turns it, a raw MADCTL at boot\"}");   /* @req HW-70 */
    emit("{\"t\":\"help\",\"cmd\":\"setup pxa=750..1333 pxby=auto|off|stretch|ppa  the pixel's width over its height "
         "times 1000, and who corrects a tall pixel (ppa: a P4 only)\"}");   /* @req HW-95 */
    emit("{\"t\":\"help\",\"cmd\":\"setup dsicopy=auto|ppa|cpu  who copies a DSI flush into the framebuffer "
         "(cpu: no PPA client; rotby=ppa and pxby=ppa then run on the CPU)\"}");   /* @req HW-93 */
    emit("{\"t\":\"help\",\"cmd\":\"setup len=N <fields>  N counts the bytes after it; a line that came "
         "short is refused, not stored\"}");   /* @req HW-147 */
    emit("{\"t\":\"help\",\"cmd\":\"setup restore      the configuration the last setup "
         "replaced, back; again undoes it\"}");
    emit("{\"t\":\"help\",\"cmd\":\"confirm            the running image works: ends its probation, so a reset boots it\"}");   /* @req OTA-20 */
    emit("{\"t\":\"help\",\"cmd\":\"forget             erase the stored "
         "configuration\"}");
    emit("{\"t\":\"help\",\"cmd\":\"wifi <ssid> <pass>  join a network "
         "without using the screen; %%20 for a space in the ssid; 'wifi "
         "forget' erases it; 'wifi scan' lists the networks in reach\"}");
    emit("{\"t\":\"help\",\"cmd\":\"keep get|set|secret|erase <plugin> "
         "<key> [value]  a plugin's keep; a secret is never printed\"}");
#if DOOR_SECRETS
    emit("{\"t\":\"help\",\"cmd\":\"%s  what an app signs in with; never printed\"}", LENT_USAGE);
#endif
    emit("{\"t\":\"help\",\"cmd\":\"ident state|cert|reset   the cloud identity's "
         "state and id, its self-signed certificate; 'reset' erases its key, a new key is a new id\"}");
    emit("{\"t\":\"help\",\"cmd\":\"follow [url]       which set this "
         "panel follows; 'follow default' returns to the compiled-in "
         "channel. Installing a plugin is following a different "
         "manifest - see the store.\"}");
    emit("{\"t\":\"help\",\"cmd\":\"screen [ack|refused <id> | share 0|1 | confirm <digits> | skip]  the reports a kept or "
         "reverted configuration left, sharing them, the digits a board without input shows\"}");
    emit("{\"t\":\"help\",\"cmd\":\"epd                 what the e-paper's power, reset, BUSY and first refresh showed\"}");
    emit("{\"t\":\"help\",\"cmd\":\"restart            reboot\"}");
    char keys[NFIELDS * 12] = "";
    for (size_t i = 0; i < NFIELDS; i++) {
        strlcat(keys, FIELDS[i].key, sizeof(keys));
        strlcat(keys, " ", sizeof(keys));
    }
    emit("{\"t\":\"help\",\"fields\":\"mac %s(lists a,b,..; flags 0|1); ssid=%%XX pass=%%XX "
         "join Wi-Fi too (%%20 a space, %%25 a percent), absent keeps the stored one; share=0 stops screen reports\"}", keys);
}

#if CONFIG_BOARD_IO_INIT_TABLE
/* @req HW-288. A start-up table for the controller a setup line names, kept in flash for the next start. */
static void console_lcdinit(char *args)
{
    emit_outcome("lcdinit", board_io_init_line(args));
}
#endif

static const struct {
    const char *name;
    void (*run)(char *args);
} COMMANDS[] = {
    {"setup", cmd_setup},   {"id", cmd_id},         {"who", cmd_id},
    {"forget", cmd_forget}, {"wifi", cmd_wifi},     {"keep", cmd_keep}, {"ident", cmd_ident},
#if DOOR_SECRETS
    {"secret", cmd_secret},
#endif
    {"follow", cmd_follow}, {"restart", cmd_restart}, {"confirm", cmd_confirm}, {"help", cmd_help},
    {"screen", cmd_screen}, {"?", cmd_help}, {"hello", cmd_hello}, {"epd", cmd_epd},
#if CONFIG_BOARD_IO_INIT_TABLE
    {"lcdinit", console_lcdinit},
#endif
};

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
        /* Not echoed: a line that is not a verb may be the rest of a secret. */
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
        line_refused();
    } else {
        dispatch(copy);
    }
    return true;
}

static int read_uart(uint8_t *bytes, size_t count)
{
    return uart_read_bytes(SETUP_UART, bytes, count, 0);
}

#ifdef SETUP_NATIVE_USB
static int read_usb(uint8_t *bytes, size_t count)
{
    return usb_serial_jtag_read_bytes(bytes, count, 0);
}
#endif

static volatile bool s_typed_u0, s_typed_usj;

void panel_setup_console_seen(bool *u0, bool *usj)
{
    *u0 = s_typed_u0;
    *usj = s_typed_usj;
}

static const char RESTART[] = "restart";
#define START_LOST ((uint8_t) sizeof RESTART)

/* One console: how it is read, and of a line that arrives while no task reads: how much of RESTART it matches. */
typedef struct {
    int (*read)(uint8_t *bytes, size_t count);
    volatile bool *typed;
    uint8_t matched;   /* START_LOST: the line's start is gone, so its rest runs nothing */
} console_t;

/* A console's line in the making; it lives with the task, off its stack (DEV-21's `restore` bound). */
typedef struct {
    char line[SETUP_LINE_MAX];
    size_t length;
    bool too_long;
} console_line_t;

#ifdef SETUP_NATIVE_USB
#define CONSOLES 2   /* UART0 and the chip's own USB */
#else
#define CONSOLES 1
#endif
#define CONSOLE_STACK    6144     /* tools/stackbound.json's `restore` holds `setup restore` to it with 25% spare (DEV-21) */
#define CONSOLE_IDLE_MS  60000    /* a page or a person between two lines */
#define CONSOLE_FIRST_MS 1000     /* a start that brought no byte: the look at boot */
#define CONSOLE_RETRY_US 250000   /* no room for the task: the bytes wait in the driver's ring */
#define CONSOLE_TRIES    8        /* then each line is refused, and only `restart` works */
static console_t s_console[CONSOLES];
static size_t s_consoles;
static portMUX_TYPE s_console_lock = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_console_task;      /* NULL while nobody types: the next byte starts it */
static esp_timer_handle_t s_console_wake;

/* From static text: a full panel says it too. */
static void line_not_run(void)
{
    fputs("{\"t\":\"err\",\"msg\":\"not run: out of memory or the line's start was lost\",\"note\":\"restart works\"}\n", stdout);
    fflush(stdout);
}

static void console_feed(console_t *console, console_line_t *line, uint8_t byte)
{
    if (byte == '\r') {
        return;
    }
    if (byte == '\n') {
        line->line[line->length] = '\0';     /* a value keeps its trailing spaces (WEB-16) */
        xSemaphoreTake(s_dispatch_lock, portMAX_DELAY);
        if (console->matched) {
            line_not_run();
        } else if (line->too_long) {
            line_refused();
        } else {
            *console->typed |= bfp_line_looks_typed(line->line);   /* @req HW-34: con.u0 / con.usj */
            dispatch(line->line);
        }
        xSemaphoreGive(s_dispatch_lock);
        line->length = 0;
        line->too_long = false;
        console->matched = 0;
    } else if (line->length < sizeof(line->line) - 1) {
        line->line[line->length++] = (char) byte;
    } else {
        line->too_long = true;
    }
}

/* From either driver's receive interrupt: the task is told, or started when there is none. @req DEV-54 */
static void console_byte(BaseType_t *woken)
{
    portENTER_CRITICAL_ISR(&s_console_lock);
    if (s_console_task) {
        vTaskNotifyGiveFromISR(s_console_task, woken);
    } else {
        esp_timer_start_once(s_console_wake, 0);   /* already armed: that start reads this byte too */
    }
    portEXIT_CRITICAL_ISR(&s_console_lock);
}

static void wake_on_uart(uart_port_t port, uart_select_notif_t what, BaseType_t *woken)
{
    (void) port;
    if (what == UART_SELECT_READ_NOTIF) {
        console_byte(woken);
    }
}

#ifdef SETUP_NATIVE_USB
static void wake_on_usb(usj_select_notif_t what, int *woken)
{
    BaseType_t higher = pdFALSE;
    if (what == USJ_SELECT_READ_NOTIF) {
        console_byte(&higher);
    }
    *woken |= higher;
}
#endif

/* What every console has now, fed to its line; whether there was any. */
static bool consoles_read(console_line_t *lines)
{
    bool got = false;
    for (size_t index = 0; index < s_consoles; index++) {
        uint8_t bytes[32];
        int count = s_console[index].read(bytes, sizeof(bytes));
        for (int at = 0; at < count; at++) {
            console_feed(&s_console[index], &lines[index], bytes[at]);
        }
        got |= count > 0;
    }
    return got;
}

/* The one task of both consoles, there only while somebody types; a line left unfinished that long goes with it. @req DEV-54 */
static void setup_task(void *argument)
{
    console_line_t *lines = argument;
    uint32_t quiet = 0, limit = CONSOLE_FIRST_MS;
    while (quiet < limit) {
        if (consoles_read(lines)) {
            quiet = 0;
            limit = CONSOLE_IDLE_MS;
        } else if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000))) {
            quiet += 1000;
        }
    }
    if (plug_stack_unwatch) {
        plug_stack_unwatch(xTaskGetCurrentTaskHandle());
    }
    for (size_t index = 0; index < s_consoles; index++) {
        if (lines[index].length) {
            s_console[index].matched = START_LOST;
        }
    }
    free(lines);
    portENTER_CRITICAL(&s_console_lock);
    s_console_task = NULL;
    portEXIT_CRITICAL(&s_console_lock);
    if (ulTaskNotifyTake(pdTRUE, 0)) {
        esp_timer_start_once(s_console_wake, 0);   /* a byte that came while this one was leaving */
    }
    vTaskDelete(NULL);
}

/* A panel that stays full still answers: no allocation, and nothing of the line kept but how much of RESTART it matches. */
static void console_full(void)
{
    for (size_t index = 0; index < s_consoles; index++) {
        uint8_t *matched = &s_console[index].matched;
        for (uint8_t byte; s_console[index].read(&byte, 1) == 1;) {
            if (byte == '\n') {
                if (*matched == START_LOST - 1) {
                    panel_restart_now();
                }
                if (*matched) {
                    line_not_run();
                }
                *matched = 0;
            } else if (byte != '\r') {
                *matched = *matched < START_LOST && byte == RESTART[*matched] ? *matched + 1 : START_LOST;
            }
        }
    }
}

/* On the esp_timer task: no download, server or drawing holds it. */
static void console_start(void *unused)
{
    static uint8_t tries;
    (void) unused;
    if (s_console_task) {
        return;
    }
    console_line_t *lines = calloc(s_consoles, sizeof(*lines));
    if (!lines || xTaskCreate(setup_task, "panel_setup", CONSOLE_STACK, lines, 4, &s_console_task) != pdPASS) {
        free(lines);
        if (tries == CONSOLE_TRIES) {
            console_full();
        } else {
            tries++;
            esp_timer_start_once(s_console_wake, CONSOLE_RETRY_US);
        }
        return;
    }
    tries = 0;
    if (plug_stack_watch) {   /* weak: a host test links this file without the plug runtime */
        plug_stack_watch("setup", s_console_task, CONSOLE_STACK);
    }
}

void panel_setup_start(const panel_config_t *config)
{
    s_arrived = xSemaphoreCreateBinary();
    s_dispatch_lock = xSemaphoreCreateMutex();

    bool uart_console = true;
#ifdef SETUP_NATIVE_USB
    /* @req HW-131: the display's pins are not the console's; the pad goes to GPIO before any log line reaches it. */
    if (config && !config->unset_why && panel_uart0_pins_used(panel_lumip_owned(config), U0TXD_GPIO_NUM, U0RXD_GPIO_NUM)) {
        uart_console = false;
        esp_rom_gpio_pad_select_gpio(U0TXD_GPIO_NUM);
        esp_rom_gpio_pad_select_gpio(U0RXD_GPIO_NUM);
        esp_gpio_revoke((1ULL << U0TXD_GPIO_NUM) | (1ULL << U0RXD_GPIO_NUM));   /* the console's claim: the display's own is no conflict */
        ESP_LOGI(TAG, "the display uses GPIO %d/%d: no UART0 console, setup and log on the native USB", U0TXD_GPIO_NUM,
                 U0RXD_GPIO_NUM);
    }
#else
    (void) config;
#endif
    const esp_timer_create_args_t wake = {.callback = console_start, .name = "setup"};
    ESP_ERROR_CHECK(esp_timer_create(&wake, &s_console_wake));
    if (uart_console && uart_driver_install(SETUP_UART, 1024, 0, 0, NULL, 0) == ESP_OK) {
        s_console[s_consoles++] = (console_t) {.read = read_uart, .typed = &s_typed_u0};
        uart_set_select_notif_callback(SETUP_UART, wake_on_uart);
    } else if (uart_console) {
        ESP_LOGW(TAG, "console uart install failed");
    }
#ifdef SETUP_NATIVE_USB
    /* The default 256-byte ring drops the middle of a burst without a sound. @req HW-147 */
    usb_serial_jtag_driver_config_t usb = {.tx_buffer_size = 256, .rx_buffer_size = 2 * SETUP_LINE_MAX};
    if (usb_serial_jtag_is_driver_installed() || usb_serial_jtag_driver_install(&usb) == ESP_OK) {
        s_console[s_consoles++] = (console_t) {.read = read_usb, .typed = &s_typed_usj};
        usb_serial_jtag_set_select_notif_callback(wake_on_usb);
    } else {
        ESP_LOGW(TAG, "native USB input unavailable - setup lines must come over UART0");
    }
#endif
    if (s_consoles) {
        esp_timer_start_once(s_console_wake, 0);   /* what came before the callbacks were in place */
    }
}

#define UNSET_PERIOD_MS 5000

/* The reason is a literal: panel_config.c's unset_why. */
static void unset_report_task(void *why)
{
    for (;;) {
        emit("{\"t\":\"needcfg\",\"why\":\"%s\",\"note\":\"no board is known, so no pin is driven "
             "and Wi-Fi is off. Send one with 'setup ...' and it will restart into it.\"}", (const char *) why);
        vTaskDelay(pdMS_TO_TICKS(UNSET_PERIOD_MS));
    }
}

/* @req HW-1. For ever, by design: a timeout that started a board would drive pins nobody chose. */
void panel_setup_wait(const char *why)
{
    xTaskCreate(unset_report_task, "needcfg", 3072, (void *) why, 3, NULL);
    xSemaphoreTake(s_arrived, portMAX_DELAY);
}
