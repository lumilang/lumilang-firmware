/* @req HW-1
 *
 * Reading what the probe found out. The probe is the only thing here that
 * discovers a board, at the cost of a flash and somebody's attention, so its
 * result is kept in NVS, which survives an app flash: the probe writes it,
 * the page flashes this without touching NVS, and the panel boots knowing
 * itself.
 */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_partition.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "board_io_backlight_slot.h"
#include "board_io_out.h"
#include "board_io_part.h"
#include "wake_line.h"
#include "board_io_power.h"

#include <math.h>

#include "crc32_standard.h"
#include "panel.h"
#include "board_io.h"
#include "board_keys.h"
#include "knob.h"
#include "panel_charge.h"
#include "epd_variant.h"
#include "screen_confirm.h"
#include "power_sleep.h"

/* Mid-range for the rectangular boards here (167, 165, 133). Stated as a
 * constant so the number that gets used when nothing is known is one
 * place, and one place to argue with. */
#define PANEL_DPI_DEFAULT 150

static const char *TAG = "cfg";

#define NS "panelcfg"
#define PREV_NS "panelprev"

/* No board: every pin -1, nothing stored. */
static void blank(panel_config_t *c)
{
    memset(c, 0, sizeof(*c));
    for (int i = 0; i < 8; i++) {
        c->sig[i] = -1;
    }
    for (int i = 0; i < 16; i++) {
        c->data[i] = -1;
    }
    c->init_spi[0] = c->init_spi[1] = c->init_spi[2] = -1;
    c->touch_sda = c->touch_scl = c->touch_int = c->touch_rst = c->touch_cs = c->touch_miso = c->touch_sck = c->touch_mosi = -1;
    memset(c->keys, -1, sizeof c->keys);
    memset(c->touch_calibration, -1, sizeof c->touch_calibration);   /* @req HW-40 */
    memset(c->expander_bus, -1, sizeof c->expander_bus);
    memset(c->expander_pins, -1, sizeof c->expander_pins);
    memset(c->coprocessor_pins, -1, sizeof c->coprocessor_pins);   /* @req HW-88 */
    memset(c->light_sensor, -1, sizeof c->light_sensor);   /* @req DEV-69 */
    memset(c->knob, -1, sizeof c->knob);
    memset(c->coprocessor_uart, -1, sizeof c->coprocessor_uart);   /* @req DEV-70 */
    c->battery[0] = c->battery[2] = -1;   /* @req HW-132: no ADC pin, no enable pin; divider 0 and chemistry 0 (lipo) */
    c->madctl = -1;   /* @req HW-70 */
}

/* @req HW-1. No board is compiled in: a panel with nothing usable stored drives no pin. */
static void unset(panel_config_t *config, const char *why)
{
    blank(config);
    config->unset_why = why;
}

/* unset(), said on the console in the words needcfg carries; `got` back. */
static esp_err_t refuse(panel_config_t *config, const char *why, esp_err_t got)
{
    ESP_LOGW(TAG, "%s", why);
    unset(config, why);
    return got;
}

/* ------------------------------------------- one blob per configuration
 *
 * @req DEV-46. Each namespace holds one blob, `config`: a version byte, the records' length (2 bytes) and CRC-32 (4),
 * little-endian, then a record per key: a byte of name length << 4 | kind, the name, the value (kinds 0-4 an i32 in
 * that many bytes, sign-extended; RECORD_BYTE a u8; RECORD_TEXT a length byte and the text). Names and types are the
 * per-key layout's, which the probe, the page and older images write; config_source_t reads either. */
#define BLOB_KEY     "config"
#define BLOB_VERSION 1
#define BLOB_HEADER  7
#define STRIKE_KEY   "epdstrike"   /* a counter written on every e-paper strike: never in the blob */

enum { RECORD_BYTE = 5, RECORD_TEXT = 6, RECORD_INTEGERS = 0x1F };

typedef struct {
    nvs_handle_t   handle;
    uint8_t       *blob;         /* as read, header included */
    const uint8_t *records;      /* once checked; NULL: the keys are read one by one through handle */
    size_t         length;
    esp_err_t      blob_state;   /* ESP_OK, ESP_ERR_NOT_FOUND for none, or why it cannot be read */
} config_source_t;

typedef struct {
    uint8_t *bytes;
    size_t   length, capacity;
    bool     failed;             /* out of memory, or a name or text too long for its record */
} config_sink_t;

#define SINK_EMPTY {.length = BLOB_HEADER}

static uint32_t crc32_of(const uint8_t *bytes, size_t size)
{
    return crc32_standard(bytes, size);
}

static uint32_t little_endian(const uint8_t *bytes, int count)
{
    uint32_t value = 0;
    for (int at = count - 1; at >= 0; at--) {
        value = value << 8 | bytes[at];
    }
    return value;
}

/* A record's size, or 0 for one that is malformed or runs past `remaining` (at least 1). */
static size_t record_size(const uint8_t *record, size_t remaining)
{
    size_t name_length = record[0] >> 4, kind = record[0] & 0x0F, head = 1 + name_length;
    if (name_length == 0 || kind > RECORD_TEXT || head + (kind == RECORD_TEXT) > remaining) {
        return 0;
    }
    size_t size = head + (kind == RECORD_TEXT ? 1u + record[head] : kind == RECORD_BYTE ? 1 : kind);
    return size <= remaining ? size : 0;
}

/* ESP_OK for a blob of this version, whole and with its CRC; anything else is never read. */
static esp_err_t blob_check(const uint8_t *blob, size_t size)
{
    if (size >= 1 && blob[0] != BLOB_VERSION) {
        return ESP_ERR_INVALID_VERSION;
    }
    if (size < BLOB_HEADER || little_endian(blob + 1, 2) != size - BLOB_HEADER) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (crc32_of(blob + BLOB_HEADER, size - BLOB_HEADER) != little_endian(blob + 3, 4)) {
        return ESP_ERR_INVALID_CRC;
    }
    for (size_t at = BLOB_HEADER, step = 1; at < size; at += step) {
        step = record_size(blob + at, size - at);
        if (step == 0) {
            return ESP_ERR_INVALID_SIZE;
        }
    }
    return ESP_OK;
}

/* A blob that is there and cannot be read, or a read that met one: never ESP_OK, none or no id. */
static bool unreadable_blob(esp_err_t got)
{
    return got != ESP_OK && got != ESP_ERR_NOT_FOUND && got != ESP_ERR_INVALID_STATE;
}

