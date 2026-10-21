/* @req PWR-3 @req DEV-38 */
#include "power_config.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const char *at;
    const char *end;
    bool bad;
} cursor_t;

typedef struct {
    power_config_t value;
    bool seen[POWER_KEY_COUNT];
    power_stamp_t given[POWER_KEY_COUNT];
    power_stamp_t message;
    unsigned night_fields;
    bool has_revision;
    uint32_t revision;
} scan_t;

static const char *const KEY_NAMES[POWER_KEY_COUNT] = { "sleep", "interval_s", "battery_every", "change_only",
                                                        "update_check_s", "night", "low", "crit", "wake_off" };

static void skip_space(cursor_t *cursor)
{
    while (cursor->at < cursor->end && (*cursor->at == ' ' || *cursor->at == '\n' || *cursor->at == '\t' || *cursor->at == '\r'))
        cursor->at++;
}

static bool peek(cursor_t *cursor, char expected)
{
    skip_space(cursor);
    return cursor->at < cursor->end && *cursor->at == expected;
}

static bool take(cursor_t *cursor, char expected)
{
    if (!peek(cursor, expected)) return false;
    cursor->at++;
    return true;
}

/* A string; `out` may be NULL to skip it, and a longer one is cut to size. */
static bool read_text(cursor_t *cursor, char *out, size_t size)
{
    if (!take(cursor, '"')) return false;
    size_t used = 0;
    while (cursor->at < cursor->end && *cursor->at != '"') {
        if (*cursor->at == '\\' && cursor->at + 1 < cursor->end) cursor->at++;
        if (out && used + 1 < size) out[used++] = *cursor->at;
        cursor->at++;
    }
    if (cursor->at >= cursor->end) {
        cursor->bad = true;
        return false;
    }
    cursor->at++;
    if (out) out[used] = '\0';
    return true;
}

static bool is_digit(char character)
{
    return character >= '0' && character <= '9';
}

static bool is_number_tail(char character)
{
    return is_digit(character) || character == '.' || character == 'e' || character == 'E' || character == '+' || character == '-';
}

/* A number as a whole count, -1 for a negative one; a fraction and an exponent are consumed and dropped. */
static bool read_number(cursor_t *cursor, int64_t *value)
{
    skip_space(cursor);
    const char *start = cursor->at;
    bool negative = cursor->at < cursor->end && *cursor->at == '-';
    if (negative) cursor->at++;
    int64_t whole = 0;
    size_t digits = 0;
    for (; cursor->at < cursor->end && is_digit(*cursor->at); cursor->at++, digits++)
        if (whole < INT64_C(1) << 40) whole = whole * 10 + (*cursor->at - '0');
    if (!digits) {
        cursor->at = start;
        return false;
    }
    while (cursor->at < cursor->end && is_number_tail(*cursor->at)) cursor->at++;
    *value = negative ? -1 : whole;
    return true;
}

static bool read_boolean(cursor_t *cursor, bool *value)
{
    skip_space(cursor);
    size_t room = (size_t) (cursor->end - cursor->at);
    if (room >= 4 && !strncmp(cursor->at, "true", 4)) {
        *value = true;
        cursor->at += 4;
        return true;
    }
    if (room >= 5 && !strncmp(cursor->at, "false", 5)) {
        *value = false;
        cursor->at += 5;
        return true;
    }
    return false;
}

static void skip_container(cursor_t *cursor)
{
    int depth = 0;
    do {
        if (*cursor->at == '"') {
            if (!read_text(cursor, NULL, 0)) return;
            continue;
        }
        depth += (*cursor->at == '{' || *cursor->at == '[') - (*cursor->at == '}' || *cursor->at == ']');
        cursor->at++;
    } while (depth > 0 && cursor->at < cursor->end);
    if (depth > 0) cursor->bad = true;
}

