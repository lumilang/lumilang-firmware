/* @req HW-34
 * probe/main/fingerprint.c, unchanged, on the host: the probe's `fingerprint` command run through
 * its levels, the session carry-over and the panel-driven refusals, against a synthetic board.
 * Prints exactly what the firmware prints. The decay timings come from a formula, not from a pad. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "panel_map.h"
#include "host_common.h"
#include "probe.h"

static bool s_panel_up;

void probe_emitf(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    puts(buf);
}

void probe_emit_line(const char *line)
{
    puts(line);
}

bool probe_panel_is_up(void)
{
    return s_panel_up;
}

bool probe_safe_mode(void)
{
    return false;
}

bool probe_console_uart0_input_seen(void)
{
    return true;
}

bool probe_console_usj_input_seen(void)
{
    return false;
}

const bfp_hal_t *probe_pin_hal(void)
{
    return host_hal();
}

const char *probe_pin_word(char cls)
{
    switch (cls) {
    case 'F': return "free";
    case 'H': return "held_high";
    case 'L': return "held_low";
    case 'A': return "analog";
    case 'X': return "active";
    default:  return "unstable";
    }
}

void probe_release_one(int gpio)
{
    (void) gpio;
}

void probe_pins_decay_sweep(const char **state, const probe_decay_opts_t *opts)
{
    if (opts->scan) {
        *opts->scan = (bfp_decay_scan_t) {.quick = opts->quick, .descending = opts->descending,
                                          .cap_us = opts->quick ? BFP_DECAY_CAP_US : 20000, .pull_cap_us = 1000,
                                          .watch_us = opts->quick ? 0 : 3000, .trials = opts->quick ? 1 : 3,
                                          .temp_dc = 243, .id = opts->sid, .input = "dedic", .poll_cycles = 150,
                                          .floor_cycles = -1};
    }
    for (int g = 0; g < 49; g++) {
        if (state[g]) {
            bool declined = g == 45 || g == 46;
            int32_t rise_pu = 40 + g * 13 % 90;
            bfp_decay_obs_t o = {.gpio = g, .declined = declined, .rise_pu = declined ? -3 : rise_pu,
                                 .fall_pd = declined ? -3 : 41 + g * 5 % 80, .fall_us = 3 + g * 7 % 50,
                                 .rise_us = 2 + g * 11 % 40, .edges_after_rise = g % 3, .edges_after_fall = g % 2,
                                 .spread_percent = g % 4 ? -1 : g % 11, .idle_level = g % 3 - 1, .unstable = g % 7 == 0};
            opts->on_pin(opts->ctx, &o);
        }
    }
}

int probe_i2c_candidates(int (*out)[2], int most)
{
    static const int PAIRS[][2] = {{8, 9}, {18, 17}, {6, 5}, {21, 22}};
    int count = 0;
    for (; count < most && count < (int) (sizeof(PAIRS) / sizeof(PAIRS[0])); count++) {
        out[count][0] = PAIRS[count][0];
        out[count][1] = PAIRS[count][1];
    }
    return count;
}

bool probe_pin_is_dangerous(int gpio)
{
    return gpio == 43 || gpio == 44;
}

bool probe_i2c_pull_up_refused(int sda_gpio, int scl_gpio, int interrupt_gpio)
{
    bfp_chip_t chip = bfp_esp_chip();
    return board_fingerprint_bus_pull_up_hazard(chip, sda_gpio) || board_fingerprint_bus_pull_up_hazard(chip, scl_gpio)
           || board_fingerprint_bus_pull_up_hazard(chip, interrupt_gpio);
}

/* i2cscan.c's scan on a synthetic bus: a pair whose numbers sum to a multiple of 3 answers at 0x38 and 0x5D. */
void probe_i2c_scan(int sda_gpio, int scl_gpio, const probe_i2c_scan_options_t *options, probe_i2c_found_t *found)
{
    (void) options;
    *found = (probe_i2c_found_t) {.outcome = "ok"};
    if ((sda_gpio + scl_gpio) % 3 == 0) {
        *found = (probe_i2c_found_t) {.outcome = "ok", .count = 2, .address = {0x38, 0x5d}, .identity = {"11", "9110"}};
    }
    probe_emitf("{\"t\":\"i2cscan\",\"sda\":%d,\"scl\":%d,\"outcome\":\"ok\",\"kept\":%d}", sda_gpio, scl_gpio,
                found->count);
}

void probe_fingerprint(const char *what);

int main(int argc, char **argv)
{
    int rc = host_main_chip_args(argc, argv);
    if (rc >= 0) {
        return rc;
    }
    host_seed_secrets();
    static const char *const SESSION[] = {NULL, "silicon", "pins", "pins", "decay", "i2c", "all", "pins", "bogus"};
    for (size_t i = 0; i < sizeof(SESSION) / sizeof(SESSION[0]); i++) {
        probe_fingerprint(SESSION[i]);
    }
    s_panel_up = true;
    for (size_t i = 4; i < 7; i++) {
        probe_fingerprint(SESSION[i]);
    }
    return 0;
}
