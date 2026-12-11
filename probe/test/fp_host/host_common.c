/* @req HW-34
 * The host's silicon and pad model. Chip, flash and PSRAM fields are fixed; the pins follow their
 * pulls except a fixed few held by the board. Nothing here models pad capacitance, so the decay
 * values the probe harness feeds the firmware are synthetic; the line format and field set are not. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_private/esp_gpio_reserve.h"
#include "host_common.h"

const char *const HOST_CANARY[] = {"CNRY-ssid-Ka9", "CNRY-pass-Zq7", "eyJCNRY.t.9f2", NULL};

static const struct {
    const char *name;
    bfp_chip_t chip;
    int cores;
    uint32_t psram;
    const char *mode, *src;
} CHIPS[] = {
    {"esp32", BFP_ESP32, 2, 4u << 20, "quad", "mr"},
    {"esp32s3", BFP_ESP32S3, 2, 8u << 20, "oct", "efuse"},
    {"esp32c3", BFP_ESP32C3, 1, 0, "none", "none"},
};
static int s_chip = 1;

bool host_pick_chip(const char *name)
{
    for (size_t i = 0; i < sizeof(CHIPS) / sizeof(CHIPS[0]); i++) {
        if (!strcmp(name, CHIPS[i].name)) {
            s_chip = (int) i;
            return true;
        }
    }
    return false;
}

bfp_chip_t bfp_esp_chip(void)
{
    return CHIPS[s_chip].chip;
}

void bfp_esp_silicon(bfp_record_t *r, const char *src)
{
    bfp_record_init(r, src, CHIPS[s_chip].chip, 0);
    snprintf(r->fw, sizeof(r->fw), "host-test");
    r->rev = 1;
    r->cores = CHIPS[s_chip].cores;
    r->cpu_mhz = 160;
    r->blk = 1;
    r->strap = 8;
    r->rst = 1;
    r->flash_bytes = 4u << 20;
    r->flash_mfr = 0xc8;
    r->flash_dev = 0x4016;
    r->psram_bytes = CHIPS[s_chip].psram;
    r->psram_mode = CHIPS[s_chip].mode;
    r->psram_vid = CHIPS[s_chip].psram ? 0x0d : BFP_NULL;
    r->psram_src = CHIPS[s_chip].src;
}

static int level_of(int g, bool up)
{
    if (g % 9 == 4) {
        return 1;
    }
    return g % 13 == 6 ? 0 : up;
}

static int host_read_pull(void *ctx, int g, bool up, bool *moved)
{
    (void) ctx;
    (void) moved;
    return level_of(g, up);
}

static int host_read_millivolts(void *context, int gpio, bool up, bool down)
{
    (void) context;
    return gpio % 17 == 5 || (up && down) ? 1650 : level_of(gpio, up) * 3139;
}

static const char *host_adc_scheme(void *context, int unit)
{
    (void) context;
    return unit == 0 ? "curve_fitting" : NULL;
}

static void host_release(void *ctx, int g)
{
    (void) ctx;
    (void) g;
}

static const bfp_hal_t HAL = {.read_pull = host_read_pull, .read_millivolts = host_read_millivolts, .release = host_release,
                              .adc_scheme = host_adc_scheme};

const bfp_hal_t *host_hal(void)
{
    return &HAL;
}

const bfp_hal_t *bfp_esp_hal(void)
{
    return &HAL;
}

void bfp_esp_hal_done(void) {}

bool esp_gpio_is_reserved(uint64_t mask)
{
    return mask & (1ULL << 2);
}

/* Whole strings, back to back, so a leaked run of bytes is a canary and not a fragment of one. */
static void fill(volatile char *p, size_t n)
{
    size_t at = 0;
    for (int k = 0; at < n; k = (k + 1) % 3) {
        for (const char *s = HOST_CANARY[k]; *s && at < n; s++) {
            p[at++] = *s;
        }
    }
}

/* A firmware that formats a buffer it did not fill would print what lived there before. */
static void poison_stack(void)
{
    volatile char pad[8192];
    fill(pad, sizeof(pad));
}

void host_seed_secrets(void)
{
    static const size_t SIZES[] = {64, 256, 1024, 2048, sizeof(bfp_record_t), BFP_RECORD_MAX + 1};
    for (size_t k = 0; k < sizeof(SIZES) / sizeof(SIZES[0]); k++) {
        char *p = malloc(SIZES[k]);
        if (p) {
            fill(p, SIZES[k]);
        }
        free(p);
    }
    poison_stack();
}

int host_main_chip_args(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--canaries")) {
        for (const char *const *c = HOST_CANARY; *c; c++) {
            puts(*c);
        }
        return 0;
    }
    return argc == 2 && host_pick_chip(argv[1]) ? -1 : 2;
}
