/* @req DEV-28
 * @req OTA-15
 *
 * up/device's object for every board class this tree drives, printed one per
 * line as `<class>\t<json>` for test_device_info.py to parse and check, and
 * the bounds checked here: the widest object fits DEVICE_INFO_MAX, and a
 * buffer one byte short of any object gets false and an empty string.
 */
#include <stdio.h>
#include <string.h>

#include "../main/device_info.h"

static int fails;
#define CHECK(c, what) do { if (!(c)) { printf("FAIL\t%s\n", what); fails++; } } while (0)

static const device_info_t I80 = {
    .board = "dlc35010r", .cfg = "serial", .target = "esp32s3", .idf = "v5.5.1", .rev = 2, .cores = 2,
    .mhz = 240, .flash_kb = 16384, .psram_kb = 8192, .psram = "octal", .pool_kb = 96,
    .ctrl = "ILI9488", .bus = "i80", .w = 480, .h = 320, .render = "rgb565", .wire = "rgb666", .bits = 18,
    .bgr = true, .swap_xy = true, .mirror_y = true, .diag_mm = 89, .dpi = 165, .pixel_aspect = 1000, .shape = "rect",
    .buf = "partial", .buf_mem = "internal", .bufs = 2, .buf_lines = 51, .tctrl = "FT6236", .touch = true,
    .bl_pin = true,
};

/* @req HW-198. An emissive panel on QSPI: no backlight pin, its brightness a controller command. */
static const device_info_t EMISSIVE = {
    .board = "lilygo-amoled", .cfg = "stored", .target = "esp32s3", .idf = "v5.5.1", .rev = 2, .cores = 2,
    .mhz = 240, .flash_kb = 16384, .psram_kb = 8192, .psram = "octal", .pool_kb = 96,
    .ctrl = "SH8601", .bus = "qspi", .w = 368, .h = 448, .render = "rgb565", .wire = "rgb565", .bits = 16,
    .diag_mm = 45, .dpi = 326, .pixel_aspect = 1000, .shape = "rect", .buf = "partial", .buf_mem = "internal", .bufs = 2,
    .bl_pin = true, .bl_dim = true, .backlight_command = true,
};

static const device_info_t RGB = {
    .board = "esp32-4848s040", .cfg = "mqtt", .target = "esp32s3", .idf = "v5.5.1", .rev = 2, .cores = 2,
    .mhz = 240, .flash_kb = 16384, .psram_kb = 8192, .psram = "octal", .pool_kb = 96,
    .ctrl = "ST7701", .bus = "rgb", .w = 480, .h = 480, .render = "rgb565", .wire = "rgb565", .bits = 16,
    .diag_mm = 102, .dpi = 167, .pixel_aspect = 1000, .shape = "rect", .buf = "partial", .buf_mem = "internal", .bufs = 2,
    .buf_lines = 51, .pclk_hz = 14000000, .rgb_bb = 10, .rgb_rst = true, .tctrl = "GT911", .touch = true,
    .bl_pin = true,
};

static const device_info_t SPI = {
    .board = "dis03024h", .cfg = "stored", .target = "esp32", .idf = "v5.5.1", .rev = 3, .cores = 2,
    .mhz = 240, .flash_kb = 4096, .psram_kb = 4096, .psram = "quad", .pool_kb = 96,
    .ctrl = "ILI9341", .bus = "spi", .w = 320, .h = 240, .render = "rgb565s", .wire = "rgb565", .bits = 16,
    .swap_bytes = true, .swap_xy = true, .diag_mm = 61, .dpi = 167, .pixel_aspect = 1000, .shape = "rect", .buf = "partial",
    .buf_mem = "psram", .bufs = 2, .buf_lines = 76, .touch = false, .bl_pin = true,
};

static const device_info_t ROUND = {
    .board = "m5stack-dial", .cfg = "serial", .target = "esp32s3", .idf = "v5.5.1", .rev = 2, .cores = 2,
    .mhz = 240, .flash_kb = 8192, .psram_kb = 0, .psram = NULL, .pool_kb = 96, .flash_emb = true,
    .ctrl = "GC9A01", .bus = "spi", .w = 240, .h = 240, .render = "rgb565s", .wire = "rgb565", .bits = 16,
    .invert = true, .diag_mm = 32, .dpi = 270, .pixel_aspect = 1000, .shape = "round", .inset = 35, .buf = "partial",
    .buf_mem = "internal", .bufs = 2, .buf_lines = 102, .tctrl = "FT3267", .touch = true, .bl_pin = true,
};

static const device_info_t EPD = {
    .board = "nm-epd-420", .cfg = "serial", .target = "esp32s3", .idf = "v5.5.1", .rev = 2, .cores = 2,
    .mhz = 240, .flash_kb = 16384, .psram_kb = 8192, .psram = "octal", .psram_emb = true, .pool_kb = 96,
    .ctrl = "SSD1683", .bus = "spi", .w = 400, .h = 300, .render = "l8", .wire = "bw", .bits = 1,
    .diag_mm = 107, .dpi = 119, .pixel_aspect = 1000, .shape = "rect", .epd = true, .epd_partials = 10, .buf = "full",
    .buf_mem = "psram", .bufs = 1, .bl_pin = false, .epd_check = "{\"first\":\"none\",\"verdict\":\"no_refresh\"}",
};

