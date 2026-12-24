/* @req DEV-42 @req HW-172 */
#include "panel_outputs.h"

#include <stdio.h>
#include <string.h>

#include "esp_system.h"

#if BOARD_IO_OUT_BUZZER_LINKED
#include "board_io_buzzer.h"
/* What a command's members are read for: the output's kind where a buzzer can be declared, else whether it is the LED, so an
 * image without the buzzer compiles the reader it always had. */
typedef board_io_out_kind_t member_kind_t;
#define MEMBER_KIND(entry) ((entry)->kind)
#define MEMBER_IS_LED(kind) BOARD_IO_OUT_IS_LED(kind)
#else
typedef bool member_kind_t;
#define MEMBER_KIND(entry) BOARD_IO_OUT_IS_LED((entry)->kind)
#define MEMBER_IS_LED(kind) (kind)
#endif

#define IMAGE_VERSION 1
#define PWM_CHANNELS_PER_LED 3
#define COLOUR_MAX 255
#define NESTING_MAX 8

/* What the NVS keeps: the commanded state of every output, and the entries it belongs to. */
typedef struct {
    uint8_t               version, count;
    uint32_t              signature;
    panel_outputs_state_t state[BOARD_IO_OUT_MAX];
} image_t;

panel_outputs_cause_t panel_outputs_cause(int reset_reason, bool restart_planned)
{
    switch (reset_reason) {
    case ESP_RST_POWERON:
        return PANEL_OUTPUTS_CAUSE_POWER_ON;
    case ESP_RST_DEEPSLEEP:
        return PANEL_OUTPUTS_CAUSE_DEEP_SLEEP;
    case ESP_RST_SW:
        return restart_planned ? PANEL_OUTPUTS_CAUSE_PLANNED : PANEL_OUTPUTS_CAUSE_FAULT;
    default:
        return PANEL_OUTPUTS_CAUSE_FAULT;
    }
}

static bool state_equal(const panel_outputs_state_t *first, const panel_outputs_state_t *second)
{
    return first->on == second->on && first->red == second->red && first->green == second->green
           && first->blue == second->blue && first->brightness == second->brightness;
}

static panel_outputs_state_t state_dark(void)
{
    return (panel_outputs_state_t) {.on = false, .red = COLOUR_MAX, .green = COLOUR_MAX, .blue = COLOUR_MAX, .brightness = COLOUR_MAX};
}

/* One colour at the state's brightness, 0..COLOUR_MAX; 0 while the LED is off. */
static unsigned colour_of(const panel_outputs_state_t *state, int slot)
{
    unsigned colour = slot == 0 ? state->red : slot == 1 ? state->green : state->blue;
    return state->on ? (colour * state->brightness + COLOUR_MAX / 2) / COLOUR_MAX : 0;
}

/* LEDC duty 0..PWM_FULL for one colour at the entry's active level: a pin that is on at a low level takes the complement. */
static uint32_t duty_of(const board_io_out_t *entry, const panel_outputs_state_t *state, int slot)
{
    unsigned value = colour_of(state, slot);
    unsigned active = value == COLOUR_MAX ? PANEL_OUTPUTS_PWM_FULL : value;
    return entry->level ? active : PANEL_OUTPUTS_PWM_FULL - active;
}

static int relay_level(const board_io_out_t *entry, const panel_outputs_state_t *state)
{
    return state->on == (entry->level == 1) ? 1 : 0;
}

/* The pins show the output's state: a relay's level, an RGB LED's three duties, a WS2812's colour, a buzzer's tone. `first` is the first drive:
 * each level is set while its pin is still an input, then the pin turns to an output (or a PWM channel takes it). */
