/* @req PLG-104
 * @req PLG-105
 *
 * lumilang.i2c and lumilang.uart under the real MicroPython (cap_python, PLG-102), onto the real cap_i2c.c and
 * cap_uart.c over fake_cap_i2c.c's mock SHT3x and fake_cap_uart.c's loopback port, against a fake renderer.
 * Built and run by test_peripherals_python.py: `peripherals_python <peripherals_example.py>`.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_i2c_python.h"
#include "cap_python.h"
#include "cap_uart_python.h"
#include "fakes.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s (report: %s)\n", what, cap_python_report());
    }
}

#include "python_fake_state.h"

static void fake_redraw(void) {}
static void fake_emit(const char *verb, const double *value) { (void) verb, (void) value; }

static const cap_python_host_t HOST = { fake_get, fake_set, fake_redraw, fake_emit, fake_now, fake_get_text };

static const cap_i2c_grant_t I2C_GRANT = {"peripherals-python", 0, 1, {0x44}};
static const cap_uart_grant_t UART_GRANT = {"peripherals-python", 0, 115200, 256};

static void stop(void)
{
    cap_python_stop();   /* the hook releases in python_vm_stop(); released again here, a no-op if it did */
    cap_i2c_python_release();
    cap_uart_python_release();
}

static void reads_and_echoes(const char *script, size_t length)
{
    fake_i2c_reset();
    fake_uart_reset();
    fake_i2c_add_climate_sensor(0x44, 2341, 4520);
    cap_i2c_python_grant(&I2C_GRANT);
    cap_uart_python_grant(&UART_GRANT);
    s_now = 1000;
    ok(cap_python_start(script, length), "the example script starts");
    ok(fake_uart_open() && fake_uart_baud() == 115200, "it opened the granted UART");
    cap_python_tick(2000);
    ok(state_find("temp_c100") < 0, "the first tick only starts the measurement");
    cap_python_tick(3000);
    ok(!strcmp(literal_of("temp_c100"), "2340") && !strcmp(literal_of("rh_c100"), "4519"),
       "the second reads 23.40 C and 45.19 %RH through lumilang.i2c");
    ok(cap_python_verb("ping"), "on('ping') runs");
    cap_python_tick(4000);
    ok(!strcmp(literal_of("uart"), "\"ping\""), "the ping came back over the loopback through lumilang.uart");
    ok(fake_uart_last_timeout() == 0, "the script never waited on the UART");
    stop();
    ok(!fake_uart_open(), "stopping the script closed its UART");
    cap_i2c_grant_t again = I2C_GRANT;
    int32_t handles[CAP_I2C_HANDLES_MAX];
    bool free_slots = true;
    for (size_t slot = 0; slot < CAP_I2C_HANDLES_MAX; slot++) free_slots &= (handles[slot] = cap_i2c_open(&again)) > 0;
    cap_i2c_close_owner("peripherals-python");
    ok(free_slots, "and its I2C handle");
}

static void refused_as_codes(void)
{
    static const char script[] = "import lumilang\nlumilang.set(i=lumilang.i2c.open(), u=lumilang.uart.open(9600))\n"
                                 "lumilang.set(w=lumilang.i2c.write(99, 0x44, b'x'), n=lumilang.i2c.error_name(-3))\n";
    s_state_count = 0;
    cap_i2c_python_grant(NULL);
    cap_uart_python_grant(NULL);
    ok(cap_python_start(script, sizeof script - 1), "a script with no grant still runs");
    ok(!strcmp(literal_of("i"), "-3") && !strcmp(literal_of("u"), "-3"), "opening without a grant answers DENIED");
    ok(!strcmp(literal_of("w"), "-5") && !strcmp(literal_of("n"), "\"denied\""),
       "a bad handle is a code, and every code has a name");
    stop();
}

int main(int argc, char **argv)
{
    FILE *file = argc > 1 ? fopen(argv[1], "rb") : NULL;
    static char script[CAP_PYTHON_SOURCE_MAX];
    size_t length = file ? fread(script, 1, sizeof script, file) : 0;
    if (file) fclose(file);
    if (!length || !cap_python_up(&HOST)) {
        printf("usage: peripherals_python <script.py>, with a python heap\n");
        return 2;
    }
    reads_and_echoes(script, length);
    refused_as_codes();
    printf("peripherals_python: %d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