static void skip_value(cursor_t *cursor)
{
    skip_space(cursor);
    if (cursor->at >= cursor->end) {
        cursor->bad = true;
    } else if (*cursor->at == '"') {
        read_text(cursor, NULL, 0);
    } else if (*cursor->at == '{' || *cursor->at == '[') {
        skip_container(cursor);
    } else {
        while (cursor->at < cursor->end && *cursor->at != ',' && *cursor->at != '}' && *cursor->at != ']') cursor->at++;
    }
}

typedef void (*member_handler)(scan_t *scan, const char *key, cursor_t *cursor);

static void read_object(cursor_t *cursor, scan_t *scan, member_handler on_member)
{
    if (!take(cursor, '{')) {
        cursor->bad = true;
        return;
    }
    if (take(cursor, '}')) return;
    for (;;) {
        char key[24];
        if (!read_text(cursor, key, sizeof key) || !take(cursor, ':')) {
            cursor->bad = true;
            return;
        }
        on_member(scan, key, cursor);
        if (cursor->bad) return;
        if (take(cursor, ',')) continue;
        if (!take(cursor, '}')) cursor->bad = true;
        return;
    }
}

static uint32_t clamp_count(int64_t value)
{
    return value < 0 ? 0 : value > UINT32_MAX ? UINT32_MAX : (uint32_t) value;
}

/* "HH:MM" as minutes of the day, or false. */
static bool read_minute(cursor_t *cursor, uint16_t *minute)
{
    char text[8];
    if (!peek(cursor, '"')) return false;
    if (!read_text(cursor, text, sizeof text)) return false;
    bool shaped = text[0] >= '0' && text[0] <= '2' && text[1] >= '0' && text[1] <= '9' && text[2] == ':' &&
                  text[3] >= '0' && text[3] <= '5' && text[4] >= '0' && text[4] <= '9' && !text[5];
    unsigned hour = (unsigned) ((text[0] - '0') * 10 + (text[1] - '0'));
    if (!shaped || hour > 23) return false;
    *minute = (uint16_t) (hour * 60 + (unsigned) ((text[3] - '0') * 10 + (text[4] - '0')));
    return true;
}

static void night_member(scan_t *scan, const char *key, cursor_t *cursor)
{
    int64_t number;
    uint16_t minute;
    if (!strcmp(key, "from") && read_minute(cursor, &minute)) {
        scan->value.night_from_minute = minute;
        scan->night_fields |= 1;
        scan->seen[POWER_KEY_NIGHT] = true;
    } else if (!strcmp(key, "to") && read_minute(cursor, &minute)) {
        scan->value.night_to_minute = minute;
        scan->night_fields |= 2;
        scan->seen[POWER_KEY_NIGHT] = true;
    } else if (!strcmp(key, "interval_s") && read_number(cursor, &number)) {
        scan->value.night_interval_seconds = clamp_count(number);
        scan->night_fields |= 4;
        scan->seen[POWER_KEY_NIGHT] = true;
    } else {
        skip_value(cursor);
    }
}

static void low_member(scan_t *scan, const char *key, cursor_t *cursor)
{
    int64_t number;
    if (!strcmp(key, "pct") && read_number(cursor, &number)) {
        scan->value.low_percent = number < 1 ? 1 : number > 100 ? 100 : (uint8_t) number;
        scan->seen[POWER_KEY_LOW] = true;
    } else if (!strcmp(key, "interval_x") && read_number(cursor, &number)) {
        scan->value.low_interval_factor = number < 1 ? 1 : number > POWER_FACTOR_MAX ? POWER_FACTOR_MAX : (uint8_t) number;
        scan->seen[POWER_KEY_LOW] = true;
    } else {
        skip_value(cursor);
    }
}

static void critical_member(scan_t *scan, const char *key, cursor_t *cursor)
{
    int64_t number;
    if (!strcmp(key, "pct") && read_number(cursor, &number)) {
        scan->value.critical_percent = number < 0 ? 0 : number > 100 ? 100 : (uint8_t) number;
        scan->seen[POWER_KEY_CRITICAL] = true;
    } else {
        skip_value(cursor);
    }
}

