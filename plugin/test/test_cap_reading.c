/* @req PLG-184
 *
 * The `reading` capability: what a plugin may publish, how it stands beside the board's own sensors in up/env, and the wasm verb.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_reading test_cap_reading.c ../caps/cap_reading/cap_reading.c \
 *        ../../panel/components/reading/reading.c -I../../panel/components/reading/include \
 *        -I../caps/cap_reading/include -I../caps/cap_wasm/include -I../host/shim
 */
#include <stdio.h>
#include <string.h>

#include "cap_reading_wasm.h"
#include "reading.h"

static int fails, checks, s_changes;

void panel_gesture_notify(void);
void panel_gesture_notify(void)
{
    s_changes++;
}

static void ok(int condition, const char *what)
{
    checks++;
    if (!condition) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* up/env as the panel's core writes it, "" for nothing to send. */
static const char *env(void)
{
    static char out[256];
    return reading_env_json(out, sizeof out) ? out : "";
}

static void clear_all(void)
{
    static const char *const KEYS[] = {"temp_c", "rh", "lux", "light_pct", "hpa", "co2_ppm", "voc_index", "distance_cm", "presence", "moved"};
    for (size_t index = 0; index < sizeof KEYS / sizeof KEYS[0]; index++) ok(cap_reading_clear(KEYS[index]), "every key of the table is known");
    s_changes = 0;
}

static void alone(void)
{
    ok(!strcmp(env(), ""), "no reading: nothing to send");
    ok(cap_reading_set("temp_c", -1234) && cap_reading_set("rh", 4520) && cap_reading_set("co2_ppm", 812), "three readings are taken");
    ok(!strcmp(env(), "{\"temp_c\":-12.34,\"rh\":45.20,\"co2_ppm\":812}"), "a plugin's readings alone make the object");
    clear_all();
    ok(!strcmp(env(), "{}"), "once the last reading is cleared an empty object replaces it");
}

static void beside_the_board(void)
{
    reading_t *board = reading_claim(&READING_TEMPERATURE);
    cap_reading_set("temp_c", 2150);
    cap_reading_set("presence", 1);
    ok(!strcmp(env(), "{\"presence\":true,\"temp_c_2\":21.50}") || !strcmp(env(), "{\"temp_c_2\":21.50,\"presence\":true}"),
       "a key a board's sensor holds goes out as a second source, before that sensor has a value; a new one as it is");
    reading_store(board, 2241);
    ok(strstr(env(), "\"temp_c\":22.41") && strstr(env(), "\"temp_c_2\":21.50"), "and keeps its name once it has one");
    reading_release(board);
    clear_all();
}

static void bounds(void)
{
    ok(!cap_reading_set("temperature", 2000) && !cap_reading_set(NULL, 1) && !cap_reading_set("", 1), "a key outside the table is refused");
    ok(!cap_reading_set("rh", 10001) && !cap_reading_set("rh", -1) && !cap_reading_set("presence", 2) && !cap_reading_set("voc_index", 0),
       "a value outside its key's range is refused");
    ok(cap_reading_set("rh", 10000) && cap_reading_set("temp_c", -4000) && cap_reading_set("lux", 12000000), "the range ends are taken");
    ok(!cap_reading_set("rh", 20000) && strstr(env(), "\"rh\":100.00"), "a refused value keeps the last reading");
    ok(!cap_reading_clear("nothing") && cap_reading_clear("rh") && !strstr(env(), "\"rh\""), "clearing drops the key from up/env");
    clear_all();
}

static void events(void)
{
    cap_reading_set("temp_c", 2000);
    cap_reading_set("lux", 100);
    ok(s_changes == 0, "a measured reading waits for the next health tick");
    cap_reading_set("presence", 1);
    cap_reading_set("presence", 1);
    ok(s_changes == 1, "presence reaches the transport once when it changes, not when it repeats");
    cap_reading_set("moved", 1);
    cap_reading_clear("moved");
    cap_reading_clear("moved");
    ok(s_changes == 3, "motion and its clearing each reach it too, a second clearing not");
    clear_all();
}

static void from_a_module(void)
{
    ok(cap_reading_wasm_set("temp_c 2341") == 1 && cap_reading_wasm_set("presence 1") == 1, "a module sets a reading as \"key value\"");
    ok(strstr(env(), "\"temp_c\":23.41") && strstr(env(), "\"presence\":true"), "and it reaches up/env");
    ok(cap_reading_wasm_set("temp_c") == 1 && !strstr(env(), "temp_c"), "the key alone clears it");
    static const char *const REFUSED[] = {"", " 12", "temp_c 2341 7", "temp_c x", "temp_c 99999", "nosuchkey 1", "averyveryverylongkey 1", "temp_c 0x"};
    for (size_t index = 0; index < sizeof REFUSED / sizeof REFUSED[0]; index++)
        ok(cap_reading_wasm_set(REFUSED[index]) == CAP_READING_WASM_REFUSED, REFUSED[index]);
    clear_all();
}

int main(void)
{
    alone();   /* first: nothing set since boot yet */
    events();
    from_a_module();
    bounds();
    beside_the_board();
    printf("test_cap_reading: %d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
