/* The button listen step: it drives nothing, and what it finds is agreement for a board's buttons, never evidence against one. */
/* @req HW-117 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "logic.h"
#include "probe.h"

#define LISTEN_PIN_LIMIT      49
#define LISTEN_DEFAULT_MS     10000
#define LISTEN_MIN_MS         500
#define LISTEN_MAX_MS         60000
#define LISTEN_SETTLE_MS      30
#define LISTEN_DEBOUNCE_MS    20
#define LISTEN_ENCODER_GAP_MS 100
#define LISTEN_PAIRS_MAX      4
#define STRAP_PIN             0
#define LISTENING(request, pin) ((request)->pins >> (pin) & 1ULL)

typedef struct {
    uint64_t pins;
    int duration_ms;
} listen_request_t;

typedef struct {
    int pin, at_ms;
} listen_edge_t;

typedef struct {
    uint64_t changed;
    int pairs[LISTEN_PAIRS_MAX][2], pair_count;
    listen_edge_t recent[2];
} listen_result_t;

static int listen_now_ms(void)
{
    return (int) (xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static int listen_pin_list(uint64_t mask, int *pins)
{
    int count = 0;
    for (int pin = 0; pin < LISTEN_PIN_LIMIT; pin++) {
        if (mask >> pin & 1ULL) {
            pins[count++] = pin;
        }
    }
    return count;
}

static bool listen_pins_parse(listen_request_t *request, char *value)
{
    if (!strcmp(value, "auto")) {
        for (int pin = 0; pin < LISTEN_PIN_LIMIT; pin++) {
            if (!probe_pin_is_dangerous(pin) && !probe_pin_struck(pin)) {
                request->pins |= 1ULL << pin;
            }
        }
        return true;
    }
    char *save = NULL;
    for (char *item = strtok_r(value, ",", &save); item; item = strtok_r(NULL, ",", &save)) {
        int pin;
        if (!probe_pin_number(item, &pin) || pin >= LISTEN_PIN_LIMIT) {
            return false;
        }
        request->pins |= 1ULL << pin;
    }
    return true;
}

static bool listen_word(void *target, const char *key, char *value)
{
    listen_request_t *request = target;
    if (!strcmp(key, "pins")) {
        return listen_pins_parse(request, value);
    }
    request->duration_ms = atoi(value);
    return !strcmp(key, "ms") && request->duration_ms >= LISTEN_MIN_MS && request->duration_ms <= LISTEN_MAX_MS;
}

static void listen_pair_add(listen_result_t *result, int first, int second)
{
    int low = first < second ? first : second, high = first < second ? second : first;
    for (int pair = 0; pair < result->pair_count; pair++) {
        if (result->pairs[pair][0] == low && result->pairs[pair][1] == high) {
            return;
        }
    }
    if (result->pair_count < LISTEN_PAIRS_MAX) {
        result->pairs[result->pair_count][0] = low;
        result->pairs[result->pair_count++][1] = high;
    }
}

/* Three edges in turn on the same two pins, close together: a label for the report, not a claim. */
static void listen_note_edge(listen_result_t *result, int pin, int level, int at_ms)
{
    probe_emitf("{\"t\":\"press\",\"pin\":%d,\"level\":%d,\"ms\":%d%s}", pin, level, at_ms, pin == STRAP_PIN ? ",\"strap\":true" : "");
    result->changed |= 1ULL << pin;
    const listen_edge_t *first = &result->recent[0], *second = &result->recent[1];
    if (first->pin == pin && second->pin != pin && at_ms - second->at_ms <= LISTEN_ENCODER_GAP_MS
        && second->at_ms - first->at_ms <= LISTEN_ENCODER_GAP_MS) {
        listen_pair_add(result, pin, second->pin);
    }
    result->recent[0] = result->recent[1];
    result->recent[1] = (listen_edge_t) {pin, at_ms};
}

