/* @req HW-33 @req UI-100 @req UI-116 @req HW-144 @req HW-260
 *
 * The port's keypad: a board's keys, sampled on every read of LumiLang's key clock. Which scheme they make and what a
 * short or a hold of each means is keyscheme.c's; what a sample is, gesture.c's (gkey_feed); focus, lumilang's. A press that
 * reaches its role also answers a board-settings check that takes a key (panel_confirm_key). A board without key pins may have a touch
 * bar's zones as its keys instead (touch_bar_esp.c), in an image built with it.
 */
#include <stdbool.h>
#include <stdint.h>

#include "esp_log.h"
#include "lvgl.h"

#include "board.h"
#include "control_hand.h"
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
#include "screen_confirm.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "driver/gpio.h"
#include "sdkconfig.h"
#ifdef CONFIG_BOARD_IO_TOUCH_BAR
#define TOUCH_BAR_KEYS 1   /* a key of GPIO -1 is a zone of the bar */
#endif
#endif

static const char *TAG = "keys";

static struct {
    int n;
    int gpio[KS_MAX_KEYS];
    gkey_t key[KS_MAX_KEYS];
    bool eaten[KS_MAX_KEYS];   /* this press woke the panel, so it does nothing */
    ks_t scheme;
    key_hold_t hold;            /* the ten-second hold that opens settings */
    bool knob, touch;
} s_k;

/* Whether a key of this scheme can say back: otherwise the group's leave stop is the way out. */
static bool has_back(void)
{
    for (int i = 0; i < s_k.n; i++) {
        if (ks_role(s_k.scheme.scheme, i, GKEY_SHORT) == KR_BACK || ks_role(s_k.scheme.scheme, i, GKEY_LONG) == KR_BACK) return true;
    }
    return false;
}

/* What a key sample does: wakes the panel, or acts by its role. */
static void act(int k, gkey_event_t e)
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
    if (r == KR_NONE || s_k.eaten[k]) return;
    panel_confirm_key();   /* @req HW-144 */
    hand_key_note(lv_tick_get());   /* @req SEC-63 */
    if (display_test_key(r, has_back())) return;   /* @req UI-118 */
    if (r == KR_BACK && lumilang_focus_back()) return;
    if (r == KR_BACK || r == KR_HOME) {
        panel_gesture_verb(r == KR_BACK ? NAVBAR_V_BACK : NAVBAR_V_HOME);
        return;
    }
    lumilang_focus_key(r);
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

static bool key_held(int key_index)
{
#ifdef TOUCH_BAR_KEYS
    if (s_k.gpio[key_index] < 0) return touch_bar_held(key_index);
#endif
    return board_key_held(s_k.gpio[key_index]);
}

/* What the knob turned since the last read: it wakes the panel, or turns a value or the focus. */
static void turn(uint32_t now)
{
    int clicks = BOARD_KNOB && s_k.knob ? board_knob_clicks() : 0;
    if (!BOARD_KNOB || !clicks) return;
    power_key_activity();
    if (!panel_idle_key()) return;   /* the turn that woke the panel does nothing */
    hand_key_note(now);
    if (!display_test_key(clicks > 0 ? KR_NEXT : KR_PREV, has_back())) lumilang_focus_turn(clicks);
}

static void read_cb(void)
{
    uint32_t now = lv_tick_get();
    gkey_event_t event[KS_MAX_KEYS];
    unsigned down = 0;
#ifdef TOUCH_BAR_KEYS
    if (s_k.gpio[0] < 0) touch_bar_poll(now);
#endif
    for (int key_index = 0; key_index < s_k.n; key_index++) {
        event[key_index] = gkey_feed(&s_k.key[key_index], key_held(key_index), now);
        if (s_k.key[key_index].held) down |= 1u << key_index;
    }
    turn(now);   /* before a press that came with it: what was turned is what it acts on */
    for (int k = 0; k < s_k.n; k++) act(k, event[k]);
    hold_step(down, now);
}

bool panel_keys_navigate(void)
{
    if (BOARD_KNOB && s_k.scheme.scheme == KS_KNOB) return !s_k.touch;   /* a finger has its gestures, and the press held is back */
    return s_k.scheme.scheme != KS_NONE && s_k.scheme.scheme != KS_SYSTEM;
}

esp_err_t panel_keys_start(const panel_config_t *c)
{
    s_k.n = 0;
    while (s_k.n < KS_MAX_KEYS && c->keys[s_k.n] >= 0) s_k.n++;
#ifdef TOUCH_BAR_KEYS
    if (!s_k.n) s_k.n = touch_bar_open(c);   /* its keys keep GPIO -1 */
#endif
    s_k.touch = c->touch_sda >= 0;
    s_k.knob = BOARD_KNOB && c->knob[0] >= 0 && board_knob_open(c->knob[0], c->knob[1], c->knob[2]) == ESP_OK;
    if (BOARD_KNOB && c->knob[0] >= 0 && !s_k.knob) ESP_LOGW(TAG, "no knob is read on GPIO %d and %d", c->knob[0], c->knob[1]);
    ks_init(&s_k.scheme, BOARD_KNOB && s_k.knob ? ks_pick_knob(s_k.n) : ks_pick(s_k.n, s_k.touch));
    key_hold_init(&s_k.hold, s_k.n);
    if (s_k.scheme.scheme == KS_NONE) {
        if (s_k.n) ESP_LOGW(TAG, "%d keys make no scheme; no keys", s_k.n);
        return ESP_OK;
    }
    for (int k = 0; k < s_k.n; k++) {
        s_k.gpio[k] = c->keys[k];
#ifdef TOUCH_BAR_KEYS
        if (s_k.gpio[0] < 0) {
            s_k.gpio[k] = -1;
            gkey_init(&s_k.key[k], lv_tick_get());
            continue;
        }
#endif
        esp_err_t err = board_key_init(s_k.gpio[k]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "GPIO %d is not a key here (%s); no keys", s_k.gpio[k], esp_err_to_name(err));
            s_k.scheme.scheme = KS_NONE;
            return err;
        }
        gkey_init(&s_k.key[k], lv_tick_get());
    }
    if (!lumilang_keys_start(read_cb)) {
        ESP_LOGE(TAG, "no memory for the keypad; no keys");
        s_k.scheme.scheme = KS_NONE;
        return ESP_ERR_NO_MEM;
    }
    /* A touch board's one key is back and home: no ring and no focus. */
    if (s_k.scheme.scheme != KS_SYSTEM) lumilang_focus_start(!panel_display_is_epd(), has_back());
    if (BOARD_KNOB && s_k.knob) lumilang_focus_knob();
    lumilang_focus_ring_idles(s_k.touch && !panel_display_is_epd());
    ESP_LOGI(TAG, "%d keys%s, scheme %d, first on GPIO %d", s_k.n, BOARD_KNOB && s_k.knob ? " and a knob" : "", (int) s_k.scheme.scheme, s_k.gpio[0]);
    return ESP_OK;
}

/* @req UI-118 */
void panel_input_devices(bool *pointer, int *keypads)
{
    *pointer = lumilang_pointer_reads(0);
    *keypads = s_k.scheme.scheme != KS_NONE;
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