static esp_err_t blob_load(config_source_t *source)
{
    size_t size = 0;
    if (nvs_get_blob(source->handle, BLOB_KEY, NULL, &size) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    source->blob = malloc(size ? size : 1);
    if (!source->blob) {
        return ESP_ERR_NO_MEM;
    }
    if (nvs_get_blob(source->handle, BLOB_KEY, source->blob, &size) != ESP_OK) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t state = blob_check(source->blob, size);
    if (state == ESP_OK) {
        source->records = source->blob + BLOB_HEADER;
        source->length = size - BLOB_HEADER;
    }
    return state;
}

/* ESP_ERR_NOT_FOUND for a namespace never written; otherwise source_close() it. */
static esp_err_t source_open(const char *ns, config_source_t *source)
{
    memset(source, 0, sizeof(*source));
    if (nvs_open(ns, NVS_READONLY, &source->handle) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    source->blob_state = blob_load(source);
    return ESP_OK;
}

static void source_close(config_source_t *source)
{
    free(source->blob);
    nvs_close(source->handle);
}

static bool record_named(const uint8_t *record, const char *key)
{
    size_t name_length = record[0] >> 4;
    return key && strlen(key) == name_length && !memcmp(record + 1, key, name_length);
}

/* The value of record `key` when its kind is one of `kinds` (a bit each), its kind in `kind`; else NULL. */
static const uint8_t *record_value(const config_source_t *source, const char *key, unsigned kinds, int *kind)
{
    for (size_t at = 0; at < source->length; at += record_size(source->records + at, source->length - at)) {
        const uint8_t *record = source->records + at;
        if (record_named(record, key)) {
            *kind = record[0] & 0x0F;
            return kinds >> *kind & 1 ? record + 1 + (record[0] >> 4) : NULL;
        }
    }
    return NULL;
}

static int32_t signed_of(const uint8_t *bytes, int count)
{
    uint32_t value = little_endian(bytes, count);
    if (count > 0 && count < 4 && bytes[count - 1] & 0x80) {
        value |= UINT32_MAX << (8 * count);
    }
    return (int32_t) value;
}

static esp_err_t read_integer(const config_source_t *source, const char *key, int *out, int fallback)
{
    int32_t number = 0;
    int kind = 0;
    esp_err_t got = ESP_ERR_NVS_NOT_FOUND;
    if (source->records) {
        const uint8_t *value = record_value(source, key, RECORD_INTEGERS, &kind);
        got = value ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
        number = value ? signed_of(value, kind) : 0;
    } else {
        got = nvs_get_i32(source->handle, key, &number);
    }
    *out = got == ESP_OK ? (int) number : fallback;
    return got == ESP_OK ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}

/* `count` ints as `prefix`0, `prefix`1, ..., the layout record_list() writes; an absent odd item reads `odd`. */
static void read_list(const config_source_t *source, const char *prefix, int *items, int count, int fallback, int odd)
{
    for (int item = 0; item < count; item++) {
        char key[NVS_KEY_NAME_MAX_SIZE];
        snprintf(key, sizeof(key), "%s%d", prefix, item);
        read_integer(source, key, &items[item], item % 2 ? odd : fallback);
    }
}

/* A text, or "" (and false) when it is absent or does not fit `size`. */
static bool read_text(const config_source_t *source, const char *key, char *out, size_t size)
{
    int kind;
    bool got;
    if (source->records) {
        const uint8_t *value = record_value(source, key, 1u << RECORD_TEXT, &kind);
        got = value && value[0] < size;
        if (got) {
            memcpy(out, value + 1, value[0]);
            out[value[0]] = '\0';
        }
    } else {
        got = nvs_get_str(source->handle, key, out, &size) == ESP_OK;
    }
    if (!got) {
        out[0] = '\0';
    }
    return got;
}

/* Whether `key` holds a text, of any length. */
static bool text_stored(const config_source_t *source, const char *key)
{
    int kind;
    size_t size = 0;
    return source->records ? record_value(source, key, 1u << RECORD_TEXT, &kind) != NULL
                           : nvs_get_str(source->handle, key, NULL, &size) == ESP_OK;
}

static bool read_flag(const config_source_t *source, const char *key)
{
    int kind;
    uint8_t flag = 0;
    if (source->records) {
        const uint8_t *value = record_value(source, key, 1u << RECORD_BYTE, &kind);
        return value && value[0];
    }
    return nvs_get_u8(source->handle, key, &flag) == ESP_OK && flag;
}

static void record_append(config_sink_t *sink, const void *bytes, size_t size)
{
    if (sink->failed || sink->length + size > BLOB_HEADER + UINT16_MAX) {
        sink->failed = true;
        return;
    }
    if (sink->length + size > sink->capacity) {
        size_t capacity = sink->length + size + 512;
        uint8_t *grown = realloc(sink->bytes, capacity);
        if (!grown) {
            sink->failed = true;
            return;
        }
        sink->bytes = grown;
        sink->capacity = capacity;
    }
    memcpy(sink->bytes + sink->length, bytes, size);
    sink->length += size;
}

static void record_put(config_sink_t *sink, const char *key, int kind, const void *value, size_t size)
{
    size_t name_length = strlen(key);
    uint8_t tag = (uint8_t) (name_length << 4 | (size_t) kind);
    if (name_length == 0 || name_length >= NVS_KEY_NAME_MAX_SIZE) {
        sink->failed = true;
        return;
    }
    record_append(sink, &tag, 1);
    record_append(sink, key, name_length);
    record_append(sink, value, size);
}

/* In as few bytes as sign-extend back to it: 0 in none, -1 in one. */
static void record_integer(config_sink_t *sink, const char *key, int number)
{
    uint8_t bytes[4];
    int count = number == 0 ? 0 : number >= INT8_MIN && number <= INT8_MAX ? 1
              : number >= INT16_MIN && number <= INT16_MAX ? 2 : number >= -0x800000 && number <= 0x7FFFFF ? 3 : 4;
    for (int at = 0; at < count; at++) {
        bytes[at] = (uint8_t) ((uint32_t) number >> (8 * at));
    }
    record_put(sink, key, count, bytes, (size_t) count);
}

static void record_text(config_sink_t *sink, const char *key, const char *text)
{
    size_t length = strlen(text);
    uint8_t length_byte = (uint8_t) length;
    sink->failed |= length > UINT8_MAX;
    record_put(sink, key, RECORD_TEXT, &length_byte, 1);
    record_append(sink, text, length);
}

/* One per-key entry as its record; false for a type or a text a record cannot carry. */
static bool copy_key(nvs_handle_t handle, const nvs_entry_info_t *info, config_sink_t *sink)
{
    int32_t number;
    uint8_t byte;
    char text[256];
    size_t size = sizeof(text);
    if (info->type == NVS_TYPE_I32 && nvs_get_i32(handle, info->key, &number) == ESP_OK) {
        record_integer(sink, info->key, number);
    } else if (info->type == NVS_TYPE_U8 && nvs_get_u8(handle, info->key, &byte) == ESP_OK) {
        record_put(sink, info->key, RECORD_BYTE, &byte, 1);
    } else if (info->type == NVS_TYPE_STR && nvs_get_str(handle, info->key, text, &size) == ESP_OK) {
        record_text(sink, info->key, text);
    } else {
        return false;
    }
    return !sink->failed;
}

static bool kept_apart(const char *key)
{
    return !strcmp(key, BLOB_KEY) || !strcmp(key, STRIKE_KEY);
}

/* The configuration as stored, either layout, into `sink`, without `skip`: an absent key stays absent. */
static bool copy_stored(const config_source_t *source, const char *skip, config_sink_t *sink)
{
    for (size_t at = 0, size = 0; source->records && at < source->length; at += size) {
        size = record_size(source->records + at, source->length - at);
        if (!record_named(source->records + at, skip)) {
            record_append(sink, source->records + at, size);
        }
    }
    if (source->records) {
        return !sink->failed;
    }
    nvs_iterator_t cursor = NULL;
    esp_err_t found = nvs_entry_find_in_handle(source->handle, NVS_TYPE_ANY, &cursor);
    bool whole = true;
    for (; found == ESP_OK && whole; found = whole ? nvs_entry_next(&cursor) : found) {
        nvs_entry_info_t info;
        nvs_entry_info(cursor, &info);
        whole = kept_apart(info.key) || (skip && !strcmp(info.key, skip)) || copy_key(source->handle, &info, sink);
    }
    nvs_release_iterator(cursor);
    return whole && found == ESP_ERR_NVS_NOT_FOUND;
}

/* Sealed, written and read back: ESP_OK only when every byte came back. */
static esp_err_t blob_write(nvs_handle_t handle, config_sink_t *sink)
{
    if (sink->failed || !sink->bytes) {
        return ESP_ERR_NO_MEM;
    }
    size_t length = sink->length - BLOB_HEADER, size = sink->length;
    uint32_t crc = crc32_of(sink->bytes + BLOB_HEADER, length);
    uint8_t header[BLOB_HEADER] = {BLOB_VERSION, (uint8_t) length, (uint8_t) (length >> 8), (uint8_t) crc,
                                   (uint8_t) (crc >> 8), (uint8_t) (crc >> 16), (uint8_t) (crc >> 24)};
    memcpy(sink->bytes, header, BLOB_HEADER);
    esp_err_t result = nvs_set_blob(handle, BLOB_KEY, sink->bytes, sink->length);
    if (result == ESP_OK) {
        result = nvs_commit(handle);
    }
    uint8_t *back = result == ESP_OK ? malloc(sink->length) : NULL;
    if (result == ESP_OK) {
        result = back ? nvs_get_blob(handle, BLOB_KEY, back, &size) : ESP_ERR_NO_MEM;
    }
    if (result == ESP_OK && (size != sink->length || memcmp(back, sink->bytes, size))) {
        result = ESP_ERR_INVALID_CRC;
    }
    free(back);
    return result;
}

/* Every key but the blob and `keep`, "id" first; inlined, its names overflowed the 6 KB setup task under the blob write. */
static __attribute__((noinline)) esp_err_t drop_per_key(nvs_handle_t handle, const char *keep)
{
    esp_err_t result = nvs_erase_key(handle, "id");
    for (int erased = 1; (result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND) && erased > 0;) {
        char names[8][NVS_KEY_NAME_MAX_SIZE];
        int count = 0;
        nvs_iterator_t cursor = NULL;
        esp_err_t found = nvs_entry_find_in_handle(handle, NVS_TYPE_ANY, &cursor);
        for (; found == ESP_OK && count < 8; found = nvs_entry_next(&cursor)) {
            nvs_entry_info_t info;
            nvs_entry_info(cursor, &info);
            if (strcmp(info.key, BLOB_KEY) && !(keep && !strcmp(info.key, keep))) {
                strlcpy(names[count++], info.key, sizeof(names[0]));
            }
        }
        nvs_release_iterator(cursor);
        result = found == ESP_OK || found == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : found;
        for (erased = 0; erased < count && result == ESP_OK; erased++) {
            result = nvs_erase_key(handle, names[erased]);
        }
    }
    return result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND ? nvs_commit(handle) : result;
}

/* `sink` (NULL: nothing) as the namespace's blob; its keys but `keep` go once this image is confirmed. */
static esp_err_t write_namespace(const char *ns, config_sink_t *sink, const char *keep)
{
    nvs_handle_t handle;
    esp_err_t result = nvs_open(ns, NVS_READWRITE, &handle);
    if (result != ESP_OK) {
        return result;
    }
    result = sink ? blob_write(handle, sink) : ESP_OK;
    if (result == ESP_OK && !keep) {
        nvs_erase_key(handle, STRIKE_KEY);   /* a new configuration counts its e-paper strikes again */
    }
    if (result == ESP_OK && !panel_ota_unconfirmed()) {
        result = drop_per_key(handle, keep);
    }
    nvs_close(handle);
    return result;
}

/* @req DEV-46. A namespace still stored key by key is copied into its blob; the keys go once the blob read back equal
 * and this image is confirmed, so a rollback before that still finds them. */
static void settle_ns(const char *ns)
{
    config_source_t source;
    if (power_flash_blocked() || source_open(ns, &source) != ESP_OK) {
        return;
    }
    size_t id_size = 0;
    bool readable = source.blob_state == ESP_OK;
    bool per_key = nvs_get_str(source.handle, "id", NULL, &id_size) == ESP_OK;
    config_sink_t sink = SINK_EMPTY;
    bool copied = !readable && per_key && copy_stored(&source, NULL, &sink);
    source_close(&source);
    esp_err_t result = readable ? write_namespace(ns, NULL, STRIKE_KEY)
                  : copied   ? write_namespace(ns, &sink, STRIKE_KEY)
                  : per_key  ? ESP_ERR_NOT_SUPPORTED : ESP_OK;
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "%s: its keys did not all move into the blob, and stay", ns);
    } else if (copied) {
        ESP_LOGI(TAG, "%s: its keys are one blob of %u bytes now", ns, (unsigned) sink.length);
    }
    free(sink.bytes);
}

