/* @req HW-33 @req UI-100 @req UI-116
 *
 * The port's keypad: a board's keys, sampled on every keypad read. Which scheme they make and what a
 * short or a hold of each means is keyscheme.c's; what a sample is, gesture.c's (gkey_feed); focus, lumilang's.
 */
#include <stdbool.h>
#include <stdint.h>

#include "esp_log.h"
#include "lvgl.h"

#include "board.h"
#include "display_test.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_input.h"
#include "gesture.h"
#include "keyscheme.h"
#include "navbar.h"
#include "panel.h"
#include "panel_gesture.h"
#include "power_sleep.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "driver/gpio.h"
#endif

static const char *TAG = "keys";

static struct {
    int n;
    int gpio[KS_MAX_KEYS];
    gkey_t key[KS_MAX_KEYS];
    bool eaten[KS_MAX_KEYS];   /* this press woke the panel, so it does nothing */
    ks_t scheme;
    key_hold_t hold;            /* the ten-second hold that opens settings */
    uint32_t sent;             /* the key reported pressed on the last read, released on this one */
} s_k;

/* Whether a key of this scheme can say back: otherwise the group's leave stop is the way out. */
static bool has_back(void)
{
    for (int i = 0; i < s_k.n; i++) {
        if (ks_role(s_k.scheme.scheme, i, GKEY_SHORT) == KR_BACK || ks_role(s_k.scheme.scheme, i, GKEY_LONG) == KR_BACK) return true;
    }
    return false;
}

/* The LVGL key a sample becomes, or 0 when it is handled here or is nothing. */
static uint32_t act(int k, gkey_event_t e)
{
    if (e == GKEY_DOWN) {
        bool is_wake_key = power_wake_key_consumed();   /* first: the press that woke the panel must not open the first-paint gate (UI-13) */
        power_key_activity();   /* @req PWR-1 */
        power_key_answer(is_wake_key);   /* @req PWR-7 */
        s_k.eaten[k] = is_wake_key || !panel_idle_key();   /* the press that woke the panel does nothing */
    }
    if (e != GKEY_NONE) lumilang_focus_hold(e == GKEY_DOWN);
    ks_role_t r = ks_feed(&s_k.scheme, k, e, s_k.key[k].held);
    if (e == GKEY_LONG && key_hold_chording(&s_k.hold, k)) r = KR_NONE;   /* a chord is not two holds */
    if (r == KR_NONE || s_k.eaten[k]) return 0;
    if (display_test_key(r, has_back())) return 0;   /* @req UI-118 */
    if (r == KR_BACK && lumilang_focus_back()) return 0;
    if (r == KR_BACK || r == KR_HOME) {
        panel_gesture_verb(r == KR_BACK ? NAVBAR_V_BACK : NAVBAR_V_HOME);
        return 0;
    }
    return lumilang_focus_key(r);
}

/* After the keys are acted on, so a press that wakes the panel is still eaten; the hold itself is not. */
static void hold_step(unsigned down, uint32_t now)
{
    switch (key_hold_feed(&s_k.hold, down, now)) {
    case KEY_HOLD_HINT:
        navbar_hold_hint(true);
        break;
    case KEY_HOLD_OPEN:
        navbar_hold_hint(false);
        if (!ui_settings_visible()) panel_gesture_verb(NAVBAR_V_SETTINGS);
        break;
    case KEY_HOLD_CANCEL:
        navbar_hold_hint(false);
        break;
    default:
        break;
    }
    if (s_k.hold.counting) panel_idle_key();   /* a held key is a person at the panel */
    if (down) power_key_activity();            /* @req PWR-1: the 20 s window stays open while a key is down */
}