/* An unsteady pin is dropped at the settle (an input-only pin has no pull to rest on); `rest` is each kept pin's level. */
static void listen_settle(listen_request_t *request, int *rest)
{
    for (int pin = 0; pin < LISTEN_PIN_LIMIT; pin++) {
        rest[pin] = -1;
        if (LISTENING(request, pin)) {
            gpio_config_t config = {.pin_bit_mask = 1ULL << pin, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
            gpio_config(&config);
        }
    }
    for (int end = listen_now_ms() + LISTEN_SETTLE_MS; listen_now_ms() < end; vTaskDelay(1)) {
        for (int pin = 0; pin < LISTEN_PIN_LIMIT; pin++) {
            int level = LISTENING(request, pin) ? gpio_get_level(pin) : -1;
            if (level >= 0 && rest[pin] >= 0 && level != rest[pin]) {
                request->pins &= ~(1ULL << pin);
                probe_release_one(pin);
            }
            rest[pin] = level;
        }
    }
}

/* A change counts once its new level has held LISTEN_DEBOUNCE_MS, and is stamped when it began. */
static void listen_watch(const listen_request_t *request, int *rest, int start, listen_result_t *result)
{
    int since[LISTEN_PIN_LIMIT];
    memset(since, -1, sizeof since);
    for (int now = listen_now_ms(); now - start < request->duration_ms; now = listen_now_ms()) {
        for (int pin = 0; pin < LISTEN_PIN_LIMIT; pin++) {
            int level = LISTENING(request, pin) ? gpio_get_level(pin) : rest[pin];
            since[pin] = level == rest[pin] ? -1 : since[pin] < 0 ? now : since[pin];
            if (since[pin] >= 0 && now - since[pin] >= LISTEN_DEBOUNCE_MS) {
                rest[pin] = level;
                listen_note_edge(result, pin, level, since[pin] - start);
                since[pin] = -1;
            }
        }
        vTaskDelay(1);
    }
}

static void listen_report(const listen_request_t *request, const listen_result_t *result, int elapsed_ms)
{
    int pins[LISTEN_PIN_LIMIT], pressed[LISTEN_PIN_LIMIT];
    char pin_text[160], pressed_text[160], pair_text[48] = "";
    pl_join_ints(pin_text, sizeof pin_text, pins, listen_pin_list(request->pins, pins));
    int pressed_count = listen_pin_list(result->changed, pressed);
    pl_join_ints(pressed_text, sizeof pressed_text, pressed, pressed_count);
    for (int pair = 0, used = 0; pair < result->pair_count; pair++) {
        used += snprintf(pair_text + used, sizeof pair_text - (size_t) used, "%s[%d,%d]", pair ? "," : "",
                         result->pairs[pair][0], result->pairs[pair][1]);
    }
    probe_emitf("{\"t\":\"listen\",\"pins\":[%s],\"pressed\":[%s],\"encoder\":[%s],\"ms\":%d}",
                pin_text, pressed_text, pair_text, elapsed_ms);
    char found[170] = "null";
    if (pressed_count) {
        snprintf(found, sizeof found, "\"%s\"", pressed_text);
    }
    probe_emitf("{\"t\":\"tid\",\"tech\":\"B\",\"fired\":%s,\"found\":%s,\"ms\":%d}", pressed_count ? "true" : "false", found, elapsed_ms);
}

void probe_listen_command(char *words)
{
    listen_request_t request = {.duration_ms = LISTEN_DEFAULT_MS};
    if (!probe_words_parse(words, listen_word, &request) || request.pins == 0) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: listen pins=auto|G,G,... [ms=%d-%d]\"}", LISTEN_MIN_MS, LISTEN_MAX_MS);
        return;
    }
    if (probe_panel_is_up()) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"a panel is up - run: panel off\"}");
        return;
    }
    for (int pin = 0; pin < LISTEN_PIN_LIMIT; pin++) {
        if (LISTENING(&request, pin) && probe_pin_is_dangerous(pin)) {
            probe_emitf("{\"t\":\"err\",\"msg\":\"listen refused: GPIO %d is reserved, held or not a GPIO\",\"pin\":%d}", pin, pin);
            return;
        }
    }
    int start = listen_now_ms();
    listen_result_t result = {0};
    int rest[LISTEN_PIN_LIMIT];
    listen_settle(&request, rest);
    listen_watch(&request, rest, start, &result);
    for (int pin = 0; pin < LISTEN_PIN_LIMIT; pin++) {
        if (LISTENING(&request, pin)) {
            probe_release_one(pin);
        }
    }
    listen_report(&request, &result, listen_now_ms() - start);
}