void panel_config_settle(void)
{
    settle_ns(NS);
    settle_ns(PREV_NS);
}

int panel_backlight_slot(panel_bus_t bus)
{
    switch (bus) {
    case PANEL_BUS_SPI: return BOARD_IO_BACKLIGHT_SLOT_SPI;
    case PANEL_BUS_RGB: return BOARD_IO_BACKLIGHT_SLOT_RGB;
    case PANEL_BUS_DSI: return BOARD_IO_BACKLIGHT_SLOT_DSI;
    case PANEL_BUS_QSPI: return BOARD_IO_BACKLIGHT_SLOT_QSPI;
    default:            return BOARD_IO_BACKLIGHT_SLOT_I80;
    }
}

int panel_busy_slot(panel_bus_t bus)
{
    return bus == PANEL_BUS_SPI ? 7 : -1;
}

/* A bus with no controller holding the frame: the host restates it every frame. */
static bool bus_scans(panel_bus_t b)
{
    return b == PANEL_BUS_RGB || b == PANEL_BUS_DSI;
}

/* @req HW-42. The board file's keys for `id`; false, keys untouched, for a board that declares none. */
static bool board_keys_of(const char *id, int keys[6])
{
    for (const board_keys_t *row = BOARD_KEYS; row->board; row++) {
        if (!strcmp(row->board, id)) {
            memcpy(keys, row->keys, sizeof row->keys);
            return true;
        }
    }
    return false;
}

/* @req HW-42. The board file's knob where the keys are the file's too: keys a person moved may be on its pins. */
static void board_knob_of(panel_config_t *config)
{
    int keys[6];
    for (const board_knob_t *row = BOARD_KNOBS; row->board; row++) {
        if (!strcmp(row->board, config->id) && board_keys_of(row->board, keys) && !memcmp(config->keys, keys, sizeof keys)) {
            memcpy(config->knob, row->knob, sizeof row->knob);
        }
    }
}

const char *panel_config_board_parts(const char *id)
{
    for (const board_parts_t *row = BOARD_PARTS; row->board; row++) {
        if (!strcmp(row->board, id)) {
            return row->parts;
        }
    }
    return "";
}

static bool number_stored(const config_source_t *source, const char *key)
{
    int first;
    return read_integer(source, key, &first, -1) == ESP_OK;
}

/* @req HW-42. Where the keys came from: NVS, else read_fields()'s board file, else none at all. */
static const char *key_source(const panel_config_t *config)
{
    config_source_t source;
    bool stored = false;
    if (config->from_nvs && source_open(NS, &source) == ESP_OK) {
        stored = number_stored(&source, "k0");
        source_close(&source);
    }
    return stored ? "stored" : config->keys[0] >= 0 ? "from the board file (none stored)" : "none stored";
}

static void report_keys(const panel_config_t *config)
{
    const int *keys = config->keys;
    ESP_LOGI(TAG, "  keys %d,%d,%d,%d,%d,%d, %s", keys[0], keys[1], keys[2], keys[3], keys[4], keys[5],
             key_source(config));
    if (config->from_nvs && keys[0] < 0 && config->touch_sda < 0 && config->touch_cs < 0) {
        ESP_LOGW(TAG, "  no keys and no touch: nothing on this board can be pressed - send a setup line with keys=");
    }
}

#define MEMBER_SIZE(m) sizeof(((panel_config_t *) 0)->m)

_Static_assert(MEMBER_SIZE(expander_pins) == BOARD_IO_EXPANDER_ROLE_COUNT * sizeof(int) &&
               BOARD_IO_EXPANDER_ROLE_COUNT == 7, "an expander pin per board_io role, seven as FIELDS stores them");
_Static_assert(MEMBER_SIZE(expander_holds) == BOARD_IO_HOLD_TEXT, "exhold's text, as board_io sizes it");
_Static_assert(MEMBER_SIZE(charge_holds) == BOARD_IO_HOLD_TEXT, "chg's text, as board_io sizes it");   /* @req HW-186 */
_Static_assert(MEMBER_SIZE(power_enable) == BOARD_IO_POWER_TEXT, "pwr's text, as board_io sizes it");
_Static_assert(MEMBER_SIZE(outputs) == BOARD_IO_OUT_TEXT, "out's text, as board_io sizes it");
_Static_assert(MEMBER_SIZE(wake) == WAKE_LINE_MAX + 1, "wake's text, as wake_line.h sizes it");
_Static_assert(MEMBER_SIZE(parts) == BOARD_IO_PART_TEXT, "part's text, as board_io sizes it");
_Static_assert(MEMBER_SIZE(battery_sense) == BOARD_IO_SENSE_TEXT, "bsense's text, as board_io sizes it");   /* @req HW-183 */
_Static_assert(sizeof(panel_bus_t) == sizeof(int) && BOARD_IO_EXPANDER_LOW_DEFAULT <= INT8_MAX, "FIELDS' number rows and FALLBACK");

/* ------------------------------------------- the stored fields, one row each
 *
 * @req DEV-46. Read and written from this one table, in a blob's record order. The names are the contract with the
 * page (tools/nvsimage.js), which still writes them key by key into an NVS a merged flash blanked, and with older
 * images: renaming one reads back a default, a pin map missing one wire. Absent reads back as `fallback`. */
enum { FIELD_NUMBER, FIELD_FLAG, FIELD_TEXT, FIELD_VARIANT, FIELD_LIST };   /* VARIANT: a text stored only with `epdopt` */
/* What an absent key reads as: 0, -1 (none), i80, the expander's default lows, rot as mounted, bat0..3 -1, 0, -1, 0. */
enum { ABSENT_0, ABSENT_NONE, ABSENT_I80, ABSENT_LOW, ABSENT_MOUNT, ABSENT_BAT };
static const int8_t FALLBACK[] = {0, -1, PANEL_BUS_I80, BOARD_IO_EXPANDER_LOW_DEFAULT, 0, -1};

typedef struct {
    const char *name;       /* a list's items are name0, name1, ... */
    uint16_t    offset;
    uint8_t     size;       /* a text's buffer, a list's count */
    uint8_t     kind : 4, fallback : 4;
} field_t;

#define ROW_NUMBER(n, m, f)  {n, offsetof(panel_config_t, m), 1, FIELD_NUMBER, ABSENT_##f}
#define ROW_FLAG(n, m)       {n, offsetof(panel_config_t, m), 1, FIELD_FLAG, ABSENT_0}
#define ROW_TEXT(n, m)       {n, offsetof(panel_config_t, m), MEMBER_SIZE(m), FIELD_TEXT, ABSENT_0}
#define ROW_VARIANT(n, m)    {n, offsetof(panel_config_t, m), MEMBER_SIZE(m), FIELD_VARIANT, ABSENT_0}
#define ROW_LIST(n, m, f)    {n, offsetof(panel_config_t, m), MEMBER_SIZE(m) / sizeof(int), FIELD_LIST, ABSENT_##f}