/* "p41": an origin and a counter. */
static bool stamp_from_text(const char *text, power_stamp_t *stamp)
{
    size_t length = strlen(text);
    if (length < 2 || length > 6) return false;
    uint32_t counter = 0;
    for (size_t index = 1; index < length; index++) {
        if (text[index] < '0' || text[index] > '9') return false;
        counter = counter * 10 + (uint32_t) (text[index] - '0');
    }
    stamp->origin = text[0];
    stamp->counter = (uint16_t) counter;
    return counter != 0 && counter <= UINT16_MAX;
}

static void stamps_member(scan_t *scan, const char *key, cursor_t *cursor)
{
    char text[8];
    for (int index = 0; index < POWER_KEY_COUNT; index++) {
        if (strcmp(key, KEY_NAMES[index])) continue;
        power_stamp_t stamp;
        if (!peek(cursor, '"')) break;
        if (read_text(cursor, text, sizeof text) && stamp_from_text(text, &stamp)) scan->given[index] = stamp;
        return;
    }
    skip_value(cursor);
}

static void apply_number(scan_t *scan, const char *key, int64_t number)
{
    if (!strcmp(key, "interval_s")) {
        scan->value.interval_seconds = clamp_count(number);
        scan->seen[POWER_KEY_INTERVAL] = true;
    } else if (!strcmp(key, "battery_every")) {
        scan->value.battery_every = power_clamp_every(clamp_count(number));
        scan->seen[POWER_KEY_EVERY] = true;
    } else if (!strcmp(key, "update_check_s")) {
        scan->value.update_check_seconds = power_clamp_update_check(clamp_count(number));
        scan->seen[POWER_KEY_UPDATE_CHECK] = true;
    } else if (!strcmp(key, "rev")) {
        scan->has_revision = number >= 0;
        scan->revision = clamp_count(number);
    } else if (!strcmp(key, "~n")) {
        scan->message.counter = number > 0 && number <= UINT16_MAX ? (uint16_t) number : 0;
    }
}

/* The five single-value keys; true when `key` was one of them and its value was taken. */
static bool top_scalar(scan_t *scan, const char *key, cursor_t *cursor)
{
    int64_t number;
    bool flag;
    char text[8];
    if (!strcmp(key, "sleep") && peek(cursor, '"')) {
        read_text(cursor, text, sizeof text);
        bool known = !strcmp(text, "off") || !strcmp(text, "light") || !strcmp(text, "deep");
        if (known) scan->value.mode = text[0] == 'o' ? POWER_MODE_OFF : text[0] == 'l' ? POWER_MODE_LIGHT : POWER_MODE_DEEP;
        scan->seen[POWER_KEY_SLEEP] = known;
        return true;
    }
    if (!strcmp(key, "change_only") && read_boolean(cursor, &flag)) {
        scan->value.change_only = flag;
        scan->seen[POWER_KEY_CHANGE_ONLY] = true;
        return true;
    }
    if (!read_number(cursor, &number)) return false;
    apply_number(scan, key, number);
    return true;
}

/* The message's own stamp and the per-key stamps. */
static bool top_stamp(scan_t *scan, const char *key, cursor_t *cursor)
{
    char text[8];
    if (!strcmp(key, "~o") && peek(cursor, '"')) {
        read_text(cursor, text, sizeof text);
        scan->message.origin = text[0];
        return true;
    }
    if (!strcmp(key, "~s") && peek(cursor, '{')) {
        read_object(cursor, scan, stamps_member);
        return true;
    }
    return false;
}

static bool top_nested(scan_t *scan, const char *key, cursor_t *cursor)
{
    if (!peek(cursor, '{')) return false;
    if (!strcmp(key, "night")) {
        read_object(cursor, scan, night_member);
        if (scan->night_fields == 7) scan->value.night_enabled = true;   /* a schedule needs all three */
    } else if (!strcmp(key, "low")) {
        read_object(cursor, scan, low_member);
    } else if (!strcmp(key, "crit")) {
        read_object(cursor, scan, critical_member);
    } else {
        return false;
    }
    return true;
}