static void read_cb(lv_indev_t *in, lv_indev_data_t *d)
{
    (void) in;
    uint32_t now = lv_tick_get(), send = 0;
    gkey_event_t event[KS_MAX_KEYS];
    unsigned down = 0;
    for (int key_index = 0; key_index < s_k.n; key_index++) {
        event[key_index] = gkey_feed(&s_k.key[key_index], board_key_held(s_k.gpio[key_index]), now);
        if (s_k.key[key_index].held) down |= 1u << key_index;
    }
    for (int k = 0; k < s_k.n; k++) {
        uint32_t key = act(k, event[k]);
        if (key && (send || s_k.sent)) {
            ESP_LOGW(TAG, "key %d dropped: another is still being delivered", k);
        } else if (key) {
            send = key;
        }
    }
    hold_step(down, now);
    d->key = s_k.sent ? s_k.sent : send;
    d->state = !s_k.sent && send ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    s_k.sent = s_k.sent ? 0 : send;
}

bool panel_keys_navigate(void)
{
    return s_k.scheme.scheme != KS_NONE && s_k.scheme.scheme != KS_SYSTEM;
}

esp_err_t panel_keys_start(const panel_config_t *c)
{
    s_k.n = 0;
    while (s_k.n < KS_MAX_KEYS && c->keys[s_k.n] >= 0) s_k.n++;
    ks_init(&s_k.scheme, s_k.n, c->touch_sda >= 0);
    key_hold_init(&s_k.hold, s_k.n);
    if (s_k.scheme.scheme == KS_NONE) {
        if (s_k.n) ESP_LOGW(TAG, "%d keys make no scheme; no keys", s_k.n);
        return ESP_OK;
    }
    for (int k = 0; k < s_k.n; k++) {
        s_k.gpio[k] = c->keys[k];
        esp_err_t err = board_key_init(s_k.gpio[k]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "GPIO %d is not a key here (%s); no keys", s_k.gpio[k], esp_err_to_name(err));
            s_k.scheme.scheme = KS_NONE;
            return err;
        }
        gkey_init(&s_k.key[k], lv_tick_get());
    }
    lv_indev_t *in = lv_indev_create();
    if (in) lv_indev_set_type(in, LV_INDEV_TYPE_KEYPAD);   /* before the group: LVGL keeps one only on a keypad */
    /* A touch board's one key is back and home: no group, so no ring and no focus. */
    if (!in || (s_k.scheme.scheme != KS_SYSTEM && !lumilang_focus_start(in, !panel_display_is_epd(), has_back()))) {
        if (in) lv_indev_delete(in);
        ESP_LOGE(TAG, "no memory for the keypad; no keys");
        s_k.scheme.scheme = KS_NONE;
        return ESP_ERR_NO_MEM;
    }
    lumilang_focus_ring_idles(c->touch_sda >= 0 && !panel_display_is_epd());
    lv_indev_set_read_cb(in, read_cb);
    ESP_LOGI(TAG, "%d keys, scheme %d, first on GPIO %d", s_k.n, (int) s_k.scheme.scheme, s_k.gpio[0]);
    return ESP_OK;
}

/* @req UI-118 */
void panel_input_devices(bool *pointer, int *keypads)
{
    *pointer = false;
    *keypads = 0;
    for (lv_indev_t *device = lv_indev_get_next(NULL); device; device = lv_indev_get_next(device)) {
        lv_indev_type_t type = lv_indev_get_type(device);
        *pointer = *pointer || type == LV_INDEV_TYPE_POINTER;
        *keypads += type == LV_INDEV_TYPE_KEYPAD || type == LV_INDEV_TYPE_ENCODER;
    }
}

#if defined(ESP_PLATFORM) && !PANEL_SIM
/* board.h's key seam on a real board; board_qemu.c and the host tier answer it themselves. */
esp_err_t board_key_init(int gpio)
{
    gpio_config_t io = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT,
                        .pull_up_en = GPIO_PULLUP_ENABLE};
    return gpio_config(&io);
}

bool board_key_held(int gpio)
{
    return gpio_get_level(gpio) == 0;
}
#endif