static const field_t FIELDS[] = {
    ROW_TEXT("id", id), ROW_TEXT("ctrl", controller), ROW_NUMBER("bus", bus, I80),
    ROW_NUMBER("w", width, 0), ROW_NUMBER("h", height, 0), ROW_NUMBER("dw", data_width, 0),
    ROW_LIST("s", sig, NONE), ROW_LIST("d", data, NONE),
    ROW_FLAG("bl_low", backlight_active_low), ROW_FLAG("swap_xy", swap_xy), ROW_FLAG("mirror_x", mirror_x),
    ROW_FLAG("mirror_y", mirror_y), ROW_FLAG("bgr", bgr), ROW_FLAG("swap_bytes", swap_bytes), ROW_FLAG("invert", invert),
    /* @req HW-70. Absent: mounted unturned, shown as mounted, path auto, no raw MADCTL. rot after rotm: MOUNT reads it. */
    ROW_NUMBER("rotm", rotation_mount, 0), ROW_NUMBER("rot", rotation, MOUNT), ROW_TEXT("rotby", rotate_by),
    ROW_NUMBER("madctl", madctl, NONE),
    ROW_NUMBER("tsda", touch_sda, NONE), ROW_NUMBER("tscl", touch_scl, NONE), ROW_NUMBER("trst", touch_rst, NONE),
    ROW_NUMBER("tirq", touch_int, NONE), ROW_NUMBER("tadr", touch_addr, 0), ROW_NUMBER("thz", touch_clock_hz, 0),   /* @req HW-64 */
    ROW_NUMBER("tcs", touch_cs, NONE), ROW_NUMBER("tmiso", touch_miso, NONE), ROW_LIST("tcal", touch_calibration, NONE),  /* @req HW-40 */
    ROW_NUMBER("tsck", touch_sck, NONE), ROW_NUMBER("tmosi", touch_mosi, NONE),
    /* @req HW-11. Absent in an older configuration: a board with no stated physics, which panel_dpi() and
     * panel_shape() say out loud. */
    ROW_NUMBER("wmm", width_mm, 0), ROW_NUMBER("hmm", height_mm, 0), ROW_NUMBER("dmm", diagonal_mm, 0),
    ROW_NUMBER("pxa", pixel_aspect, 0), ROW_NUMBER("blhz", backlight_pwm_hz, 0),             /* @req HW-95 @req HW-180 */
    ROW_TEXT("pxby", pixel_by), ROW_TEXT("dsicopy", dsi_copy), ROW_TEXT("shape", shape),  /* @req HW-93 */
    ROW_TEXT("tctrl", touch_controller),
    ROW_VARIANT("epd", epd), ROW_VARIANT("epdopt", epd_opt),                            /* @req HW-46 */
    ROW_NUMBER("rpclk", rgb.pclk_hz, 0), ROW_NUMBER("rhpw", rgb.hpw, 0), ROW_NUMBER("rhbp", rgb.hbp, 0), ROW_NUMBER("rhfp", rgb.hfp, 0),
    ROW_NUMBER("rvpw", rgb.vpw, 0), ROW_NUMBER("rvbp", rgb.vbp, 0), ROW_NUMBER("rvfp", rgb.vfp, 0),
    ROW_FLAG("rhsl", rgb.hsync_idle_low), ROW_FLAG("rvsl", rgb.vsync_idle_low), ROW_FLAG("rdeh", rgb.de_idle_high),
    ROW_FLAG("rpn", rgb.pclk_neg),
    ROW_NUMBER("dln", dsi_lanes, 0), ROW_NUMBER("dmbps", dsi_lane_mbps, 0), ROW_NUMBER("dldo", dsi_ldo_chan, 0),
    ROW_NUMBER("dldomv", dsi_ldo_mv, 0),
    ROW_NUMBER("ics", init_spi[0], NONE), ROW_NUMBER("isck", init_spi[1], NONE), ROW_NUMBER("isda", init_spi[2], NONE),   /* @req HW-31 */
    ROW_LIST("k", keys, NONE),                                                          /* @req HW-33 @req HW-42 */
    ROW_FLAG("rrst", rgb.restart_vsync), ROW_NUMBER("rbb", rgb.bb_lines, 0),
    ROW_NUMBER("gapx", gap_x, 0), ROW_NUMBER("gapy", gap_y, 0),                               /* @req HW-4 */
    /* @req HW-67. An older configuration has none: no expander, x4..x6 none, no pull-up release, no holds. */
    ROW_TEXT("exp", expander), ROW_NUMBER("expa", expander_address, 0),
    ROW_NUMBER("exsda", expander_bus[0], NONE), ROW_NUMBER("exscl", expander_bus[1], NONE), ROW_LIST("x", expander_pins, NONE),
    ROW_NUMBER("exlow", expander_low, LOW), ROW_NUMBER("exup", expander_pull_up, 0),
    ROW_TEXT("exhold", expander_holds),
    ROW_TEXT("chg", charge_holds),                                                    /* @req HW-186 */
    ROW_LIST("sdio", coprocessor_pins, NONE), ROW_LIST("bat", battery, BAT),   /* @req HW-88 @req HW-132 */
    /* @req HW-83 @req HW-172 @req HW-173 */
    ROW_TEXT("pwr", power_enable), ROW_TEXT("out", outputs), ROW_TEXT("wake", wake), ROW_TEXT("part", parts),
    ROW_TEXT("bsense", battery_sense),                                                /* @req HW-183 */
    ROW_LIST("lt", light_sensor, NONE),                                               /* @req DEV-69 */
    ROW_LIST("colink", coprocessor_uart, NONE),                                       /* @req DEV-70 */
    ROW_LIST("kn", knob, NONE),                                                       /* @req HW-42 */
    ROW_TEXT("src", src),                                                             /* @req DEV-28 */
    ROW_FLAG("tswap_xy", touch_swap_axes), ROW_FLAG("tmirror_x", touch_mirror_x), ROW_FLAG("tmirror_y", touch_mirror_y),   /* @req HW-191 */
};
#define FIELD_COUNT (sizeof(FIELDS) / sizeof(*FIELDS))

/* A stored text that does not parse is dropped whole and said; true when it stays. */
static bool text_parses(char *text, int parsed, const char *key, const char *form, const char *otherwise)
{
    if (parsed < 0) {
        ESP_LOGW(TAG, "stored %s is not %s - %s", key, form, otherwise);
        text[0] = '\0';
    }
    return parsed >= 0;
}

/* @req HW-67 @req HW-83 @req HW-172 @req HW-173. Absent is none. Inlined, a block per parse: on the 6 KB setup task
 * their buffers share one slot with read_ns's frame. */
static inline __attribute__((always_inline)) void check_texts(panel_config_t *out)
{
    {
        board_io_expander_hold_t holds[BOARD_IO_HOLD_MAX];
        text_parses(out->expander_holds, board_io_expander_holds_parse(out->expander_holds, holds), "exhold", "0xAA:P:L,...",
                    "no expander hold is driven");
    }
    {
        board_io_expander_hold_t holds[BOARD_IO_HOLD_MAX];
        text_parses(out->charge_holds, panel_config_charge_holds(out, holds), "chg", "0xAA:P:L,... of the board's charger switches",
                    "no charger switch is driven");
    }
    {
        int pins[BOARD_IO_POWER_MAX], levels[BOARD_IO_POWER_MAX];
        out->power_refused = !text_parses(out->power_enable, board_io_power_parse(out->power_enable, pins, levels), "pwr",
                                          "G:L,...", "no power enable is driven");
    }
    {
        board_io_out_t outputs[BOARD_IO_OUT_MAX];
        text_parses(out->outputs, board_io_out_parse(out->outputs, outputs), "out", "kind:pins:level[:boot],...",
                    "no output is driven");
    }
    {
        char names[WAKE_SOURCE_MAX][WAKE_LINE_NAME];
        wake_source_config_t sources[WAKE_SOURCE_MAX];
        text_parses(out->wake, wake_line_parse(out->wake, names, sources), "wake", "id.class.pin.level.pull.modes.action,...",
                    "the keys wake deep sleep");
    }
    board_io_part_t parts[BOARD_IO_PART_MAX];
    text_parses(out->parts, board_io_part_parse(out->parts, parts), "part", "chip:bus:address:interrupt:values",
                "no part is read");
}

/* One configuration from either layout: ESP_ERR_INVALID_STATE when it has no id. No checks. Inlined, as check_texts(). */
static inline __attribute__((always_inline)) esp_err_t read_fields(const config_source_t *source, panel_config_t *out)
{
    if (!read_text(source, "id", out->id, sizeof(out->id))) {   /* FIELDS[0]: no id, no configuration */
        return ESP_ERR_INVALID_STATE;
    }
    for (const field_t *field = FIELDS + 1; field < FIELDS + FIELD_COUNT; field++) {
        void *at = (char *) out + field->offset;
        int fallback = field->fallback == ABSENT_MOUNT ? out->rotation_mount : FALLBACK[field->fallback];
        if (field->kind == FIELD_NUMBER) {
            read_integer(source, field->name, at, fallback);
        } else if (field->kind == FIELD_FLAG) {
            *(bool *) at = read_flag(source, field->name);
        } else if (field->kind == FIELD_LIST) {
            read_list(source, field->name, at, field->size, fallback, field->fallback == ABSENT_BAT ? 0 : fallback);
        } else {
            read_text(source, field->name, at, field->size);
        }
    }
    /* @req HW-42. With no k0 (set up before the setup line carried keys) the board file's: an update never writes NVS. */
    if (!number_stored(source, "k0")) {
        memset(out->keys, -1, sizeof out->keys);
        board_keys_of(out->id, out->keys);
    }
    if (BOARD_KNOB && !number_stored(source, "kn0")) board_knob_of(out);   /* a knob alike: one set up before the line carried it */
    /* @req HW-172 @req PWR-8. With no `part` (set up before the line carried it) the board file's, as the keys. */
    if (!text_stored(source, "part")) {
        strlcpy(out->parts, panel_config_board_parts(out->id), sizeof out->parts);
    }
    check_texts(out);
    out->from_nvs = true;
    return ESP_OK;
}

