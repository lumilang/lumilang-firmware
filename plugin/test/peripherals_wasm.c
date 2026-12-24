/* @req PLG-104
 * @req PLG-105
 * @req PLG-184
 *
 * sensor-echo-wasm's module under the real WAMR, through cap_i2c_wasm.h and cap_uart_wasm.h onto the real
 * cap_i2c.c and cap_uart.c, over fake_cap_i2c.c's mock SHT3x and fake_cap_uart.c's loopback port. Built and run
 * by test_peripherals_wasm.py: `peripherals_wasm <module.wasm>`.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CAP_GRANT_ID "sensor-echo-wasm"
#include "cap_i2c_wasm.h"
#include "cap_reading_wasm.h"
#include "cap_uart_wasm.h"
#include "cap_wasm.h"
#include "fakes.h"
#include "reading.h"

/* What plugc compiles from sensor-echo-wasm's manifest `hardware`. */
const size_t uart_grant_count = 1;
const cap_uart_grant_t uart_grants[] = {{CAP_GRANT_ID, 0, 115200, 256}};
const size_t i2c_grant_count = 1;
const cap_i2c_grant_t i2c_grants[] = {{CAP_GRANT_ID, 0, 1, {0x44}}};

static int fails, checks;
static char s_state[256];

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s (state %s)\n", what, s_state);
    }
}

static void on_refresh(const char *state_json) { snprintf(s_state, sizeof s_state, "%s", state_json); }

static const cap_wasm_host_t HOSTS[] = {
    { "plug_refresh", CAP_WASM_HOST_S, (void *) on_refresh },
    CAP_I2C_WASM_HOSTS,
    CAP_UART_WASM_HOSTS,
    CAP_READING_WASM_HOSTS,
};

static uint8_t *s_module;
static size_t s_length;

static cap_wasm_app_t *start(void)
{
    bool called = false;
    s_state[0] = '\0';
    cap_wasm_app_t *app = cap_wasm_open(s_module, s_length, 8192, 0);
    ok(app && cap_wasm_call_int(app, "plug_init", &called) == 0 && called, "the module opens and starts");
    return app;
}

static void tick(cap_wasm_app_t *app) { ok(cap_wasm_call_void(app, "plug_tick"), "plug_tick returns"); }

/* Every handle slot of both capabilities is free: nothing the module opened outlived it. */
static bool all_released(void)
{
    cap_i2c_grant_t grant = i2c_grants[0];
    int32_t handles[CAP_I2C_HANDLES_MAX];
    bool free_slots = true;
    for (size_t slot = 0; slot < CAP_I2C_HANDLES_MAX; slot++) free_slots &= (handles[slot] = cap_i2c_open(&grant)) > 0;
    cap_i2c_close_owner(CAP_GRANT_ID);
    return free_slots && !fake_uart_open();
}

static void reads_the_sensor_and_echoes(void)
{
    fake_i2c_reset();
    fake_uart_reset();
    fake_i2c_add_climate_sensor(0x44, 2341, 4520);
    cap_wasm_app_t *app = start();
    ok(fake_uart_open() && fake_uart_baud() == 115200, "the module opened the granted UART at 115200");
    tick(app);
    ok(strstr(s_state, "\"temp\":\"--\"") != NULL, "the first tick only starts the measurement");
    tick(app);
    ok(strstr(s_state, "\"temp\":\"23.40 C\"") && strstr(s_state, "\"rh\":\"45.19 %RH\""),
       "the second reads it, CRC-checked, through the real capability");
    char env[128];
    ok(reading_env_json(env, sizeof env) && !strcmp(env, "{\"temp_c\":23.40,\"rh\":45.19}"),
       "and publishes it as up/env's temp_c and rh through the reading capability");
    ok(cap_wasm_call_with_text(app, "plug_event", "ping"), "the ping verb is delivered");
    tick(app);
    ok(strstr(s_state, "\"uart\":\"ping\"") != NULL, "the ping came back over the loopback and is shown");
    fake_uart_inject((const uint8_t *) "hello\nwor", 10);
    tick(app);
    ok(strstr(s_state, "\"uart\":\"hello\"") != NULL, "a line shows once its newline arrives");
    fake_uart_inject((const uint8_t *) "ld\n", 3);
    tick(app);
    ok(strstr(s_state, "\"uart\":\"world\"") != NULL, "a line split across two ticks arrives whole");
    ok(fake_uart_last_timeout() == 0, "the module never waited on the UART");
    ok(fake_i2c_last_timeout() == 25, "its transfers asked for 25 ms");
    cap_wasm_close(app);
    ok(all_released(), "closing the module closed its I2C handle and its UART");
}