static void pins_drive(const panel_outputs_t *outputs, const panel_outputs_output_t *output, bool first)
{
    const panel_outputs_io_t *io = outputs->io;
#if BOARD_IO_OUT_BUZZER_LINKED
    if (output->entry.kind == BOARD_IO_OUT_BUZZER) {
        io->sound(io->context, output->entry.pins[0], output->entry.level, output->state.on ? output->frequency : 0);
        return;
    }
#endif
#if BOARD_IO_OUT_WS2812_LINKED
    if (output->entry.kind == BOARD_IO_OUT_PIXEL) {
        uint8_t colour[PWM_CHANNELS_PER_LED];
        for (int slot = 0; slot < PWM_CHANNELS_PER_LED; slot++) {
            colour[slot] = (uint8_t) colour_of(&output->state, slot);
        }
        io->pixel_show(io->context, output->entry.pins[0], colour);
        return;
    }
#endif
    if (output->entry.kind == BOARD_IO_OUT_RELAY) {
        io->pin_level(io->context, output->entry.pins[0], relay_level(&output->entry, &output->state));
        if (first) {
            io->pin_output(io->context, output->entry.pins[0]);
        }
        return;
    }
    for (int slot = 0; slot < PWM_CHANNELS_PER_LED; slot++) {
        uint32_t duty = duty_of(&output->entry, &output->state, slot);
        int channel = output->first_channel + slot, pin = output->entry.pins[slot];
        if (!first) {
            io->pwm_duty(io->context, channel, duty);
            continue;
        }
        io->pin_level(io->context, pin, duty * 2 >= PANEL_OUTPUTS_PWM_FULL);
        if (!io->pwm_attach(io->context, channel, pin, duty)) {
            io->pin_output(io->context, pin);
        }
    }
}

static uint32_t signature_of(const panel_outputs_t *outputs)
{
    uint32_t hash = 2166136261u;
    for (int index = 0; index < outputs->count; index++) {
        const board_io_out_t *entry = &outputs->output[index].entry;
        int fields[] = {entry->kind, entry->pins[0], entry->pins[1], entry->pins[2], entry->level};
        for (size_t at = 0; at < sizeof fields / sizeof fields[0]; at++) {
            hash = (hash ^ (uint32_t) fields[at]) * 16777619u;
        }
    }
    return hash;
}

static bool restores(const panel_outputs_output_t *output)
{
    return output->entry.boot == BOARD_IO_OUT_BOOT_RESTORE;
}

/* The state output `index` starts in, and why it is off where it is off. `image` is NULL when there is none to restore. */
static void start_decide(panel_outputs_output_t *output, int index, panel_outputs_cause_t cause, bool battery_low,
                         const image_t *image)
{
    output->state = state_dark();
    output->start = PANEL_OUTPUTS_START_OFF;
    output->why = PANEL_OUTPUTS_WHY_NONE;
    if (output->entry.boot_unknown) {
        output->why = PANEL_OUTPUTS_WHY_BAD_POLICY;
    } else if (output->entry.boot == BOARD_IO_OUT_BOOT_OFF) {
        return;
    } else if (restores(output) && cause == PANEL_OUTPUTS_CAUSE_FAULT) {
        output->why = PANEL_OUTPUTS_WHY_CRASH;
    } else if (battery_low) {
        output->why = PANEL_OUTPUTS_WHY_BATTERY;
    } else if (!restores(output)) {
        output->state.on = true;
        output->start = PANEL_OUTPUTS_START_ON;
    } else if (image) {
        output->state = image->state[index];
        output->start = PANEL_OUTPUTS_START_RESTORED;
    }
}

static bool image_read(panel_outputs_t *outputs, image_t *image)
{
    return outputs->io->store_read(outputs->io->context, image, sizeof *image) && image->version == IMAGE_VERSION
           && image->count == outputs->count && image->signature == outputs->signature;
}