static bool wake_id_ok(const char *id)
{
    size_t length = strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789_");
    return length >= 1 && length <= 8 && !id[length];
}

/* An array of up to POWER_WAKE_OFF_MAX wake-source ids; anything else skips the key whole. */
static bool top_list(scan_t *scan, const char *key, cursor_t *cursor)
{
    if (strcmp(key, "wake_off") || !take(cursor, '[')) return false;
    char text[POWER_WAKE_OFF_TEXT] = "", id[12];
    bool fits = true;
    for (int count = 0; !take(cursor, ']'); count++) {
        if (cursor->bad || cursor->at >= cursor->end || (count && !take(cursor, ','))) {
            cursor->bad = true;
            return true;
        }
        if (!peek(cursor, '"')) {
            skip_value(cursor);
            fits = false;
            continue;
        }
        read_text(cursor, id, sizeof id);
        fits = fits && count < POWER_WAKE_OFF_MAX && wake_id_ok(id);
        if (fits) snprintf(text + strlen(text), sizeof text - strlen(text), "%s%s", count ? "," : "", id);
    }
    if (!fits) return true;
    memcpy(scan->value.wake_off, text, sizeof text);
    scan->seen[POWER_KEY_WAKE_OFF] = true;
    return true;
}

static void top_member(scan_t *scan, const char *key, cursor_t *cursor)
{
    if (!top_scalar(scan, key, cursor) && !top_stamp(scan, key, cursor) && !top_nested(scan, key, cursor) && !top_list(scan, key, cursor))
        skip_value(cursor);
}

/* later is after earlier on the wrapping counter */
static bool counter_after(uint16_t later, uint16_t earlier)
{
    uint16_t distance = (uint16_t) (later - earlier);
    return distance && distance < 0x8000u;
}

/* a gesture before an automation: the last tie-break */
static int origin_rank(char origin)
{
    return origin == 'e' ? 3 : origin == 'p' ? 2 : origin == 'm' ? 1 : 0;
}

static bool stamp_same(power_stamp_t stamp, power_stamp_t held)
{
    return held.origin && stamp.origin == held.origin && stamp.counter == held.counter;
}

static bool stamp_beats(power_stamp_t stamp, power_stamp_t held)
{
    if (!held.origin) return true;
    if (stamp.counter != held.counter) return counter_after(stamp.counter, held.counter);
    return stamp.origin != held.origin && origin_rank(stamp.origin) > origin_rank(held.origin);
}

static uint16_t tick(power_config_t *config)
{
    config->clock = (uint16_t) (config->clock + 1);
    if (!config->clock) config->clock = 1;
    return config->clock;
}

static void see(power_config_t *config, uint16_t counter)
{
    if (counter_after(counter, config->clock)) config->clock = counter;
    tick(config);
}

void power_config_defaults(power_config_t *config)
{
    memset(config, 0, sizeof *config);
    config->mode = POWER_MODE_OFF;
    config->interval_seconds = POWER_INTERVAL_DEFAULT_SECONDS;
    config->battery_every = POWER_EVERY_DEFAULT;
    config->change_only = true;
    config->update_check_seconds = POWER_UPDATE_CHECK_DEFAULT_SECONDS;
    config->low_percent = POWER_LOW_DEFAULT_PERCENT;
    config->low_interval_factor = 1;
    config->critical_percent = POWER_CRITICAL_DEFAULT_PERCENT;
}