/* One namespace's configuration, as stored: ESP_ERR_NOT_FOUND for none, ESP_ERR_INVALID_STATE for one with no id,
 * and the blob's own error for a blob that cannot be read with no keys under it. No checks. */
static esp_err_t read_ns(const char *ns, panel_config_t *out)
{
    config_source_t source;
    memset(out, 0, sizeof(*out));
    if (source_open(ns, &source) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t got = read_fields(&source, out);
    if (got != ESP_OK && unreadable_blob(source.blob_state)) {
        got = source.blob_state;
    }
    source_close(&source);
    return got;
}

static const char *blob_problem(esp_err_t got)
{
    return got == ESP_ERR_INVALID_VERSION ? "of a format this image does not know"
         : got == ESP_ERR_INVALID_CRC     ? "corrupt (CRC)" : "unreadable";
}

/* @req DEV-21 begin */
/* An erase loses every setting: it is remembered under ERASED_NS until a broker connection reported it. */
#define ERASED_NS   "nvserased"
#define ERASED_KEY  "why"
#define CARRIED_KEY "kept"

static esp_err_t s_nvs_error;    /* ESP_OK, or why NVS did not start this boot */
static esp_err_t s_erased_why;   /* ESP_OK, or the answer an unreported erase was for */
static bool      s_erase_kept;   /* that erase wrote Wi-Fi and identity back */

/* What an erase must not take: the way back onto the network and the broker id. */
static const char *const CARRIED_SPACES[] = {"wifi", "ident"};

typedef struct carried {
    struct carried *next;
    char            space[NVS_NS_NAME_MAX_SIZE], key[NVS_KEY_NAME_MAX_SIZE];
    nvs_type_t      type;
    size_t          length;
    uint8_t         bytes[];
} carried_t;

static bool nvs_recoverable(esp_err_t answer)
{
    return answer == ESP_ERR_NVS_NO_FREE_PAGES || answer == ESP_ERR_NVS_NEW_VERSION_FOUND;
}

static void carried_free(carried_t *list)
{
    while (list) {
        carried_t *next = list->next;
        memset(list->bytes, 0, list->length);   /* ident's private key is among them */
        free(list);
        list = next;
    }
}

/* One string or blob onto the list; false for anything else, or a read that failed. */
static bool carry_entry(nvs_handle_t handle, const char *space, const nvs_entry_info_t *info, carried_t **list)
{
    bool text = info->type == NVS_TYPE_STR;
    size_t length = 0;
    if (!text && info->type != NVS_TYPE_BLOB) {
        return false;
    }
    esp_err_t got = text ? nvs_get_str(handle, info->key, NULL, &length) : nvs_get_blob(handle, info->key, NULL, &length);
    carried_t *item = got == ESP_OK ? calloc(1, sizeof(*item) + length) : NULL;
    if (!item) {
        return false;
    }
    item->length = length;
    got = text ? nvs_get_str(handle, info->key, (char *) item->bytes, &length) : nvs_get_blob(handle, info->key, item->bytes, &length);
    if (got != ESP_OK || length != item->length) {
        carried_free(item);
        return false;
    }
    snprintf(item->space, sizeof(item->space), "%s", space);
    snprintf(item->key, sizeof(item->key), "%s", info->key);
    item->type = info->type;
    item->next = *list;
    *list = item;
    return true;
}

/* Read-only, so it mounts where a read-write start found no free page; *whole is false where anything stayed unread. */
static carried_t *carry_out(bool *whole)
{
    carried_t *list = NULL;
    const esp_partition_t *found = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, NVS_DEFAULT_PART_NAME);
    esp_partition_t read_only = found ? *found : (esp_partition_t) {0};
    read_only.readonly = true;
    *whole = found && nvs_flash_init_partition_ptr(&read_only) == ESP_OK;
    if (!*whole) {
        return NULL;
    }
    for (size_t space_index = 0; space_index < sizeof(CARRIED_SPACES) / sizeof(*CARRIED_SPACES); space_index++) {
        nvs_handle_t handle;
        esp_err_t opened = nvs_open_from_partition(NVS_DEFAULT_PART_NAME, CARRIED_SPACES[space_index], NVS_READONLY, &handle);
        *whole = *whole && (opened == ESP_OK || opened == ESP_ERR_NVS_NOT_FOUND);
        nvs_iterator_t cursor = NULL;
        for (esp_err_t next = opened == ESP_OK ? nvs_entry_find_in_handle(handle, NVS_TYPE_ANY, &cursor) : opened; next == ESP_OK;
             next = nvs_entry_next(&cursor)) {
            nvs_entry_info_t info;
            *whole = nvs_entry_info(cursor, &info) == ESP_OK && carry_entry(handle, CARRIED_SPACES[space_index], &info, &list) && *whole;
        }
        nvs_release_iterator(cursor);
        if (opened == ESP_OK) {
            nvs_close(handle);
        }
    }
    nvs_flash_deinit_partition(NVS_DEFAULT_PART_NAME);
    return list;
}

static bool carry_in(const carried_t *list)
{
    bool whole = true;
    for (const carried_t *item = list; item; item = item->next) {
        nvs_handle_t handle;
        esp_err_t put = nvs_open(item->space, NVS_READWRITE, &handle);
        if (put == ESP_OK) {
            put = item->type == NVS_TYPE_STR ? nvs_set_str(handle, item->key, (const char *) item->bytes)
                                             : nvs_set_blob(handle, item->key, item->bytes, item->length);
            put = put == ESP_OK ? nvs_commit(handle) : put;
            nvs_close(handle);
        }
        whole = whole && put == ESP_OK;
    }
    return whole;
}