int panel_outputs_start(panel_outputs_t *outputs, const panel_outputs_io_t *io, const char *text,
                        panel_outputs_cause_t cause, int first_pwm_channel, int64_t now_ms)
{
    board_io_out_t entries[BOARD_IO_OUT_MAX];
    int count = board_io_out_parse(text, entries);
    memset(outputs, 0, sizeof *outputs);
    if (count < 0) {
        return -1;
    }
    outputs->io = io;
    outputs->count = count;
    int channel = first_pwm_channel;
    bool wants_battery = false, wants_image = false;
    for (int index = 0; index < count; index++) {
        panel_outputs_output_t *output = &outputs->output[index];
        output->entry = entries[index];
        board_io_out_name(entries, index, output->name);
        output->first_channel = (int8_t) (entries[index].kind == BOARD_IO_OUT_RGB ? channel : -1);
        channel += entries[index].kind == BOARD_IO_OUT_RGB ? PWM_CHANNELS_PER_LED : 0;
        outputs->counters.bad_policy += entries[index].boot_unknown;
        wants_battery |= entries[index].boot != BOARD_IO_OUT_BOOT_OFF && !entries[index].boot_unknown;
        wants_image |= entries[index].boot == BOARD_IO_OUT_BOOT_RESTORE && !entries[index].boot_unknown;
    }
    outputs->signature = signature_of(outputs);
    bool battery_low = wants_battery && io->battery_low(io->context);
    image_t image;
    bool have_image = wants_image && image_read(outputs, &image);   /* read after a fault too: it is what the image must stop saying */
    for (int index = 0; index < count; index++) {
        panel_outputs_output_t *output = &outputs->output[index];
        start_decide(output, index, cause, battery_low, have_image ? &image : NULL);
        output->target = output->state;
        output->stored = have_image && restores(output) ? image.state[index] : output->state;
        output->changed_ms = now_ms;
        pins_drive(outputs, output, true);
    }
    outputs->written_ms = now_ms - PANEL_OUTPUTS_WRITE_INTERVAL_MS;
    return count;
}

/* An output's state moves to `state`: the pins first, then the word that something changed. */
static void output_set(panel_outputs_t *outputs, panel_outputs_output_t *output, const panel_outputs_state_t *state, int64_t now_ms)
{
    output->state = *state;
    output->changed_ms = now_ms;
    pins_drive(outputs, output, false);
    if (outputs->io->changed) {
        outputs->io->changed(outputs->io->context);
    }
}

typedef struct {
    bool    has_on, on, has_colour, has_brightness;
    uint8_t colour[3], brightness;
#if BOARD_IO_OUT_BUZZER_LINKED
    bool     has_frequency, has_length;
    uint16_t frequency, length_ms;
#endif
} command_t;

static const char *space_skip(const char *at)
{
    while (*at == ' ' || *at == '\t' || *at == '\n' || *at == '\r') {
        at++;
    }
    return at;
}

/* An unsigned integer of at most three digits at *at, no sign, fraction or exponent; false when out of 0..255. */
static bool byte_read(const char **at, uint8_t *value)
{
    const char *text = space_skip(*at);
    int number = 0, digits = 0;
    for (; text[0] >= '0' && text[0] <= '9'; text++, digits++) {
        number = number * 10 + (text[0] - '0');
        if (digits == 3) {
            return false;
        }
    }
    if (digits == 0 || number > COLOUR_MAX || (digits > 1 && text[-digits] == '0')) {
        return false;
    }
    *value = (uint8_t) number;
    *at = text;
    return true;
}

#if BOARD_IO_OUT_BUZZER_LINKED
/* A whole number in minimum..maximum at *at: digits only, no leading zero, at most five. */
static bool count_read(const char **at, unsigned minimum, unsigned maximum, uint16_t *value)
{
    const char *start = space_skip(*at), *text = start;
    unsigned number = 0;
    while (*text >= '0' && *text <= '9' && text - start < 5) {
        number = number * 10 + (unsigned) (*text++ - '0');
    }
    if (text == start || (*start == '0' && text - start > 1) || (*text >= '0' && *text <= '9') || number < minimum || number > maximum) {
        return false;
    }
    *value = (uint16_t) number;
    *at = text;
    return true;
}
#endif

static bool literal_read(const char **at, const char *word)
{
    size_t length = strlen(word);
    if (strncmp(*at, word, length) != 0) {
        return false;
    }
    *at += length;
    return true;
}

/* A string at *at, escapes stepped over; its contents go to `out` (cut at `size`) when given. */
static bool string_read(const char **at, char *out, size_t size)
{
    const char *text = *at;
    size_t used = 0;
    if (*text++ != '"') {
        return false;
    }
    for (; *text != '"'; text++) {
        if (!*text) {
            return false;
        }
        if (*text == '\\' && !*++text) {
            return false;
        }
        if (out && used + 1 < size) {
            out[used++] = *text;
        }
    }
    if (out) {
        out[used] = '\0';
    }
    *at = text + 1;
    return true;
}