static void says_what_was_refused(void)
{
    fake_i2c_reset();
    fake_uart_reset();
    cap_wasm_app_t *app = start();   /* nothing answers at 0x44 */
    tick(app);
    ok(strstr(s_state, "\"status\":\"I2C: no sensor at 0x44\"") != NULL, "a scan that finds no sensor says so");
    char env[128] = "";
    reading_env_json(env, sizeof env);
    ok(!strstr(env, "temp_c") && !strstr(env, "rh"), "and publishes no reading for it");
    fake_i2c_add_climate_sensor(0x44, 2341, 4520);
    fake_i2c_fail_next(CAP_I2C_ERR_NACK);   /* the scan finds it; the measure command is then refused */
    tick(app);
    ok(strstr(s_state, "\"status\":\"I2C: no sensor at 0x44\"") != NULL, "a probe the bus refuses is no sensor");
    tick(app);
    fake_i2c_fail_next(CAP_I2C_ERR_TIMEOUT);
    tick(app);
    ok(strstr(s_state, "\"status\":\"I2C: timeout\"") != NULL, "a bus timeout is a code on the glass");
    uint8_t overflow[300] = {0};
    fake_uart_inject(overflow, sizeof overflow);
    tick(app);
    ok(strstr(s_state, "\"status\":\"UART: 1 overflows\"") != NULL, "a full ring is counted and shown");
    cap_wasm_close(app);
    fake_i2c_expose(0, NULL, 0);   /* a board that lends plugins no bus */
    fake_uart_expose(0, 128, true);
    app = start();
    tick(app);
    ok(strstr(s_state, "\"status\":\"I2C: no port\"") != NULL, "a board with no plugin bus says so");
    cap_wasm_close(app);
    fake_i2c_reset();
    ok(all_released(), "and holds nothing afterwards");
    cap_i2c_grant_t other = i2c_grants[0];
    snprintf(other.owner, sizeof other.owner, "another-plugin");
    int32_t theirs = cap_i2c_open(&other);
    char arguments[32];
    snprintf(arguments, sizeof arguments, "%ld 0x44 0 25", (long) theirs);
    char handle_only[12];
    snprintf(handle_only, sizeof handle_only, "%ld", (long) theirs);
    ok(theirs > 0 && cap_i2c_wasm_transfer(arguments) == CAP_I2C_ERR_HANDLE &&
           cap_i2c_wasm_close(handle_only) == CAP_I2C_ERR_HANDLE && cap_i2c_close(theirs) == 0,
       "a module cannot use or close a handle another plugin opened");
}

int main(int argc, char **argv)
{
    FILE *file = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!file) {
        printf("usage: peripherals_wasm <module.wasm>\n");
        return 2;
    }
    fseek(file, 0, SEEK_END);
    s_length = (size_t) ftell(file);
    fseek(file, 0, SEEK_SET);
    s_module = malloc(s_length);
    if (!s_module || fread(s_module, 1, s_length, file) != s_length) return 2;
    fclose(file);
    if (cap_wasm_up() != ESP_OK || cap_wasm_host(HOSTS, sizeof HOSTS / sizeof HOSTS[0]) != ESP_OK) return 2;
    reads_the_sensor_and_echoes();
    says_what_was_refused();
    free(s_module);
    printf("peripherals_wasm: %d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
