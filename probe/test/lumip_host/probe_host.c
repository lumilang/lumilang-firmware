/* @req HW-34
 * probe/main/fingerprint.c, unchanged, on the host: the probe's `fingerprint` command run through
 * its levels, the session carry-over and the panel-driven refusals, against a synthetic board.
 * Prints exactly what the firmware prints. The decay timings come from a formula, not from a pad. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "panel_map.h"
#include "driver/i2c_master.h"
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
                                          .temp_dc = 243, .id = opts->sid};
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

int probe_scan_i2c_pins_collect(int sda, int scl, uint8_t *out, int max)
{
    int n = 0;
    if ((sda + scl) % 3 == 0 && max >= 2) {
        out[n++] = 0x38;
        out[n++] = 0x5d;
    }
    return n;
}

esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *cfg, i2c_master_bus_handle_t *out)
{
    (void) cfg;
    *out = NULL;
    return ESP_OK;
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *cfg,
                                    i2c_master_dev_handle_t *out)
{
    (void) bus;
    (void) cfg;
    *out = NULL;
    return ESP_OK;
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t *w, size_t wn, uint8_t *r,
                                      size_t rn, int timeout_ms)
{
    (void) dev;
    (void) w;
    (void) wn;
    (void) timeout_ms;
    memcpy(r, "911", rn < 4 ? rn : 4);
    return ESP_OK;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t dev)
{
    (void) dev;
    return ESP_OK;
}

esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t bus)
{
    (void) bus;
    return ESP_OK;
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