/* Any JSON value, stepped over: a member the command does not know. */
static bool value_skip(const char **at, int depth)
{
    const char *text = space_skip(*at);
    if (depth > NESTING_MAX || !*text) {
        return false;
    }
    if (*text == '"') {
        *at = text;
        return string_read(at, NULL, 0);
    }
    if (*text == '{' || *text == '[') {
        char close = *text == '{' ? '}' : ']';
        text = space_skip(text + 1);
        while (*text != close) {
            if (close == '}' && (!string_read(&text, NULL, 0) || *(text = space_skip(text)) != ':')) {
                return false;
            }
            text += close == '}';
            if (!value_skip(&text, depth + 1)) {
                return false;
            }
            text = space_skip(text);
            if (*text == ',') {
                text = space_skip(text + 1);
            } else if (*text != close) {
                return false;
            }
        }
        *at = text + 1;
        return true;
    }
    size_t length = strcspn(text, ",]} \t\r\n");
    *at = text + length;
    return length > 0;
}

/* `[r,g,b]` at *at. */
static bool colour_read(const char **at, uint8_t colour[3])
{
    const char *text = space_skip(*at);
    if (*text++ != '[') {
        return false;
    }
    for (int slot = 0; slot < 3; slot++) {
        if (!byte_read(&text, &colour[slot]) || *(text = space_skip(text)) != (slot == 2 ? ']' : ',')) {
            return false;
        }
        text++;
    }
    *at = text;
    return true;
}

/* One member's value into `command`: false when a member this output knows has the wrong type or a value out of range. */
static bool member_read(const char *key, const char **at, command_t *command, member_kind_t kind)
{
    const char *text = space_skip(*at);
    bool known = true, ok = true, is_led = MEMBER_IS_LED(kind);
    if (!strcmp(key, "on")) {
        command->has_on = true;
        command->on = literal_read(&text, "true");
        ok = command->on || literal_read(&text, "false");
    } else if (is_led && !strcmp(key, "rgb")) {
        command->has_colour = true;
        ok = colour_read(&text, command->colour);
    } else if (is_led && !strcmp(key, "br")) {
        command->has_brightness = true;
        ok = byte_read(&text, &command->brightness);
#if BOARD_IO_OUT_BUZZER_LINKED
    } else if (kind == BOARD_IO_OUT_BUZZER && !strcmp(key, "hz")) {
        command->has_frequency = true;
        ok = count_read(&text, BOARD_IO_BUZZER_HZ_MIN, BOARD_IO_BUZZER_HZ_MAX, &command->frequency);
    } else if (kind == BOARD_IO_OUT_BUZZER && !strcmp(key, "ms")) {
        command->has_length = true;
        ok = count_read(&text, 1, PANEL_OUTPUTS_TONE_MS_MAX, &command->length_ms);
#endif
    } else {
        known = false;
    }
    if (known) {
        *at = text;
        return ok;
    }
    return value_skip(at, 0);
}

/* Whether the command holds a member some output takes. */
static bool command_named(const command_t *command)
{
#if BOARD_IO_OUT_BUZZER_LINKED
    return command->has_on || command->has_colour || command->has_brightness || command->has_frequency || command->has_length;
#else
    return command->has_on || command->has_colour || command->has_brightness;
#endif
}

/* A command object; false for anything but one whole object with at least one member this output knows. */
static bool command_parse(const char *json, member_kind_t kind, command_t *command)
{
    const char *text = space_skip(json);
    memset(command, 0, sizeof *command);
    if (*text++ != '{') {
        return false;
    }
    for (text = space_skip(text); *text != '}'; text = space_skip(text)) {
        char key[8];
        if (!string_read(&text, key, sizeof key) || *(text = space_skip(text)) != ':') {
            return false;
        }
        text++;
        if (!member_read(key, &text, command, kind)) {
            return false;
        }
        text = space_skip(text);
        if (*text == ',') {
            text++;
        } else if (*text != '}') {
            return false;
        }
    }
    return !*space_skip(text + 1) && command_named(command);
}