/* Survives restarts until said: a board an erase reset may need a setup line before it connects again. */
static void remember_erase(esp_err_t why, bool kept)
{
    nvs_handle_t handle;
    if (nvs_open(ERASED_NS, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_i32(handle, ERASED_KEY, why);
        nvs_set_u8(handle, CARRIED_KEY, kept);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

static void recall_erase(void)
{
    nvs_handle_t handle;
    int32_t why = ESP_OK;
    uint8_t kept = 0;
    if (nvs_open(ERASED_NS, NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_i32(handle, ERASED_KEY, &why);
        nvs_get_u8(handle, CARRIED_KEY, &kept);
        nvs_close(handle);
    }
    s_erased_why = nvs_recoverable(why) ? why : ESP_OK;
    s_erase_kept = kept;
}

esp_err_t panel_nvs_start(void)
{
    esp_err_t answer = nvs_flash_init();
    if (nvs_recoverable(answer)) {
        ESP_LOGW(TAG, "NVS answered %s: erasing it, which loses the settings stored on it", esp_err_to_name(answer));
        bool whole = false;
        carried_t *carried = carry_out(&whole);
        esp_err_t erased = nvs_flash_erase();
        esp_err_t again = erased == ESP_OK ? nvs_flash_init() : erased;
        if (again == ESP_OK) {
            whole = carry_in(carried) && whole;
            remember_erase(answer, whole);
            ESP_LOGW(TAG, "Wi-Fi and identity %s", whole ? "were written back" : "could not all be read or written back");
        }
        carried_free(carried);
        answer = again;
    }
    if (answer != ESP_OK) {
        ESP_LOGE(TAG, "NVS cannot start (%s): nothing is stored or kept this boot", esp_err_to_name(answer));
    } else {
        recall_erase();
    }
    s_nvs_error = answer;
    return answer;
}

esp_err_t panel_nvs_error(void)
{
    return s_nvs_error;
}

esp_err_t panel_nvs_erased(bool *kept)
{
    *kept = s_erase_kept;
    return s_erased_why;
}

void panel_nvs_publish(bool (*send)(const char *line))
{
    /* Literals, not a formatted buffer: this runs on the MQTT task, beside the publish's own depth. */
    static const char *const LINES[2][2] = {
        {"nvs: erased at boot (ESP_ERR_NVS_NO_FREE_PAGES); Wi-Fi and identity could not be read, so every setting was lost",
         "nvs: erased at boot (ESP_ERR_NVS_NO_FREE_PAGES); Wi-Fi and identity were written back, every other setting was lost"},
        {"nvs: erased at boot (ESP_ERR_NVS_NEW_VERSION_FOUND); Wi-Fi and identity could not be read, so every setting was lost",
         "nvs: erased at boot (ESP_ERR_NVS_NEW_VERSION_FOUND); Wi-Fi and identity were written back, every other setting was lost"},
    };
    nvs_handle_t handle;
    if (s_erased_why == ESP_OK || !send(LINES[s_erased_why == ESP_ERR_NVS_NEW_VERSION_FOUND][s_erase_kept])) {
        return;
    }
    s_erased_why = ESP_OK;
    if (nvs_open(ERASED_NS, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_erase_all(handle);
        nvs_commit(handle);
        nvs_close(handle);
    }
}
/* @req end */

/* @req DEV-46. A blob that cannot be read boots "panelprev", else no board, and says so once. */
static esp_err_t load_previous_instead(esp_err_t got, panel_config_t *out)
{
    static esp_err_t said;
    esp_err_t previous = read_ns(PREV_NS, out);
    if (said != got) {
        said = got;
        ESP_LOGW(TAG, "the stored configuration is %s: %s", blob_problem(got),
                 previous == ESP_OK ? "booting the previous one" : "no previous one either, so no board");
    }
    return previous == ESP_OK ? ESP_OK : got;
}

esp_err_t panel_config_load(panel_config_t *out)
{
    static bool settled;
    if (s_nvs_error != ESP_OK) {   /* @req DEV-21 */
        unset(out, "NVS cannot start, so no configuration is stored or kept");
        return s_nvs_error;
    }
    if (!settled) {
        settled = true;
        panel_config_settle();
    }
    esp_err_t got = read_ns(NS, out);
    if (unreadable_blob(got) && load_previous_instead(got, out) != ESP_OK) {
        unset(out, "the stored configuration is unreadable");
        return got;
    }
    got = unreadable_blob(got) ? ESP_OK : got;
    if (got == ESP_ERR_NOT_FOUND) {
        return refuse(out, "no stored configuration", got);
    }
    if (got != ESP_OK || !out->id[0]) {
        /* A namespace with no id in it is not a configuration. Treating a
         * half-written one as usable is how a panel comes up driving a bus
         * that is not there. */
        return refuse(out, "the stored configuration has no id", got == ESP_OK ? ESP_ERR_INVALID_STATE : got);
    }

    /* An rgb configuration with no pixel clock is not a configuration. There
     * is no controller to ask for a default and nothing to fall back on: the
     * panel would be handed a zero clock and shift nothing, which looks
     * exactly like a dead board. */
    if (bus_scans(out->bus) && out->rgb.pclk_hz <= 0) {
        return refuse(out, "the stored configuration has no pixel clock", ESP_ERR_INVALID_STATE);
    }
    if (!panel_config_describes_panel(out)) {
        ESP_LOGW(TAG, "stored configuration does not describe a panel "
                      "(%dx%d, first signal %d)",
                 out->width, out->height, out->sig[0]);
        unset(out, out->width <= 0 || out->height <= 0 ? "the stored configuration has no panel size"
                                                       : "the stored configuration has no first signal pin");
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

/* @req WEB-3 begin */
/* `count` ints as `prefix`0, `prefix`1, ...: what the loaders read item by item (tools/test_page.js parses this form). */
static void record_list(config_sink_t *sink, const char *prefix, const int *items, int count)
{
    for (int item = 0; item < count; item++) {
        char key[NVS_KEY_NAME_MAX_SIZE];
        int length = snprintf(key, sizeof(key), "%s%d", prefix, item);
        if (length > 0 && length < (int) sizeof(key)) {
            record_integer(sink, key, items[item]);
        }
    }
}

/* Every FIELDS row; a variant's texts only for a board that declares one (the page's image, tools/test_page.js, writes none). */
static void put_fields(config_sink_t *sink, const panel_config_t *config)
{
    for (const field_t *field = FIELDS; field < FIELDS + FIELD_COUNT; field++) {
        const void *at = (const char *) config + field->offset;
        if (field->kind == FIELD_NUMBER) {
            record_integer(sink, field->name, *(const int *) at);
        } else if (field->kind == FIELD_FLAG) {
            uint8_t byte = *(const bool *) at;
            record_put(sink, field->name, RECORD_BYTE, &byte, 1);
        } else if (field->kind == FIELD_LIST) {
            record_list(sink, field->name, at, field->size);
        } else if (field->kind == FIELD_TEXT || config->epd_opt[0]) {
            record_text(sink, field->name, at);
        }
    }
}

/* Written whole as one blob, which ESP-IDF replaces whole: a cut leaves the old configuration or the new one. */
static esp_err_t store_ns(const char *ns, const panel_config_t *c)
{
    config_sink_t sink = SINK_EMPTY;
    put_fields(&sink, c);
    esp_err_t result = write_namespace(ns, &sink, NULL);
    free(sink.bytes);
    return result;
}

esp_err_t panel_config_store(const panel_config_t *c)
{
    esp_err_t err = store_ns(NS, c);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "stored %s (%s) %dx%d", c->id, c->controller,
                 c->width, c->height);
    }
    return err;
}

static esp_err_t erase_ns(const char *ns)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    nvs_erase_key(h, "id");   /* first: a cut part way through leaves no configuration, not half of one */
    nvs_erase_key(h, BLOB_KEY);
    nvs_erase_all(h);
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t panel_config_forget(void)
{
    return erase_ns(NS);
}
/* @req end */

/* ------------------------------------------- the one before
 *
 * @req DEV-29 @req HW-73. "panelprev" holds the last confirmed configuration while a proposal is on trial, else the
 * one the last setup line replaced; written whole like "panelcfg", and no id in it means the board was not set up.
 * screen_confirm.c owns the trial. */

esp_err_t panel_config_keep_previous(void)
{
    panel_config_t cur;
    esp_err_t got = read_ns(NS, &cur);
    if (got == ESP_OK) {
        return store_ns(PREV_NS, &cur);
    }
    /* Unreadable: "panelprev" is what runs, and stays. Else an empty one: nothing was stored before. */
    return unreadable_blob(got) ? ESP_OK : erase_ns(PREV_NS);
}

esp_err_t panel_config_previous(panel_config_t *out)
{
    return read_ns(PREV_NS, out);
}

esp_err_t panel_config_forget_previous(void)
{
    return erase_ns(PREV_NS);
}

esp_err_t panel_config_restore(char *id, size_t n)
{
    if (s_nvs_error != ESP_OK) {   /* @req DEV-21 */
        return s_nvs_error;
    }
    nvs_handle_t h;
    if (nvs_open(PREV_NS, NVS_READONLY, &h) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;        /* no setup line ever replaced one */
    }
    nvs_close(h);
    panel_config_t *pair = malloc(2 * sizeof(*pair));   /* on the stack the pair overflowed sim_ctrl's 6 KB */
    if (!pair) {
        return ESP_ERR_NO_MEM;
    }
    panel_config_t *previous = &pair[0], *current = &pair[1];
    esp_err_t had = read_ns(PREV_NS, previous), has = read_ns(NS, current);
    /* Swapped, so a second restore undoes the first. */
    esp_err_t result = has == ESP_OK ? store_ns(PREV_NS, current) : erase_ns(PREV_NS);
    if (result == ESP_OK) {
        result = had == ESP_OK ? store_ns(NS, previous) : erase_ns(NS);
    }
    strlcpy(id, had == ESP_OK ? previous->id : "", n);
    if (result == ESP_OK) {
        ESP_LOGW(TAG, "restored the previous configuration: %s", had == ESP_OK ? previous->id : "nothing (not set up)");
    }
    free(pair);
    return result;
}


/* @req HW-73 @req HW-72. One key at a time in a namespace of its own (the trial, the report queue, prefs), typed as
 * the page's NVS image and the probe write them. */
bool panel_nvs_text_get(const char *space, const char *key, char *out, size_t size)
{
    nvs_handle_t handle;
    if (nvs_open(space, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    size_t length = size;
    bool got = nvs_get_str(handle, key, out, &length) == ESP_OK;
    nvs_close(handle);
    return got;
}

/* One key written and committed in a namespace: the first thing that went wrong (open, put, commit), else ESP_OK. */
static esp_err_t nvs_store(const char *space, const char *key, esp_err_t (*put)(nvs_handle_t, const char *, const void *),
                           const void *value)
{
    nvs_handle_t handle;
    esp_err_t result = nvs_open(space, NVS_READWRITE, &handle);
    if (result != ESP_OK) {
        return result;
    }
    result = put(handle, key, value);
    if (result == ESP_OK) {
        result = nvs_commit(handle);
    }
    nvs_close(handle);
    return result;
}

static void nvs_put(const char *space, const char *key, esp_err_t (*put)(nvs_handle_t, const char *, const void *),
                    const void *value)
{
    if (!power_flash_blocked()) {
        nvs_store(space, key, put, value);
    }
}

static esp_err_t put_text(nvs_handle_t handle, const char *key, const void *value) { return nvs_set_str(handle, key, value); }
static esp_err_t put_byte(nvs_handle_t handle, const char *key, const void *value) { return nvs_set_u8(handle, key, *(const uint8_t *) value); }
static esp_err_t put_count(nvs_handle_t handle, const char *key, const void *value) { return nvs_set_i32(handle, key, *(const int32_t *) value); }
static esp_err_t put_none(nvs_handle_t handle, const char *key, const void *value) { (void) value; return nvs_erase_key(handle, key); }

void panel_nvs_text_set(const char *space, const char *key, const char *value) { nvs_put(space, key, put_text, value); }
void panel_nvs_erase(const char *space, const char *key) { nvs_put(space, key, put_none, NULL); }

int panel_nvs_byte_get(const char *space, const char *key, int fallback)
{
    nvs_handle_t handle;
    uint8_t value = 0;
    if (nvs_open(space, NVS_READONLY, &handle) != ESP_OK) {
        return fallback;
    }
    bool got = nvs_get_u8(handle, key, &value) == ESP_OK;
    nvs_close(handle);
    return got ? value : fallback;
}

void panel_nvs_byte_set(const char *space, const char *key, int value)
{
    uint8_t byte = (uint8_t) value;
    nvs_put(space, key, put_byte, &byte);
}

uint32_t panel_nvs_count_get(const char *space, const char *key)
{
    nvs_handle_t handle;
    int32_t value = 0;
    if (nvs_open(space, NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_i32(handle, key, &value);
        nvs_close(handle);
    }
    return value > 0 ? (uint32_t) value : 0;
}

void panel_nvs_count_set(const char *space, const char *key, uint32_t value)
{
    int32_t count = value > INT32_MAX ? INT32_MAX : (int32_t) value;
    nvs_put(space, key, put_count, &count);
}

/* Preferences live in their own namespace, and that is the whole reason this
 * pair exists rather than two more fields on panel_config_t: the probe writes
 * "panelcfg" whole, erase-all first, every time a board is re-measured, and a
 * navigation preference stored beside the pin numbers would be lost with them.
 * A person who chose the button bar because they cannot land a swipe should
 * not find it gone after a re-flash. PREFS_NS (panel.h) is written one key at a
 * time and nobody erases it. */

void panel_pref_nav_load(char *out, size_t n)
{
    if (!panel_nvs_text_get(PREFS_NS, "nav", out, n)) {
        strlcpy(out, "gesture", n);
    }
}

esp_err_t panel_pref_nav_store(const char *mode)
{
    return nvs_store(PREFS_NS, "nav", put_text, mode);
}

/* @req HW-46. The `epd` and `epdopt` of panelcfg, as `setup` writes them; a change rewrites only `epd`. */
bool panel_epd_tri(char *opt, size_t n)
{
    config_source_t source;
    char choice[sizeof(((panel_config_t *) 0)->epd)] = "";
    opt[0] = '\0';
    if (source_open(NS, &source) == ESP_OK) {
        read_text(&source, "epdopt", opt, n);
        read_text(&source, "epd", choice, sizeof(choice));
        source_close(&source);
    }
    return opt[0] && !strcmp(choice, "tricolour");
}

/* The stored configuration with `epd` replaced and nothing else; its strikes start again. */
static esp_err_t epd_put(const char *choice)
{
    config_source_t source;
    config_sink_t sink = SINK_EMPTY;
    if (source_open(NS, &source) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    /* Never a blob of `epd` alone over one that falls back to panelprev. */
    bool copied = !unreadable_blob(source.blob_state) && copy_stored(&source, "epd", &sink);
    source_close(&source);
    record_text(&sink, "epd", choice);
    esp_err_t result = copied ? write_namespace(NS, &sink, NULL) : ESP_ERR_NOT_SUPPORTED;
    free(sink.bytes);
    return result;
}

esp_err_t panel_epd_set(const char *choice)
{
    char opt[sizeof(((panel_config_t *) 0)->epd_opt)];
    panel_epd_tri(opt, sizeof opt);
    epdv_t v = epd_variant_parse(choice, opt[0] != '\0');
    return v == EPDV_PROVEN || v == EPDV_TRI ? epd_put(v == EPDV_TRI ? "tricolour" : "proven")
                                             : v == EPDV_UNDECLARED ? ESP_ERR_NOT_SUPPORTED : ESP_ERR_INVALID_ARG;
}

/* A colour refresh ended: BUSY fell (completed) or the cap ran out. The last strike falls back to the proven driver. */
void panel_epd_strike(bool completed)
{
    nvs_handle_t h;
    uint8_t old = 0;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_get_u8(h, STRIKE_KEY, &old);
    int now = epd_variant_strike(old, completed);
    if (now != old && now < EPD_VARIANT_STRIKES) {
        nvs_set_u8(h, STRIKE_KEY, (uint8_t) now);
    }
    nvs_commit(h);
    nvs_close(h);
    if (now < EPD_VARIANT_STRIKES) {
        return;
    }
    panel_config_t before;
    bool loaded = panel_config_load(&before) == ESP_OK;
    epd_put("proven");
    ESP_LOGW(TAG, "tri-colour driver left BUSY set %d times: back to the proven driver from the next boot", now);
    if (loaded) {
        screen_confirm_carry(&before);   /* @req HW-73: the panel's own fallback is no install to test */
    }
}

/* ------------------------------------------------------- the display timeout
 *
 * @req UI-13
 *
 * The same shape as the navigation preference above, because it is the same
 * kind of thing: something a person chose, in the preferences namespace, kept
 * away from what the probe measured so that re-flashing a pin map cannot take
 * it away.
 *
 * The defaults are a wall panel's, and they are a decision rather than a
 * rounding. A minute of stillness is long enough that reading the clock from
 * across the room does not make the panel change under you, and three minutes
 * is short enough that a panel left alone overnight is not showing the same
 * pixels for nine hours - which is the burn-in the always-on design already
 * promises to mitigate. A picture frame and a light switch by the door want
 * opposite answers to both, and the role presets are where that difference
 * belongs; these are what a board with no role gets.
 */
#define PREF_DIM_S_DEFAULT  60
#define PREF_OFF_S_DEFAULT 180

void panel_pref_timeout_load(int *dim_s, int *off_s)
{
    int dim = PREF_DIM_S_DEFAULT, off = PREF_OFF_S_DEFAULT;
    nvs_handle_t h;

    if (nvs_open(PREFS_NS, NVS_READONLY, &h) == ESP_OK) {
        int32_t v;
        if (nvs_get_i32(h, "dim_s", &v) == ESP_OK) {
            dim = (int) v;
        }
        if (nvs_get_i32(h, "off_s", &v) == ESP_OK) {
            off = (int) v;
        }
        nvs_close(h);
    }

    if (dim < 0) {
        dim = 0;
    }
    if (off < 0) {
        off = 0;
    }
    /* Off wins where the two overlap, so a dim that starts at or after it is
     * a state nothing can ever be in. Dropping it says out loud that this
     * panel has two states rather than pretending it has three. */
    if (off && dim >= off) {
        ESP_LOGW(TAG, "dim at %ds is not before off at %ds, so this panel "
                      "does not dim at all", dim, off);
        dim = 0;
    }
    *dim_s = dim;
    *off_s = off;
}

esp_err_t panel_pref_timeout_store(int dim_s, int off_s)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(PREFS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_i32(h, "dim_s", (int32_t) (dim_s < 0 ? 0 : dim_s));
    if (err == ESP_OK) {
        err = nvs_set_i32(h, "off_s", (int32_t) (off_s < 0 ? 0 : off_s));
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

/* The FPS chart overlay's on/off choice - same namespace, same shape as the
 * pair above, and off (nothing stored) is also the shipped default: a board
 * nobody has ever tapped the row on shows no chart. @req UI-33 */
void panel_pref_fps_load(bool *out)
{
    *out = panel_nvs_byte_get(PREFS_NS, "fps", 0) != 0;
}

esp_err_t panel_pref_fps_store(bool on)
{
    uint8_t byte = on ? 1 : 0;
    return nvs_store(PREFS_NS, "fps", put_byte, &byte);
}

/* @req UI-194 */
esp_err_t panel_preference_theme_store(const char *line)
{
    return nvs_store(PREFS_NS, "theme", put_text, line);
}

/* @req UI-120. The backlight level: 0 when nothing is stored, else the i32 written; the caller judges its range. */
int panel_preference_backlight_load(void)
{
    int32_t level = 0;
    nvs_handle_t handle;
    if (nvs_open(PREFS_NS, NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_i32(handle, "light", &level);
        nvs_close(handle);
    }
    return (int) level;
}

esp_err_t panel_preference_backlight_store(int level)
{
    int32_t count = level;
    return nvs_store(PREFS_NS, "light", put_count, &count);
}

/* @req UI-13
 *
 * What "off" means on this board, from the one physical fact the board data
 * already states. panel.h carries the argument and the seam; this is the
 * whole of the answer, and it is one line so that replacing it with #41's
 * `emission` is one line.
 *
 * A pin of -1 is how every optional signal in this struct says it is absent,
 * and the emulated panel says it for all seven. */
bool panel_darkens(const panel_config_t *c)
{
#if !defined(ESP_PLATFORM) || defined(CONFIG_BOARD_IO_PMIC_PANEL)   /* @req HW-285: the CoreS3's light is a power chip rail, no pin */
    board_io_part_t parts[BOARD_IO_PART_MAX] = {0};
    int count = c ? board_io_part_parse(c->parts, parts) : 0;
    if (board_io_part_find(parts, count, BOARD_IO_PART_AXP2101_CORES3)) {
        return true;
    }
#endif
    return c && c->sig[panel_backlight_slot(c->bus)] >= 0;
}

static const char *config_origin(const panel_config_t *c)
{
    return c->from_nvs ? "as the probe measured it" : "NOT SET UP - send a setup line";
}

/* The pin map, in the names its bus gives the slots. */
static void report_pins(const panel_config_t *c)
{
    if (c->bus == PANEL_BUS_SPI) {
        ESP_LOGI(TAG, "  sck %d mosi %d miso %d cs %d dc %d rst %d bl %d",
                 c->sig[0], c->sig[1], c->sig[2], c->sig[3], c->sig[4],
                 c->sig[5], c->sig[6]);
    } else if (c->bus == PANEL_BUS_RGB) {     /* @req HW-40: rgb names, not i80's - bl is slot 4 here */
        ESP_LOGI(TAG, "  de %d vsync %d hsync %d pclk %d bl %d, %d data lines, %d Hz, rgbrst %d bb %d",
                 c->sig[0], c->sig[1], c->sig[2], c->sig[3], c->sig[4], c->data_width,
                 c->rgb.pclk_hz, c->rgb.restart_vsync, c->rgb.bb_lines);
    } else if (c->bus == PANEL_BUS_QSPI) {   /* @req HW-68 */
        ESP_LOGI(TAG, "  sck %d d0 %d d1 %d d2 %d d3 %d cs %d rst %d bl %d", c->sig[0], c->sig[1], c->sig[2],
                 c->sig[3], c->sig[4], c->sig[5], c->sig[6], c->sig[7]);
    } else if (c->bus == PANEL_BUS_DSI) {
        ESP_LOGI(TAG, "  rst %d bl %d, %d lanes at %d Mbps, dpi %d Hz", c->sig[0], c->sig[1],
                 c->dsi_lanes, c->dsi_lane_mbps, c->rgb.pclk_hz);
    } else {
        ESP_LOGI(TAG, "  wr %d rd %d dc %d cs %d rst %d bl %d, %d data lines",
                 c->sig[0], c->sig[1], c->sig[2], c->sig[3], c->sig[4],
                 c->sig[5], c->data_width);
    }
}

void panel_config_report(const panel_config_t *c)
{
    ESP_LOGI(TAG, "%s (%s) %dx%d %s, %s",
             c->id, c->controller, c->width, c->height,
             c->bus == PANEL_BUS_SPI ? "spi" : c->bus == PANEL_BUS_DSI ? "mipi-dsi"
             : c->bus == PANEL_BUS_RGB ? "rgb" : c->bus == PANEL_BUS_QSPI ? "qspi" : "i80",
             config_origin(c));
    report_pins(c);
    ESP_LOGI(TAG, "  swap_xy %d mirror_x %d mirror_y %d bgr %d swap_bytes %d, rotation %d mounted %d by %s",
             c->swap_xy, c->mirror_x, c->mirror_y, c->bgr, c->swap_bytes, c->rotation, c->rotation_mount,
             c->rotate_by[0] ? c->rotate_by : "auto");   /* @req HW-70 */
    if (c->touch_cs >= 0) {                      /* @req HW-40 */
        ESP_LOGI(TAG, "  touch %s on spi, cs %d miso %d sck %d mosi %d (-1: the panel's)", c->touch_controller,
                 c->touch_cs, c->touch_miso, c->touch_sck, c->touch_mosi);
    } else {
        ESP_LOGI(TAG, "  touch %s", c->touch_sda >= 0 ? "on the I2C bus the probe found" : "none");
    }
    report_keys(c);
    /* @req HW-11. Printed beside the pin map rather than only when a density
     * is asked for, because "what does this board think it is" is one
     * question and the answer is incomplete without its physics. */
    if (c->width_mm > 0 && c->height_mm > 0) {
        ESP_LOGI(TAG, "  %dx%d mm of glass, %s", c->width_mm, c->height_mm,
                 c->shape[0] ? c->shape : "shape not stated");
    } else if (c->diagonal_mm > 0) {
        ESP_LOGI(TAG, "  %d mm of diagonal, %s", c->diagonal_mm,
                 c->shape[0] ? c->shape : "shape not stated");
    } else {
        ESP_LOGW(TAG, "  no physical size stated, so every millimetre in "
                      "lumilang/TOUCH.md is converted at a guess");
    }
}

/* @req UI-1 @req HW-11
 * Density for lumilang/TOUCH.md's millimetres: diagonal pixels over diagonal inches. The 150 dpi default suits
 * the rectangular boards (133-167) and is under half of a 1.43" round AMOLED's 326, so an unsized panel is
 * logged, never quiet. */

/* The diagonal in millimetres: Pythagoras on the width-and-height pair, else `dmm`, else 0; one density for the panel,
 * which is what lumilang_set_dpi() takes. */
static double physical_diag_mm(const panel_config_t *c)
{
    if (c->width_mm > 0 && c->height_mm > 0) {
        return sqrt((double) c->width_mm * c->width_mm +
                    (double) c->height_mm * c->height_mm);
    }
    return c->diagonal_mm > 0 ? (double) c->diagonal_mm : 0.0;
}

int panel_dpi(const panel_config_t *c)
{
    static bool said;

    double mm = c ? physical_diag_mm(c) : 0.0;
    if (!c || mm <= 0 || c->width <= 0 || c->height <= 0) {
        if (!said) {
            said = true;
            ESP_LOGW(TAG, "no physical size for this panel, so %d dpi is "
                          "assumed and touch targets in millimetres come out "
                          "the wrong size. Set panel.width_mm and "
                          "panel.height_mm, or panel.diagonal_mm, in "
                          "boards/*.yml.", PANEL_DPI_DEFAULT);
        }
        return PANEL_DPI_DEFAULT;
    }

    double diag_px = sqrt((double) c->width * c->width +
                          (double) c->height * c->height);
    double diag_in = mm / 25.4;
    int dpi = (int) ((diag_px / diag_in) + 0.5);

    if (!said) {
        said = true;
        if (c->width_mm > 0 && c->height_mm > 0) {
            ESP_LOGI(TAG, "panel is %dx%d over %dx%d mm: %d dpi, so 7 mm is "
                          "%d px", c->width, c->height, c->width_mm,
                     c->height_mm, dpi, (int) ((7.0 * dpi / 25.4) + 0.5));
        } else {
            ESP_LOGI(TAG, "panel is %dx%d over %d mm of diagonal: %d dpi, so "
                          "7 mm is %d px (a diagonal assumes square pixels; "
                          "a board that publishes its active area should "
                          "state width_mm and height_mm instead)",
                     c->width, c->height, c->diagonal_mm, dpi,
                     (int) ((7.0 * dpi / 25.4) + 0.5));
        }
    }
    return dpi;
}

/* @req HW-11
 *
 * Shape, which nothing can derive.
 *
 * Every other size class lumilang.c resolves comes out of the resolution. This
 * one cannot: 240x240 is a 1.28" round panel or a 2.4" square one, and the
 * framebuffer is identical. So `round` sat first in CLASS_ORDER from the day
 * size classes existed with nothing on a device able to turn it on, and a
 * document that patches on it was unreachable on hardware.
 *
 * "rect" is the assumption for a board that says nothing, and it is announced
 * for the same reason the density is: it is right for almost every panel and
 * wrong in a way nothing downstream can notice. A round panel silently
 * treated as rectangular puts its navigation in corners that are not there.
 */
const char *panel_shape(const panel_config_t *c)
{
    static bool said;

    if (c && c->shape[0]) {
        return c->shape;
    }
    /* A 240x240 GC9A01 is the round 1.28" glass, stated or not (HW-109's rule); setups made before the line carried it. */
    if (c && c->width == 240 && c->height == 240 && !strcmp(c->controller, "GC9A01")) {
        return "round";
    }
    if (!said) {
        said = true;
        ESP_LOGW(TAG, "this board does not say its shape, so rect is "
                      "assumed: on round glass, widgets land in corners it "
                      "lacks. Set panel.shape to rect or round in "
                      "boards/*.yml.");
    }
    return "rect";
}