static void copy_key(power_config_t *config, const power_config_t *from, power_key_t key)
{
    switch (key) {
    case POWER_KEY_SLEEP: config->mode = from->mode; break;
    case POWER_KEY_INTERVAL: config->interval_seconds = from->interval_seconds; break;
    case POWER_KEY_EVERY: config->battery_every = from->battery_every; break;
    case POWER_KEY_CHANGE_ONLY: config->change_only = from->change_only; break;
    case POWER_KEY_UPDATE_CHECK: config->update_check_seconds = from->update_check_seconds; break;
    case POWER_KEY_NIGHT:
        config->night_from_minute = from->night_from_minute;
        config->night_to_minute = from->night_to_minute;
        config->night_interval_seconds = from->night_interval_seconds;
        config->night_enabled = from->night_enabled && from->night_from_minute != from->night_to_minute && from->night_interval_seconds > 0;
        break;
    case POWER_KEY_LOW:
        config->low_percent = from->low_percent;
        config->low_interval_factor = from->low_interval_factor;
        break;
    case POWER_KEY_CRITICAL: config->critical_percent = from->critical_percent; break;
    case POWER_KEY_WAKE_OFF: memcpy(config->wake_off, from->wake_off, sizeof config->wake_off); break;
    case POWER_KEY_COUNT: break;
    }
}

static void settle(power_config_t *config)
{
    config->interval_seconds = power_clamp_interval(config->mode, config->interval_seconds);
    if (config->night_interval_seconds) config->night_interval_seconds = power_clamp_interval(config->mode, config->night_interval_seconds);
    if (config->critical_percent > config->low_percent) config->critical_percent = config->low_percent;
}

power_config_result_t power_config_parse(power_config_t *config, const char *json, size_t length)
{
    scan_t scan;
    memset(&scan, 0, sizeof scan);
    scan.value = *config;
    cursor_t cursor = { json, json + length, false };
    read_object(&cursor, &scan, top_member);
    skip_space(&cursor);
    if (cursor.bad || cursor.at != cursor.end) return POWER_CONFIG_MALFORMED;

    power_stamp_t used[POWER_KEY_COUNT] = { { 0, 0 } };
    bool apply[POWER_KEY_COUNT] = { false };
    int applied = 0;
    uint16_t next_counter = config->clock;
    for (int key = 0; key < POWER_KEY_COUNT; key++) {
        if (!scan.seen[key]) continue;
        power_stamp_t stamp = scan.given[key].origin ? scan.given[key] : scan.message;
        if (!stamp.origin || !stamp.counter) {
            next_counter = (uint16_t) (next_counter + 1 ? next_counter + 1 : 1);
            stamp = (power_stamp_t) { 'h', next_counter };
        }
        if (stamp_same(stamp, config->stamps[key])) continue;
        if (!stamp_beats(stamp, config->stamps[key])) return POWER_CONFIG_DROPPED;
        used[key] = stamp;
        apply[key] = true;
        applied++;
    }
    if (scan.has_revision) config->revision = scan.revision;
    if (!applied) return POWER_CONFIG_STALE;
    for (int key = 0; key < POWER_KEY_COUNT; key++) {
        if (!apply[key]) continue;
        copy_key(config, &scan.value, (power_key_t) key);
        config->stamps[key] = used[key];
        see(config, used[key].counter);
    }
    settle(config);
    return POWER_CONFIG_APPLIED;
}

bool power_config_set_local(power_config_t *config, power_key_t key, uint32_t value)
{
    switch (key) {
    case POWER_KEY_SLEEP:
        if (value > POWER_MODE_DEEP) return false;
        config->mode = (power_mode_t) value;
        break;
    case POWER_KEY_INTERVAL: config->interval_seconds = value; break;
    case POWER_KEY_EVERY: config->battery_every = power_clamp_every(value); break;
    case POWER_KEY_CHANGE_ONLY: config->change_only = value != 0; break;
    case POWER_KEY_UPDATE_CHECK: config->update_check_seconds = power_clamp_update_check(value); break;
    default: return false;
    }
    config->stamps[key] = (power_stamp_t) { 'p', tick(config) };
    settle(config);
    return true;
}

uint32_t power_config_interval(const power_config_t *config, uint32_t minute_of_day, bool battery_low)
{
    uint32_t seconds = config->interval_seconds;
    if (config->night_enabled && minute_of_day < 1440) {
        uint32_t from = config->night_from_minute;
        uint32_t to = config->night_to_minute;
        bool inside = from < to ? minute_of_day >= from && minute_of_day < to : minute_of_day >= from || minute_of_day < to;
        if (inside) seconds = config->night_interval_seconds;
    }
    if (battery_low) seconds *= config->low_interval_factor;
    return power_clamp_interval(config->mode, seconds);
}