static panel_outputs_output_t *output_named(panel_outputs_t *outputs, const char *name)
{
    for (int index = 0; name && index < outputs->count; index++) {
        if (!strcmp(outputs->output[index].name, name)) {
            return &outputs->output[index];
        }
    }
    return NULL;
}

#if BOARD_IO_OUT_BUZZER_LINKED
/* A buzzer sounds at once, for the command's length, unless the command says off; a new command replaces the tone. */
static void buzzer_command(panel_outputs_t *outputs, panel_outputs_output_t *output, const command_t *command, int64_t now_ms)
{
    panel_outputs_state_t target = output->state;
    target.on = !command->has_on || command->on;
    output->frequency = command->has_frequency ? command->frequency : PANEL_OUTPUTS_TONE_HZ;
    output->silent_ms = now_ms + (command->has_length ? command->length_ms : PANEL_OUTPUTS_TONE_MS);
    output->target = target;
    output_set(outputs, output, &target, now_ms);
}
#endif

panel_outputs_result_t panel_outputs_command(panel_outputs_t *outputs, const char *name, const char *json, bool retained,
                                             int64_t now_ms)
{
    panel_outputs_output_t *output = output_named(outputs, name);
    command_t command;
    if (retained) {
        outputs->counters.retained++;
        return PANEL_OUTPUTS_RETAINED;
    }
    if (!output) {
        outputs->counters.unknown_name++;
        return PANEL_OUTPUTS_UNKNOWN_NAME;
    }
    if (!json || !command_parse(json, MEMBER_KIND(&output->entry), &command)) {
        outputs->counters.bad_command++;
        return PANEL_OUTPUTS_BAD;
    }
#if BOARD_IO_OUT_BUZZER_LINKED
    if (output->entry.kind == BOARD_IO_OUT_BUZZER) {
        buzzer_command(outputs, output, &command, now_ms);
        return PANEL_OUTPUTS_APPLIED;
    }
#endif
    panel_outputs_state_t target = output->target;
    target.on = command.has_on ? command.on : target.on;
    if (command.has_colour) {
        target.red = command.colour[0], target.green = command.colour[1], target.blue = command.colour[2];
    }
    target.brightness = command.has_brightness ? command.brightness : target.brightness;
    output->target = target;
    if (output->entry.kind == BOARD_IO_OUT_RELAY && !state_equal(&target, &output->state)
        && now_ms - output->changed_ms < PANEL_OUTPUTS_RELAY_INTERVAL_MS) {
        outputs->counters.rate_limited++;
        return PANEL_OUTPUTS_DEFERRED;
    }
    if (!state_equal(&target, &output->state)) {
        output_set(outputs, output, &target, now_ms);
    }
    return PANEL_OUTPUTS_APPLIED;
}

static bool image_pending(const panel_outputs_t *outputs)
{
    for (int index = 0; index < outputs->count; index++) {
        if (restores(&outputs->output[index]) && !state_equal(&outputs->output[index].target, &outputs->output[index].stored)) {
            return true;
        }
    }
    return false;
}

static void image_write(panel_outputs_t *outputs, int64_t now_ms)
{
    image_t image = {.version = IMAGE_VERSION, .count = (uint8_t) outputs->count, .signature = outputs->signature};
    for (int index = 0; index < outputs->count; index++) {
        const panel_outputs_output_t *output = &outputs->output[index];
        image.state[index] = restores(output) ? output->target : output->stored;
    }
    outputs->written_ms = now_ms;
    if (!outputs->io->store_write(outputs->io->context, &image, sizeof image)) {
        return;
    }
    for (int index = 0; index < outputs->count; index++) {
        outputs->output[index].stored = image.state[index];
    }
}

/* The shorter of two waits; -1 stands for none. */
static int64_t wait_least(int64_t first, int64_t second)
{
    return first < 0 || (second >= 0 && second < first) ? second : first;
}

