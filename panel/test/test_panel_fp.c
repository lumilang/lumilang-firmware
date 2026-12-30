/* @req HW-37
 * The panel's fingerprint collector against one board configuration per stdin line,
 * `<chip> <setup line>`: every pin the configuration or its board's holds claim is reported
 * owned (or reserved) and the collector's HAL is never called on it. Prints
 * `<id> touched=<hex> owned=<hex> u0=<0|1> pins=<pins string>`, u0 being whether the S3's UART0 pins (43, 44) are used (HW-131); panel/test/test_panel_fp.py judges.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_fp.h"
#include "board_keys.h"
#include "panel.h"

static uint64_t s_touched;

/* panel_config.c's lookup, over the same generated table. */
const char *panel_config_board_parts(const char *id)
{
    (void) BOARD_KEYS;
    (void) BOARD_CLOCKS;
    for (const board_parts_t *row = BOARD_PARTS; row->board; row++) {
        if (!strcmp(row->board, id)) {
            return row->parts;
        }
    }
    return "";
}

static void touch(int g)
{
    if (g >= 0 && g < 64) {
        s_touched |= 1ULL << g;
    }
}

/* A floating pad: follows each pull, no ADC reading. */
static int read_pull(void *ctx, int g, bool up, bool *moved)
{
    (void) ctx;
    (void) moved;
    touch(g);
    return up ? 1 : 0;
}

static int read_millivolts(void *context, int gpio, bool up, bool down)
{
    (void) context;
    (void) up;
    (void) down;
    touch(gpio);
    return -1;
}

static void release(void *ctx, int g)
{
    (void) ctx;
    touch(g);
}

static void list(const char *v, int *out, int n)
{
    for (int i = 0; i < n; i++) {
        out[i] = -1;
    }
    for (int i = 0; i < n && v && *v; i++) {
        out[i] = (int) strtol(v, (char **) &v, 10);
        v += *v == ',';
    }
}

static const char *field(const char *line, const char *key)
{
    size_t k = strlen(key);
    for (const char *p = line; (p = strstr(p, key)); p += k) {
        if ((p == line || p[-1] == ' ') && p[k] == '=') {
            return p + k + 1;
        }
    }
    return NULL;
}

static bfp_chip_t chip_of(const char *s)
{
    for (int c = BFP_ESP32; c <= BFP_ESP32P4; c++) {
        if (!strcmp(bfp_chip_name((bfp_chip_t) c), s)) {
            return (bfp_chip_t) c;
        }
    }
    return BFP_CHIP_UNKNOWN;
}

int main(void)
{
    static const bfp_hal_t HAL = {.read_pull = read_pull, .read_millivolts = read_millivolts, .release = release};
    char line[1024], chip[16];
    while (fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\n")] = '\0';
        if (sscanf(line, "%15s", chip) != 1) {
            continue;
        }
        const char *setup = line + strlen(chip) + 1;
        panel_config_t c;
        memset(&c, 0, sizeof(c));
        const char *id = field(setup, "id");
        snprintf(c.id, sizeof(c.id), "%.*s", id ? (int) strcspn(id, " ") : 0, id ? id : "");
        list(field(setup, "sig"), c.sig, 8);
        list(field(setup, "data"), c.data, 16);
        list(field(setup, "ispi"), c.init_spi, 3);
        list(field(setup, "tsda"), &c.touch_sda, 1);
        list(field(setup, "tscl"), &c.touch_scl, 1);
        list(field(setup, "trst"), &c.touch_rst, 1);
        list(field(setup, "tcs"), &c.touch_cs, 1);
        list(field(setup, "tmiso"), &c.touch_miso, 1);
        list(field(setup, "tsck"), &c.touch_sck, 1);
        list(field(setup, "tmosi"), &c.touch_mosi, 1);

        bfp_record_t *r = malloc(sizeof(*r));
        char pins[1024];
        bfp_record_init(r, "panel", chip_of(chip), 0);
        uint64_t owned = panel_lumip_owned(&c);
        s_touched = 0;
        bfp_collect_pins(r, &HAL, owned, false);
        if (bfp_format_pins(r, pins, sizeof(pins)) < 0) {
            strcpy(pins, "OVERFLOW");
        }
        printf("%s touched=%llx owned=%llx u0=%d pins=%s\n", c.id, (unsigned long long) s_touched,
               (unsigned long long) owned, panel_uart0_pins_used(owned, 43, 44), pins);
        free(r);
    }
    return 0;
}
