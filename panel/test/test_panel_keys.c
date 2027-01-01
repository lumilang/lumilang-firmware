/* @req HW-73 @req HW-144
 * A press of a board's key reaches the board-settings check: panel_keys.c hands each press that reaches its role to panel_confirm_key(),
 * and a press made while the panel was dark does nothing.
 *
 *     cc -Wall -Wextra -Werror -o test_panel_keys test_panel_keys.c ../main/keyscheme.c ../main/gesture.c ../main/wake_source.c -I../main \
 *        -Ikeys_shim -I../../components/board_io/include -I../../plugin/host/shim -I../../lumilang/engine -I../../lumilang/include && ./test_panel_keys
 */
#include <stdio.h>
#include <string.h>

#include "../main/panel_keys.c"

esp_log_level_t host_log_level = ESP_LOG_ERROR;   /* the shim's logger reads it */

static int fails;

static void check(bool ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    fails += !ok;
}

/* ---- what panel_keys.c reaches outside itself ----------------------------------------------------------------- */
static uint32_t s_now;
static bool s_down[KS_MAX_KEYS], s_awake;
static lumilang_keys_read_t s_read;
static int s_answers;   /* presses panel_confirm_key() was handed */
static int s_clicks, s_turned;   /* what the knob has for the next read, and what lumilang was handed */
static bool s_has_knob;
static int s_hand;   /* presses hand_key_note() was handed */

const char *esp_err_to_name(esp_err_t code) { (void) code; return "error"; }
uint32_t lv_tick_get(void) { return s_now; }
esp_err_t board_key_init(int gpio) { (void) gpio; return ESP_OK; }
bool board_key_held(int gpio) { return s_down[gpio]; }
esp_err_t board_knob_open(int a, int b, int edges) { (void) a; (void) b; (void) edges; return s_has_knob ? ESP_OK : ESP_ERR_NOT_SUPPORTED; }
int board_knob_clicks(void) { int clicks = s_clicks; s_clicks = 0; return clicks; }
void lumilang_focus_knob(void) { }
void lumilang_focus_turn(int clicks) { s_turned += clicks; }
bool lumilang_keys_start(lumilang_keys_read_t read) { s_read = read; return true; }
void lumilang_focus_start(bool animate, bool can_back) { (void) animate; (void) can_back; }
void lumilang_focus_ring_idles(bool on) { (void) on; }
void lumilang_focus_hold(bool held) { (void) held; }
bool lumilang_focus_back(void) { return false; }
static ks_role_t s_role;
uint32_t lumilang_focus_key(lumilang_key_role_t role) { s_role = role; return 0; }
bool lumilang_pointer_reads(uint32_t period_ms) { (void) period_ms; return false; }
bool panel_idle_key(void) { return s_awake; }
bool panel_gesture_verb(const char *verb) { (void) verb; return true; }
bool panel_display_is_epd(void) { return false; }
bool ui_settings_visible(void) { return false; }
void navbar_hold_hint(bool on) { (void) on; }
static bool s_testing;   /* a display test is up and takes the keys */
bool display_test_key(ks_role_t role, bool can_back) { (void) role; (void) can_back; return s_testing; }
void panel_confirm_key(void) { s_answers++; }
void hand_key_note(uint32_t now_ms) { (void) now_ms; s_hand++; }

/* The two keys of a board, GPIO 0 and 1 (a step scheme: next and act, each with a hold), read every 5 ms from `s_now`. */
static int s_edges = 4;
static void start_board_with(int key_count, int touch_sda, bool knob)
{
    panel_config_t config = {.touch_sda = touch_sda, .knob = {knob ? 45 : -1, 42, s_edges}};
    for (int key = 0; key < 4; key++) config.keys[key] = key < key_count ? key : -1;
    s_read = NULL;
    memset(s_down, 0, sizeof s_down);
    s_awake = true;
    s_answers = 0;
    panel_keys_start(&config);
    for (uint32_t end = s_now + 100; s_read && s_now < end; s_now += 5) s_read();   /* a key down at the first read is a strap, not a press */
}

static void start_board(int key_count) { start_board_with(key_count, -1, false); }

static void press(int key, uint32_t milliseconds)
{
    s_down[key] = true;
    for (uint32_t end = s_now + milliseconds; s_now < end; s_now += 5) s_read();
    s_down[key] = false;
    for (uint32_t end = s_now + 100; s_now < end; s_now += 5) s_read();
}

int main(void)
{
    start_board(2);
    check(s_read != NULL, "two keys make a scheme and start the key clock");
    press(0, 200);
    check(s_answers == 1, "a short press of the first key reaches the check once");
    press(1, 200);
    check(s_answers == 2, "a short press of the second key reaches it too");
    press(0, 1000);
    check(s_answers == 3, "a hold reaches it once, not again at its release");
    s_awake = false;
    int before_dark = s_answers;
    press(0, 200);
    check(s_answers == before_dark, "a press made while the panel was dark does not");
    s_awake = true;
    int before_awake = s_answers;
    press(1, 200);
    check(s_answers == before_awake + 1, "and the next press, the panel awake, does");
    check(s_hand == s_answers, "every press that reaches the check is also marked as made by hand (SEC-63)");

    s_has_knob = true;
    start_board_with(1, 6, true);
    check(s_read && !panel_keys_navigate(), "a knob on a touch board starts the key clock and leaves the gestures");
    s_clicks = -3;
    s_read();
    check(s_turned == -3, "its clicks reach the focus once");
    s_read();
    check(s_turned == -3, "and not again");
    press(0, 200);
    check(s_role == KR_ACT, "its press acts, where a touch board's one key alone is back");
    s_awake = false;
    s_clicks = 2;
    s_read();
    check(s_turned == -3, "the turn that wakes the panel does nothing else");
    s_awake = s_testing = true;
    s_clicks = 1;
    s_read();
    check(s_turned == -3, "a display test takes the turn");
    s_testing = false;
    start_board_with(1, -1, true);
    check(panel_keys_navigate(), "without touch the bar's buttons are the way through the panel");
    s_edges = -1;
    start_board_with(1, 6, true);
    press(0, 200);
    check(s_role == KR_ACT, "the changes a click may be left out");
    s_edges = 0;
    start_board_with(1, 6, true);
    s_role = KR_NONE;
    press(0, 200);
    check(s_role == KR_NONE, "a count no encoder has opens no knob, and is not taken for another");
    s_edges = 4;
    s_has_knob = false;
    start_board_with(1, 6, true);
    check(!panel_keys_navigate(), "a knob this image cannot read leaves the key a touch board's back");

    start_board(0);
    check(s_read == NULL, "no key makes no scheme, so no press can reach the check");

    printf("\ntest_panel_keys: %s\n", fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}