static const char *const MODE_WORDS[] = { "off", "light", "deep" };

/* Appends to out at *used; false once it no longer fits. */
static bool append(char *out, size_t size, size_t *used, const char *format, ...) __attribute__((format(printf, 4, 5)));

static bool append(char *out, size_t size, size_t *used, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(out + *used, size - *used, format, arguments);
    va_end(arguments);
    if (length < 0 || (size_t) length >= size - *used) return false;
    *used += (size_t) length;
    return true;
}

/* "a,b" as ["a","b"]: the ids were checked when they were taken. */
static bool append_wake_off(const char *names, char *out, size_t size, size_t *used)
{
    bool fits = append(out, size, used, ",\"wake_off\":[");
    for (const char *name = names; fits && *name; ) {
        int length = (int) strcspn(name, ",");
        fits = append(out, size, used, "%s\"%.*s\"", name == names ? "" : ",", length, name);
        name += length + (name[length] == ',');
    }
    return fits && append(out, size, used, "]");
}

static bool append_key(const power_config_t *config, power_key_t key, char *out, size_t size, size_t *used)
{
    switch (key) {
    case POWER_KEY_SLEEP: return append(out, size, used, ",\"sleep\":\"%s\"", MODE_WORDS[config->mode]);
    case POWER_KEY_INTERVAL: return append(out, size, used, ",\"interval_s\":%u", (unsigned) config->interval_seconds);
    case POWER_KEY_EVERY: return append(out, size, used, ",\"battery_every\":%u", (unsigned) config->battery_every);
    case POWER_KEY_CHANGE_ONLY: return append(out, size, used, ",\"change_only\":%s", config->change_only ? "true" : "false");
    case POWER_KEY_UPDATE_CHECK: return append(out, size, used, ",\"update_check_s\":%u", (unsigned) config->update_check_seconds);
    case POWER_KEY_NIGHT:
        if (!config->night_enabled) return true;
        return append(out, size, used, ",\"night\":{\"from\":\"%02u:%02u\",\"to\":\"%02u:%02u\",\"interval_s\":%u}",
                      config->night_from_minute / 60u, config->night_from_minute % 60u, config->night_to_minute / 60u,
                      config->night_to_minute % 60u, (unsigned) config->night_interval_seconds);
    case POWER_KEY_LOW:
        return append(out, size, used, ",\"low\":{\"pct\":%u,\"interval_x\":%u}", config->low_percent, config->low_interval_factor);
    case POWER_KEY_CRITICAL: return append(out, size, used, ",\"crit\":{\"pct\":%u}", config->critical_percent);
    case POWER_KEY_WAKE_OFF: return append_wake_off(config->wake_off, out, size, used);
    case POWER_KEY_COUNT: break;
    }
    return true;
}

bool power_config_json(const power_config_t *config, bool only_stamped, char *out, size_t size)
{
    size_t used = 0;
    bool fits = size > 0 && append(out, size, &used, "{\"rev\":%u", (unsigned) config->revision);
    for (int key = 0; fits && key < POWER_KEY_COUNT; key++)
        if (!only_stamped || config->stamps[key].origin) fits = append_key(config, (power_key_t) key, out, size, &used);
    bool first = true;
    for (int key = 0; fits && key < POWER_KEY_COUNT; key++) {
        if (!config->stamps[key].origin) continue;
        fits = append(out, size, &used, "%s\"%s\":\"%c%u\"", first ? ",\"~s\":{" : ",", KEY_NAMES[key], config->stamps[key].origin,
                      config->stamps[key].counter);
        first = false;
    }
    fits = fits && (first || append(out, size, &used, "}")) && append(out, size, &used, "}");
    if (!fits && size) out[0] = '\0';
    return fits;
}