/* The no-PSRAM C3: no psram, a 32 KB pool, round glass. @req HW-32 */
static const device_info_t C3 = {
    .board = "esp32-2424s012", .cfg = "serial", .target = "esp32c3", .idf = "v5.5.1", .rev = 4, .cores = 1,
    .mhz = 160, .flash_kb = 4096, .flash_emb = true, .pool_kb = 32,
    .ctrl = "GC9A01", .bus = "spi", .w = 240, .h = 240, .render = "rgb565s", .wire = "rgb565", .bits = 16,
    .invert = true, .diag_mm = 32, .dpi = 270, .pixel_aspect = 1000, .shape = "round", .inset = 35, .buf = "partial",
    .buf_mem = "internal", .bufs = 1, .buf_lines = 20, .tctrl = "CST816S", .touch = true, .bl_pin = true,
    .loader = "board-probe", .loader_version = "v6.1-probe",
};

static const device_info_t DSI = {
    .board = "waveshare-p4-7b", .cfg = "stored", .target = "esp32p4", .idf = "v5.5.1", .rev = 1, .cores = 2,
    .mhz = 360, .flash_kb = 16384, .psram_kb = 32768, .psram = "hex", .psram_emb = true, .pool_kb = 96,
    .ctrl = "EK79007", .bus = "dsi", .w = 1024, .h = 600, .render = "rgb565", .wire = "rgb565", .bits = 16,
    .diag_mm = 178, .dpi = 169, .pixel_aspect = 1048, .shape = "rect", .buf = "partial", .buf_mem = "internal", .bufs = 1,
    .buf_lines = 48, .pclk_hz = 52000000, .tctrl = "GT911", .touch = true, .bl_pin = true,
    .rotation = 180, .rotate_by = "ppa", .rotate_set = "auto", .rotate_modes = "auto,controller,cpu,ppa",
    .pixel_by = "stretch", .dsi_copy = "ppa",
};

static const device_info_t BENCH = {
    .cfg = "bench", .target = "esp32c3", .idf = "v5.5.1", .cores = 1, .mhz = 160, .flash_kb = 4096,
    .pool_kb = 96, .ctrl = "qemu-rgb", .bus = "virtual", .w = 320, .h = 240, .render = "rgb565",
    .wire = "rgb565", .bits = 16, .dpi = 167, .pixel_aspect = 1000, .shape = "rect", .buf = "direct", .buf_mem = "internal",
    .bufs = 1, .buf_lines = 240, .tctrl = "virtual", .touch = true,
};

/* Every string at its 31-byte cut, every optional section and flag present,
 * every number as wide as a board states it (DEV-25's four-digit sizes): the
 * longest object a real panel sends. */
#define W31 "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW"
static const device_info_t WIDEST = {
    .board = W31, .cfg = "stored", .target = "esp32s3", .idf = W31, .rev = 999, .cores = 2,
    .mhz = 9999, .flash_kb = 99999999u, .psram_kb = 99999999u, .psram = "octal", .flash_emb = true,
    .psram_emb = true, .pool_kb = 99999, .ctrl = W31, .bus = "rgb", .w = 9999, .h = 9999,
    .render = "rgb565s", .wire = "rgb666", .bits = 99, .bgr = true, .swap_bytes = true, .invert = true,
    .swap_xy = true, .mirror_x = true, .mirror_y = true, .rotation = 270, .rotate_by = "cpu", .rotate_set = "controller",
    .rotate_why = "controller", .rotate_modes = "auto,controller,cpu,ppa", .pixel_by = "stretch", .pixel_why = "buffers",
    .w_mm = 9999, .h_mm = 9999, .diag_mm = 9999, .dpi = 9999, .pixel_aspect = 9999, .inset = 9999, .shape = "round", .epd = true, .epd_partials = 999, .buf = "partial",
    .epd_check = "{\"k\":\"" W31 W31 W31 W31 W31 W31 W31 W31 "\"}",   /* the widest epd_check_json, 249 B @req HW-133 */
    .buf_mem = "internal", .bufs = 99, .buf_lines = 9999, .pclk_hz = 999999999, .rgb_bb = 99,
    .rgb_rst = true, .tctrl = "CST816" W31, .touch = true, .bl_pin = true, .bl_dim = true,
    .loader = W31, .loader_version = W31,
};

/* Bytes a JSON string must not carry raw, in every stored string. */
static const device_info_t HOSTILE = {
    .board = "a\"b\\c\x01\x7f\xc3\xa9", .cfg = "stored", .target = "esp32s3", .idf = "v5\"",
    .ctrl = "IL\"I\\9341\n", .bus = "spi", .render = "rgb565", .wire = "rgb565", .shape = "rect",
    .buf = "partial", .buf_mem = "internal", .tctrl = "GT9\"11",
};

static void emit(const char *name, const device_info_t *d)
{
    char out[DEVICE_INFO_MAX];
    if (!device_info_json(d, out, sizeof(out))) {
        printf("FAIL\t%s does not fit %d\n", name, DEVICE_INFO_MAX);
        fails++;
        return;
    }
    printf("%s\t%s\n", name, out);
    /* Every buffer short of it: false and empty, never a cut object. */
    size_t len = strlen(out);
    for (size_t n = 0; n <= len; n++) {
        char small[DEVICE_INFO_MAX];
        memset(small, 'x', sizeof(small));
        bool ok = device_info_json(d, small, n);
        if (ok || (n && small[0])) {
            printf("FAIL\t%s at %zu B: %s\n", name, n, ok ? "true" : "a cut string");
            fails++;
            break;
        }
    }
}

int main(void)
{
    emit("i80", &I80);
    emit("rgb", &RGB);
    emit("amoled", &EMISSIVE);
    emit("spi", &SPI);
    emit("round", &ROUND);
    emit("epd", &EPD);
    emit("c3", &C3);
    emit("dsi", &DSI);
    emit("bench", &BENCH);
    emit("widest", &WIDEST);
    emit("hostile", &HOSTILE);
    CHECK(!device_info_json(NULL, (char[8]) {0}, 8), "no struct");
    return fails ? 1 : 0;
}