int64_t panel_outputs_poll(panel_outputs_t *outputs, int64_t now_ms)
{
    int64_t wait = -1;
    for (int index = 0; index < outputs->count; index++) {
        panel_outputs_output_t *output = &outputs->output[index];
        int64_t due = output->changed_ms + PANEL_OUTPUTS_RELAY_INTERVAL_MS;
#if BOARD_IO_OUT_BUZZER_LINKED
        if (output->entry.kind == BOARD_IO_OUT_BUZZER) {
            if (output->state.on && now_ms >= output->silent_ms) {
                output->target.on = false;   /* the tone ends when its length is spent */
                panel_outputs_state_t silent = output->target;
                output_set(outputs, output, &silent, now_ms);
            } else if (output->state.on) {
                wait = wait_least(wait, output->silent_ms - now_ms);
            }
            continue;
        }
#endif
        if (state_equal(&output->target, &output->state)) {
            continue;
        }
        if (now_ms >= due) {
            panel_outputs_state_t target = output->target;
            output_set(outputs, output, &target, now_ms);
        } else {
            wait = wait_least(wait, due - now_ms);
        }
    }
    if (image_pending(outputs)) {
        int64_t due = outputs->written_ms + PANEL_OUTPUTS_WRITE_INTERVAL_MS;
        if (now_ms >= due) {
            image_write(outputs, now_ms);
        } else {
            wait = wait_least(wait, due - now_ms);
        }
    }
    return wait;
}

void panel_outputs_flush(panel_outputs_t *outputs, int64_t now_ms)
{
    if (image_pending(outputs)) {
        image_write(outputs, now_ms);
    }
}

static const char *start_word(const panel_outputs_output_t *output)
{
    return output->start == PANEL_OUTPUTS_START_ON ? "on" : output->start == PANEL_OUTPUTS_START_RESTORED ? "restored" : "off";
}

static const char *why_word(const panel_outputs_output_t *output)
{
    return output->why == PANEL_OUTPUTS_WHY_CRASH ? "crash" : output->why == PANEL_OUTPUTS_WHY_BATTERY ? "battery"
           : output->why == PANEL_OUTPUTS_WHY_BAD_POLICY ? "bad_policy" : NULL;
}

#if BOARD_IO_OUT_BUZZER_LINKED
#define KIND_WORD(entry) ((entry)->kind == BOARD_IO_OUT_BUZZER ? "buzzer" : BOARD_IO_OUT_IS_LED((entry)->kind) ? "rgb" : "relay")
#else
#define KIND_WORD(entry) (BOARD_IO_OUT_IS_LED((entry)->kind) ? "rgb" : "relay")
#endif

int panel_outputs_report(const panel_outputs_t *outputs, char *out, size_t size)
{
    size_t used = 0;
#define PUT(...) (used += (size_t) snprintf(out + (used < size ? used : size), used < size ? size - used : 0, __VA_ARGS__))
    if (outputs->count == 0) {
        return -1;
    }
    PUT("{\"v\":1,\"out\":{");
    for (int index = 0; index < outputs->count; index++) {
        const panel_outputs_output_t *output = &outputs->output[index];
        const panel_outputs_state_t *state = &output->state;
        PUT("%s\"%s\":{\"k\":\"%s\",\"on\":%s", index ? "," : "", output->name,
            KIND_WORD(&output->entry), state->on ? "true" : "false");
        if (BOARD_IO_OUT_IS_LED(output->entry.kind)) {
            PUT(",\"rgb\":[%u,%u,%u],\"br\":%u", state->red, state->green, state->blue, state->brightness);
        }
        PUT(",\"boot\":\"%s\",\"start\":\"%s\"", board_io_out_boot_word(output->entry.boot), start_word(output));
        if (why_word(output)) {
            PUT(",\"why\":\"%s\"", why_word(output));
        }
        PUT("}");
    }
    PUT("}");
    const panel_outputs_counters_t *counters = &outputs->counters;
    if (counters->retained || counters->unknown_name || counters->bad_command || counters->rate_limited || counters->bad_policy) {
        PUT(",\"ign\":{\"retained\":%u,\"name\":%u,\"bad\":%u,\"rate\":%u,\"policy\":%u}", (unsigned) counters->retained,
            (unsigned) counters->unknown_name, (unsigned) counters->bad_command, (unsigned) counters->rate_limited,
            (unsigned) counters->bad_policy);
    }
    PUT("}");
#undef PUT
    return used < size ? (int) used : -1;
}
