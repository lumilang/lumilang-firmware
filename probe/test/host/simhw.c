/* The ESP-IDF calls the probe makes, answered from the world model.
 *
 * This is the seam the backtest stands on: display.c, pins.c, probe_main.c
 * and console.c are compiled unchanged, so what reaches the "hardware" here is
 * exactly what the firmware would hand the silicon - every pin a peripheral is
 * given, every timing number, every pixel drawn. The world model (world.c)
 * then says what the glass shows and what the pads read. Nothing here decides
 * anything about the panel; it records and forwards. */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_rgb666.h"
#include "idf_all.h"
#include "lcd_trace.h"
#include "board_io_display.h"
#include "board_io_expander.h"
#include "board_io_pad.h"
#include "board_io_sequences.h"
#include "dcs_panel.h"
#include "epd_panel.h"
#include "panel_map.h"
#include "sim.h"

gpio_state_t g_gpio;
lcd_state_t g_lcd;
nvs_store_t g_nvs;

const char *esp_err_to_name(esp_err_t e)
{
    switch (e) {
    case ESP_OK: return "ESP_OK";
    case ESP_ERR_NO_MEM: return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG: return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_TIMEOUT: return "ESP_ERR_TIMEOUT";
    case ESP_ERR_NOT_FOUND: return "ESP_ERR_NOT_FOUND";
    default: return "ESP_FAIL";
    }
}

/* ---- chip ------------------------------------------------------------------ */
void esp_chip_info(esp_chip_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->model = (T.chip == PL_CHIP_ESP32) ? CHIP_ESP32 : CHIP_ESP32S3;
    out->revision = (uint16_t) T.silicon.revision;
    out->cores = 2;
}

uint32_t esp_efuse_get_pkg_ver(void) { return 0; }
static const esp_efuse_desc_t s_fuse = {0};
const esp_efuse_desc_t *ESP_EFUSE_PSRAM_CAP[] = {&s_fuse, NULL};
const esp_efuse_desc_t *ESP_EFUSE_PSRAM_VENDOR[] = {&s_fuse, NULL};
const esp_efuse_desc_t *ESP_EFUSE_FLASH_CAP[] = {&s_fuse, NULL};
const esp_efuse_desc_t *ESP_EFUSE_FLASH_VENDOR[] = {&s_fuse, NULL};

esp_err_t esp_efuse_read_field_blob(const esp_efuse_desc_t *field[], void *dst,
                                    size_t bits)
{
    (void) field;
    memset(dst, 0, (bits + 7) / 8);
    return ESP_OK;
}

esp_err_t esp_flash_get_physical_size(esp_flash_t *f, uint32_t *size)
{
    (void) f;
    *size = 16u << 20;
    return ESP_OK;
}

esp_err_t esp_flash_get_size(esp_flash_t *f, uint32_t *size)
{
    return esp_flash_get_physical_size(f, size);
}

esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type)
{
    (void) type;
    static const uint8_t m[6] = {0x02, 0x00, 0x5e, 0x10, 0x00, 0x01};
    memcpy(mac, m, 6);
    return ESP_OK;
}

uint32_t esp_get_free_heap_size(void) { return 300u * 1024u; }
size_t esp_psram_get_size(void) { return T.chip == PL_CHIP_ESP32 ? 0 : 8u << 20; }
/* SIM_HEAP_MAX=BYTES: the largest block the simulated heap will give (a classic ESP32's few tens of kB). */
static size_t heap_max(void) { return getenv("SIM_HEAP_MAX") ? (size_t) atol(getenv("SIM_HEAP_MAX")) : (size_t) -1; }
void *heap_caps_malloc(size_t bytes, uint32_t caps) { (void) caps; return bytes > heap_max() ? NULL : malloc(bytes); }
size_t heap_caps_get_largest_free_block(uint32_t caps) { (void) caps; return heap_max() < 200u * 1024u ? heap_max() : 200u * 1024u; }
size_t heap_caps_get_free_size(uint32_t caps)
{
    if ((caps & MALLOC_CAP_SPIRAM) && getenv("SIM_PSRAM_FREE")) {   /* @req HW-154: a P4 with less PSRAM than two frames */
        return (size_t) atol(getenv("SIM_PSRAM_FREE"));
    }
    return (caps & MALLOC_CAP_SPIRAM) ? esp_psram_get_size() - (1u << 20)
                                      : 200u * 1024u;
}

/* ---- gpio ------------------------------------------------------------------ */
#define EDGE_MAX 512
static struct { uint64_t us; int gpio; char state; } s_edge[EDGE_MAX];
static int s_edge_count, s_edge_last[64];   /* the index of a pin's latest entry + 1 */

static void edge_note(int gpio)
{
    char state = g_gpio.mode[gpio] == GM_INPUT ? 'F' : g_gpio.out[gpio] ? 'h' : 'l';
    int last = s_edge_last[gpio] - 1;
    if ((last >= 0 && (s_edge[last].state | 0x20) == (state | 0x20)) || s_edge_count == EDGE_MAX || (last < 0 && state == 'F')) {
        return;
    }
    s_edge[s_edge_count].us = sim_now_us();
    s_edge[s_edge_count].gpio = gpio;
    s_edge[s_edge_count].state = state;
    s_edge_last[gpio] = ++s_edge_count;
}

static uint64_t s_ever_driven, s_ever_strong;

/* @req HW-8. The strengths each pad had while it was an I2C line: pulled low open drain, or a bus's from its lease to its release. */
static uint64_t s_i2c_at[4];

static void i2c_line_note(int gpio) { s_i2c_at[g_gpio.drive[gpio]] |= 1ULL << gpio; }

/* As `1:10,2:10`, pad:mA; a pad seen at two strengths is there twice. */
void i2c_drive_text(char *out, size_t size)
{
    static const int NOMINAL_CURRENT[] = {5, 10, 20, 40};
    size_t used = 0;
    out[0] = '\0';
    for (int gpio = 0; gpio <= 48; gpio++) {
        for (int strength = 0; strength < 4 && used + 8 < size; strength++) {
            if (s_i2c_at[strength] >> gpio & 1ULL) {
                used += (size_t) snprintf(out + used, size - used, "%s%d:%d", used ? "," : "", gpio, NOMINAL_CURRENT[strength]);
            }
        }
    }
}

/* The first I2C line ever above 10 mA on a pad the probe may set, or -1; a pad whose reset strength is 10 mA or less cannot show it. */
int pin_i2c_strong(void)
{
    for (int gpio = 0; gpio <= 48; gpio++) {
        if ((s_i2c_at[2] | s_i2c_at[3]) >> gpio & 1ULL && !pl_pin_reserved(T.chip, 0, gpio)) {
            return gpio;
        }
    }
    return -1;
}

static void strong_note(int gpio)
{
    if ((g_gpio.mode[gpio] == GM_OUTPUT || g_gpio.lcd[gpio]) && g_gpio.drive[gpio] > BOARD_IO_PAD_GENTLE) {
        s_ever_strong |= 1ULL << gpio;
    }
}

/* @req HW-8. What a panel that is always selected hears: the rising edges of each pad, its pulls and what floats counted in, since the last
 * expander write (its reset may hang there) or the last bus closed. Whole bytes go over an open bus, so an open that finds a rest is out of step. */
static int s_level_seen[64], s_rises[64], s_bits_over;

static void level_settled(int gpio) { s_level_seen[gpio] = world_pad_level(gpio); }

static void level_note(int gpio)
{
    int before = s_level_seen[gpio];
    level_settled(gpio);
    s_rises[gpio] += s_level_seen[gpio] && !before;
}

int clock_bits_over(void) { return s_bits_over; }

/* The pins `chosen` picks, as `43,44`; empty when none. */
static void pins_text(char *out, size_t size, bool (*chosen)(int gpio))
{
    size_t used = 0;
    out[0] = '\0';
    for (int gpio = 0; gpio <= 48 && used + 4 < size; gpio++) {
        if (chosen(gpio)) {
            used += (size_t) snprintf(out + used, size - used, "%s%d", used ? "," : "", gpio);
        }
    }
}

static bool in_output_mode(int gpio) { return g_gpio.mode[gpio] != GM_INPUT; }
static bool held(int gpio) { return in_output_mode(gpio) || g_gpio.lcd[gpio]; }
static bool ever_driven(int gpio) { return s_ever_driven >> gpio & 1ULL; }
static bool ever_strong(int gpio) { return s_ever_strong >> gpio & 1ULL; }
static bool off_default(int gpio) { return g_gpio.drive[gpio] != board_io_pad_default(gpio); }

/* @req HW-8. The pads the run ever drove push-pull, or gave a peripheral, above the weakest strength; and those not back at their reset strength. */
void pins_ever_strong_text(char *out, size_t size)
{
    pins_text(out, size, ever_strong);
}

/* The first pad ever strong that is not the chip's own (flash, PSRAM, its console), whose strength the probe leaves alone; or -1. */
int pin_strong_unreserved(void)
{
    for (int gpio = 0; gpio <= 48; gpio++) {
        if (ever_strong(gpio) && !pl_pin_reserved(T.chip, 0, gpio)) {
            return gpio;
        }
    }
    return -1;
}

void pads_off_default_text(char *out, size_t size)
{
    pins_text(out, size, off_default);
}

/* The pins still in an output mode; empty when the run let go of every one. */
void pins_left_driven_text(char *out, size_t size)
{
    pins_text(out, size, in_output_mode);
}

/* The pins a question finds held: in an output mode or routed to a peripheral. @req HW-98 */
void pins_held_text(char *out, size_t size)
{
    pins_text(out, size, held);
}

/* The pins the run ever put in an output mode or wrote: a pin a map names but must never drive stays out of it. @req HW-98 */
void pins_ever_driven_text(char *out, size_t size)
{
    pins_text(out, size, ever_driven);
}

void pin_edges_text(char *out, size_t size)
{
    out[0] = '\0';
    for (int gpio = 0; gpio < 64; gpio++) {
        int entries = 0;
        for (int at = 0; at < s_edge_count; at++) {
            entries += s_edge[at].gpio == gpio;
        }
        uint64_t first = 0;
        for (int at = 0, shown = 0; entries >= 4 && at < s_edge_count; at++) {
            size_t used = strlen(out);
            if (s_edge[at].gpio != gpio) {
                continue;
            }
            first = shown++ ? first : s_edge[at].us;
            snprintf(out + used, size - used, "%s%d:%c@%d", shown > 1 ? "," : used ? " " : "", gpio, s_edge[at].state,
                     (int) ((s_edge[at].us - first) / 1000));
        }
    }
}

unsigned g_hal_drives;   /* every call that moves a pin, a bus or a panel; the console test asserts it stays 0 */
#define HAL_DRIVE() (g_hal_drives++)
esp_err_t gpio_config(const gpio_config_t *cfg)
{
    HAL_DRIVE();
    for (int g = 0; g < 64; g++) {
        if (!(cfg->pin_bit_mask >> g & 1ULL)) {
            continue;
        }
        if (g > 48) {
            return ESP_ERR_INVALID_ARG;
        }
        level_settled(g);
        int mode = (cfg->mode == GPIO_MODE_OUTPUT || cfg->mode == GPIO_MODE_INPUT_OUTPUT)
                     ? GM_OUTPUT
                     : (cfg->mode == GPIO_MODE_OUTPUT_OD
                        || cfg->mode == GPIO_MODE_INPUT_OUTPUT_OD) ? GM_OD : GM_INPUT;
        g_gpio.mode[g] = mode;
        g_gpio.lcd[g] = g_gpio.lcd[g] && mode != GM_INPUT;   /* gpio_output_disable: the pad is the GPIO's again, whatever was routed to it */
        s_ever_driven |= mode != GM_INPUT ? 1ULL << g : 0;
        strong_note(g);
        edge_note(g);
        g_gpio.pull[g] = (cfg->pull_up_en ? GP_UP : GP_NONE) | (cfg->pull_down_en ? GP_DOWN : GP_NONE);
        if (mode != GM_INPUT) {
            g_gpio.reserved[g] = true;     /* IDF 6.1: any output mode reserves */
            world_note_drive(g, g_gpio.out[g], false);
        }
        world_gpio_written(g);
        level_note(g);
    }
    return ESP_OK;
}

esp_err_t gpio_set_direction(int gpio, gpio_mode_t mode)
{
    gpio_config_t config = {.pin_bit_mask = 1ULL << gpio, .mode = mode, .pull_up_en = g_gpio.pull[gpio] & GP_UP ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
                            .pull_down_en = g_gpio.pull[gpio] & GP_DOWN ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE};
    return gpio >= 0 && gpio <= 48 ? gpio_config(&config) : ESP_ERR_INVALID_ARG;
}

static int own_wire_level(int gpio);
static void own_wire_clocked(int gpio, uint32_t level);

esp_err_t gpio_set_level(int gpio, uint32_t level)
{
    HAL_DRIVE();
    if (gpio < 0 || gpio > 48) {
        return ESP_ERR_INVALID_ARG;
    }
    level_settled(gpio);
    g_gpio.out[gpio] = level ? 1 : 0;
    s_ever_driven |= 1ULL << gpio;
    if (g_gpio.mode[gpio] != GM_INPUT) {
        world_note_drive(gpio, g_gpio.out[gpio], false);
    }
    if (!level && g_gpio.mode[gpio] == GM_OD) {
        i2c_line_note(gpio);
    }
    edge_note(gpio);
    world_gpio_written(gpio);
    level_note(gpio);
    own_wire_clocked(gpio, level);
    return ESP_OK;
}

int gpio_get_level(int gpio)
{
    int wired = own_wire_level(gpio);
    if (wired >= 0) {
        return wired;
    }
    int last = gpio >= 0 && gpio <= 48 ? s_edge_last[gpio] - 1 : -1;
    if (last >= 0 && s_edge[last].state != 'F') {
        s_edge[last].state &= ~0x20;   /* read back while driven */
    }
    return (gpio < 0 || gpio > 48) ? 0 : world_pad_level(gpio);
}

esp_err_t gpio_reset_pin(int gpio)
{
    if (gpio < 0 || gpio > 48) {
        return ESP_ERR_INVALID_ARG;
    }
    g_gpio.mode[gpio] = GM_INPUT;
    g_gpio.pull[gpio] = GP_UP;            /* what gpio_reset_pin leaves */
    g_gpio.reserved[gpio] = false;
    edge_note(gpio);
    world_gpio_written(gpio);
    level_note(gpio);
    return ESP_OK;
}

/* A CPU reset, which leaves each pad's strength as it was. */
void esp_restart(void)
{
    simulated_board_reset();
    abort();
}

/* One pull bit, the other left as it is: the read path puts back the pulls a channel configuration took off. */
static esp_err_t pull_bit(int gpio, int bit, bool on)
{
    if (gpio < 0 || gpio > 48) {
        return ESP_ERR_INVALID_ARG;
    }
    g_gpio.pull[gpio] = on ? g_gpio.pull[gpio] | bit : g_gpio.pull[gpio] & ~bit;
    world_gpio_written(gpio);
    level_note(gpio);
    return ESP_OK;
}

esp_err_t gpio_pullup_en(int gpio) { return pull_bit(gpio, GP_UP, true); }   // namecheck: ok ESP-IDF's name
esp_err_t gpio_pullup_dis(int gpio) { return pull_bit(gpio, GP_UP, false); }   // namecheck: ok ESP-IDF's name
esp_err_t gpio_pulldown_en(int gpio) { return pull_bit(gpio, GP_DOWN, true); }   // namecheck: ok ESP-IDF's name
esp_err_t gpio_pulldown_dis(int gpio) { return pull_bit(gpio, GP_DOWN, false); }   // namecheck: ok ESP-IDF's name

esp_err_t gpio_set_drive_capability(int gpio, gpio_drive_cap_t cap)
{
    if (gpio < 0 || gpio > 48) {
        return ESP_ERR_INVALID_ARG;
    }
    g_gpio.drive[gpio] = cap;
    strong_note(gpio);
    return ESP_OK;
}

esp_err_t gpio_get_drive_capability(int gpio, gpio_drive_cap_t *cap)
{
    if (gpio < 0 || gpio > 48) {
        return ESP_ERR_INVALID_ARG;
    }
    *cap = (gpio_drive_cap_t) g_gpio.drive[gpio];
    return ESP_OK;
}

uint64_t esp_gpio_revoke(uint64_t mask)
{
    uint64_t were = 0;
    for (int gpio = 0; gpio <= 48; gpio++) {
        if (mask >> gpio & 1ULL) {
            were |= (uint64_t) g_gpio.reserved[gpio] << gpio;
            g_gpio.reserved[gpio] = false;
        }
    }
    return were;
}

bool esp_gpio_is_reserved(uint64_t mask)
{
    for (int g = 0; g < 64; g++) {
        if ((mask >> g & 1ULL)
            && (g > 48 || g_gpio.reserved[g]
                || pl_pin_reserved(T.chip, 0, g))) {
            return true;
        }
    }
    return false;
}

/* ---- adc --------------------------------------------------------------------- */
static int s_adc_dummy;

esp_err_t adc_oneshot_new_unit(const adc_oneshot_unit_init_cfg_t *c,
                               adc_oneshot_unit_handle_t *out)
{
    (void) c;
    *out = (adc_oneshot_unit_handle_t) &s_adc_dummy;
    return ESP_OK;
}

esp_err_t adc_oneshot_del_unit(adc_oneshot_unit_handle_t h)
{
    (void) h;
    return ESP_OK;
}

esp_err_t adc_oneshot_io_to_channel(int gpio, adc_unit_t *unit, adc_channel_t *ch)
{
    if (!world_has_adc(gpio)) {
        return ESP_ERR_NOT_FOUND;
    }
    *unit = ADC_UNIT_1;
    *ch = gpio;
    return ESP_OK;
}

/* gpio_config_as_analog(), as IDF does it: both pulls off. */
esp_err_t adc_oneshot_config_channel(adc_oneshot_unit_handle_t h, adc_channel_t ch,
                                     const adc_oneshot_chan_cfg_t *c)
{
    (void) h; (void) c;
    g_gpio.pull[ch] = GP_NONE;
    world_gpio_written(ch);
    return ESP_OK;
}

static int s_calibration_dummy;

#if CONFIG_IDF_TARGET_ESP32
esp_err_t adc_cali_scheme_line_fitting_check_efuse(adc_cali_line_fitting_efuse_val_t *out)   // namecheck: ok ESP-IDF's name
{
    *out = ADC_CALI_LINE_FITTING_EFUSE_VAL_EFUSE_VREF;
    return ESP_OK;
}

esp_err_t adc_cali_create_scheme_line_fitting(const adc_cali_line_fitting_config_t *config, adc_cali_handle_t *out)   // namecheck: ok ESP-IDF's name
{
    (void) config;
    *out = (adc_cali_handle_t) &s_calibration_dummy;
    return ESP_OK;
}

esp_err_t adc_cali_delete_scheme_line_fitting(adc_cali_handle_t handle)   // namecheck: ok ESP-IDF's name
{
    (void) handle;
    return ESP_OK;
}
#else
esp_err_t adc_cali_create_scheme_curve_fitting(const adc_cali_curve_fitting_config_t *config, adc_cali_handle_t *out)   // namecheck: ok ESP-IDF's name
{
    (void) config;
    *out = (adc_cali_handle_t) &s_calibration_dummy;
    return ESP_OK;
}

esp_err_t adc_cali_delete_scheme_curve_fitting(adc_cali_handle_t handle)   // namecheck: ok ESP-IDF's name
{
    (void) handle;
    return ESP_OK;
}
#endif

esp_err_t adc_cali_raw_to_voltage(adc_cali_handle_t handle, int raw, int *millivolts)   // namecheck: ok ESP-IDF's name
{
    (void) handle;
    *millivolts = raw * 3100 / 4095;
    return ESP_OK;
}

esp_err_t adc_oneshot_read(adc_oneshot_unit_handle_t h, adc_channel_t ch, int *raw)
{
    (void) h;
    int mv = world_pad_mv(ch);
    if (mv < 0) {
        return ESP_FAIL;
    }
    /* adc_cali_raw_to_voltage() turns raw back with raw * 3100 / 4095; round up so it lands on mv */
    *raw = (mv * 4095 + 3099) / 3100;
    return ESP_OK;
}

/* ---- i2c ----------------------------------------------------------------------- */
struct i2c_master_bus_t { int sda, scl; };
struct i2c_master_dev_t { int sda, scl, addr; };

esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *c,
                             i2c_master_bus_handle_t *out)
{
    if (c->sda_io_num < 0 || c->scl_io_num < 0 || c->sda_io_num > 48
        || c->scl_io_num > 48) {
        return ESP_ERR_INVALID_ARG;
    }
    struct i2c_master_bus_t *b = calloc(1, sizeof(*b));
    b->sda = c->sda_io_num;
    b->scl = c->scl_io_num;
    *out = b;
    return ESP_OK;
}

esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t b)
{
    free(b);
    return ESP_OK;
}

esp_err_t i2c_master_probe(i2c_master_bus_handle_t b, uint16_t addr, int timeout_ms)
{
    (void) timeout_ms;
    bool to = false;
    bool ok = world_i2c_answers(b->sda, b->scl, addr, &to);
    return to ? ESP_ERR_TIMEOUT : ok ? ESP_OK : ESP_FAIL;
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t b,
                                    const i2c_device_config_t *c,
                                    i2c_master_dev_handle_t *out)
{
    struct i2c_master_dev_t *d = calloc(1, sizeof(*d));
    d->sda = b->sda;
    d->scl = b->scl;
    d->addr = c->device_address;
    *out = d;
    return ESP_OK;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t d)
{
    free(d);
    return ESP_OK;
}

/* @req HW-152. board_io_expander.c, board_io_i2c.c and board_io_dsi.c are not built here: they are a log of what the firmware asked of them,
 * one word per call (`open:CH422G@0x24/21,22`, `P4=1`, `dsi:open:...`, `close`), read back as expander_ops=. SIM_EXPANDER_ABSENT=1: no chip answers. */
static char s_expander_log[2048];
static void expander_note(const char *format, ...) __attribute__((format(printf, 1, 2)));
void i2c_buses_note(void);   /* every call of the log is traffic on a leased bus */
static void expander_note(const char *format, ...)
{
    i2c_buses_note();
    size_t used = strlen(s_expander_log);
    va_list args;
    va_start(args, format);
    if (used + 1 < sizeof s_expander_log) {
        used += (size_t) snprintf(s_expander_log + used, sizeof s_expander_log - used, "%s", used ? " " : "");
        vsnprintf(s_expander_log + used, sizeof s_expander_log - used, format, args);
    }
    va_end(args);
}

const char *expander_operations_text(void)
{
    return s_expander_log[0] ? s_expander_log : "none";
}

struct board_io_expander_s { board_io_expander_kind_t kind; int address; };   // namecheck: ok the tag board_io_expander.h declares

static struct { i2c_master_bus_handle_t bus; int sda, scl, leases; } s_leased[4];   /* as the real registry: one bus a pair, counted */

/* A reset takes every driver with it, so no bus stays leased. */
void i2c_buses_reset(void) { memset(s_leased, 0, sizeof s_leased); }

void i2c_buses_note(void)
{
    for (int slot = 0; slot < 4; slot++) {
        if (s_leased[slot].bus) {
            i2c_line_note(s_leased[slot].sda);
            i2c_line_note(s_leased[slot].scl);
        }
    }
}

i2c_master_bus_handle_t board_io_i2c_lease(int sda, int scl, uint8_t ignored_pulse_clocks)
{
    int free_slot = -1;
    for (int slot = 0; slot < 4; slot++) {
        if (s_leased[slot].bus && s_leased[slot].sda == sda && s_leased[slot].scl == scl) {
            expander_note("bus:%d/%d:again", sda, scl);
            s_leased[slot].leases++;
            i2c_buses_note();
            return s_leased[slot].bus;
        }
        free_slot = !s_leased[slot].bus && free_slot < 0 ? slot : free_slot;
    }
    if (ignored_pulse_clocks) {
        expander_note("bus:%d/%d:glitch%d", sda, scl, ignored_pulse_clocks);
    } else {
        expander_note("bus:%d/%d", sda, scl);
    }
    i2c_master_bus_config_t config = {.sda_io_num = sda, .scl_io_num = scl, .glitch_ignore_cnt = ignored_pulse_clocks};
    if (free_slot < 0 || i2c_new_master_bus(&config, &s_leased[free_slot].bus) != ESP_OK) {
        return NULL;
    }
    s_leased[free_slot].sda = sda;
    s_leased[free_slot].scl = scl;
    s_leased[free_slot].leases = 1;
    i2c_buses_note();
    return s_leased[free_slot].bus;
}

esp_err_t board_io_i2c_release(i2c_master_bus_handle_t bus)
{
    i2c_buses_note();   /* also a release that leaves the pair to its other holder */
    for (int slot = 0; slot < 4; slot++) {
        if (bus && s_leased[slot].bus == bus && --s_leased[slot].leases == 0) {
            expander_note("bus:closed");
            s_leased[slot].bus = NULL;
            return i2c_del_master_bus(bus);
        }
    }
    return ESP_OK;
}

esp_err_t board_io_expander_open(i2c_master_bus_handle_t bus, board_io_expander_kind_t kind, uint8_t address,
                                 board_io_expander_handle_t *out)
{
    (void) bus;
    if (getenv("SIM_EXPANDER_ABSENT")) {
        expander_note("open:0x%02x:absent", address);
        return ESP_ERR_NOT_FOUND;
    }
    *out = calloc(1, sizeof **out);
    (*out)->kind = kind;
    (*out)->address = address;
    expander_note("open:%d@0x%02x", (int) kind, address);
    return ESP_OK;
}

void board_io_expander_close(board_io_expander_handle_t expander)
{
    if (expander) {
        expander_note("close:0x%02x", expander->address);
        free(expander);
    }
}

/* @req HW-154. SIM_REVISION=ADDRESS[:BYTE]: that address answers, and its register 0 reads BYTE; none set, no revision answers. */
static bool revision_answers(void *context, uint8_t address)
{
    (void) context;
    return getenv("SIM_REVISION") && strtol(getenv("SIM_REVISION"), NULL, 0) == address;
}

static bool revision_read(void *context, uint8_t address, uint16_t register_index, uint8_t *value)
{
    const char *colon = getenv("SIM_REVISION") ? strchr(getenv("SIM_REVISION"), ':') : NULL;
    (void) context; (void) address;
    *value = colon ? (uint8_t) atoi(colon + 1) : 0;
    return colon && register_index == 0;
}

board_io_revision_bus_t board_io_i2c_revision_asker(i2c_master_bus_handle_t bus)
{
    return (board_io_revision_bus_t) {.answers = revision_answers, .read = revision_read, .context = bus};
}


uint16_t board_io_expander_claims(board_io_expander_kind_t kind)
{
    return kind == BOARD_IO_EXPANDER_CH422G ? 0x38 : 0;
}

esp_err_t board_io_expander_set(board_io_expander_handle_t expander, int pin, bool level)
{
    expander_note("0x%02x.P%d=%d", expander->address, pin, level);
    memset(s_rises, 0, sizeof s_rises);
    return ESP_OK;
}

#if BOARD_IO_EXPANDER_HELPER
esp_err_t board_io_expander_dim(board_io_expander_handle_t expander, int pin, int level)
{
    expander_note("0x%02x.P%d~%d", expander->address, pin, level);
    return ESP_OK;
}
#endif

esp_err_t board_io_expander_release(board_io_expander_handle_t expander, int pin)
{
    expander_note("0x%02x.P%d=up", expander->address, pin);
    return ESP_OK;
}

esp_err_t i2c_master_receive(i2c_master_dev_handle_t d, uint8_t *buf, size_t n,
                             int timeout_ms)
{
    (void) timeout_ms;
    bool to = false;
    if (!world_i2c_answers(d->sda, d->scl, d->addr, &to)) {
        return ESP_FAIL;
    }
    /* A touch controller's status register moves when a finger lands. */
    memset(buf, world_touching() ? 0x81 : 0x00, n);
    return ESP_OK;
}

/* ---- spi ------------------------------------------------------------------------- */
static void route(int g, bool on)
{
    if (g >= 0 && g <= 48) {
        g_gpio.lcd[g] = on;
        strong_note(g);
        if (on) {
            world_note_drive(g, -1, true);
        }
        world_gpio_written(g);
    }
}

esp_err_t spi_bus_initialize(spi_host_device_t host, const spi_bus_config_t *c,
                             spi_dma_chan_t dma)
{
    HAL_DRIVE();
    (void) host; (void) dma;
    if (getenv("SIM_BUS_FAIL")) {   /* @req HW-152: a bring-up that stops short of a panel */
        return ESP_FAIL;
    }
    lcd_trace_spi_bus(c);
    g_lcd.sck = c->sclk_io_num;
    s_bits_over = c->sclk_io_num >= 0 && s_rises[c->sclk_io_num] % 8 ? s_rises[c->sclk_io_num] % 8 : s_bits_over;
    g_lcd.mosi = c->mosi_io_num;
    g_lcd.miso = c->miso_io_num;
    route(c->sclk_io_num, true);
    route(c->mosi_io_num, true);
    return ESP_OK;
}

/* @req HW-87 @req HW-107: SIM_XPT_CS=G puts an XPT2046 on that chip select; a finger presses the last square drawn for 20
 * samples of each 40 (SIM_XPT_FIXED=1: always the top-left one; SIM_XPT_LIGHT=1, HW-277: a light finger on the top-left square, a level of 150). The glass is upright, counts 369..3862 across, 3820..557 down. */
struct spi_device_s {   // namecheck: ok the IDF's own struct tag, declared in idf_all.h
    int chip_select;
};

static int s_mark_x, s_mark_y;
static bool s_mark_green;   /* the page says "tap the green square": a finger finds no square of another colour, in either byte order */

static void note_square(int x0, int y0, int x1, int y1, uint16_t colour)
{
    if (x1 - x0 == 48 && y1 - y0 == 48 && colour) {
        s_mark_x = x0 + 24;
        s_mark_y = y0 + 24;
        s_mark_green = colour == 0x07E0 || colour == 0xE007;
        /* SIM_ROUND_GLASS=D: a round glass D px across. A square with a corner outside it is one a person sees cut. */
        const char *glass = getenv("SIM_ROUND_GLASS");
        long side = glass ? atol(glass) : 0, across = labs(2L * s_mark_x - side) + 48, down = labs(2L * s_mark_y - side) + 48;
        if (side && across * across + down * down > side * side) {
            fprintf(stderr, "SIM: the square at %d,%d is not inside the %ld px circle\n", x0, y0, side);
            exit(3);
        }
    }
}

esp_err_t spi_bus_add_device(spi_host_device_t host, const spi_device_interface_config_t *config,
                             spi_device_handle_t *out)
{
    (void) host;
    const char *named = getenv("SIM_XPT_CS");
    *out = NULL;
    if (!named || atoi(named) != config->spics_io_num) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    *out = calloc(1, sizeof **out);
    (*out)->chip_select = config->spics_io_num;
    return ESP_OK;
}

esp_err_t spi_bus_remove_device(spi_device_handle_t device) { free(device); return ESP_OK; }

static bool spi_finger_down(int samples) { return (samples / 20) % 2 == 1 && samples > 20 && s_mark_green; }

/* The finger on the top-left square lands SIM_XPT_SLIP px to the right each time (HW-107), or its first press only SIM_XPT_SLIP_ONCE px right and down (HW-280). */
static void finger_slip(int samples, int *x, int *y)
{
    const char *always = getenv("SIM_XPT_SLIP"), *once = samples < 60 ? getenv("SIM_XPT_SLIP_ONCE") : NULL;
    if (*x == 24 && *y == 24) {
        *x += always ? atoi(always) : once ? atoi(once) : 0;
        *y += once ? atoi(once) : 0;
    }
}

static int xpt_level(uint8_t command, bool pressed)   /* Z1 (0xB0) and Z2 (0xC0) */
{
    if (command == 0xB0) {
        return pressed ? 800 : 0;
    }
    return pressed ? 3000 : 4095;
}

static int xpt_counts(uint8_t command)
{
    static int samples;
    if (command == 0xB0) {
        samples++;
    }
    bool pressed = spi_finger_down(samples);
    bool fixed = getenv("SIM_XPT_FIXED") != NULL;
    int x = fixed ? 24 : s_mark_x, y = fixed ? 24 : s_mark_y;
    finger_slip(samples, &x, &y);
    if (command != 0xD0 && command != 0x90) {
        bool light = getenv("SIM_XPT_LIGHT") && pressed && y == 24 && x == 24;
        return light ? (command == 0xB0 ? 50 : 3995) : xpt_level(command, pressed);
    }
    int width = g_lcd.fbw > 1 ? g_lcd.fbw : 240, height = g_lcd.fbh > 1 ? g_lcd.fbh : 320;
    return command == 0xD0 ? 369 + (3862 - 369) * x / (width - 1) : 3820 + (557 - 3820) * y / (height - 1);
}

/* @req HW-40: SIM_XPT_OWN=SCK,MOSI,MISO wires the XPT2046 of SIM_XPT_CS to pins of its own, clocked by hand: eight command bits in,
 * a busy bit, then twelve bits out on the falls. */
static struct { int clock, data_out, data_in, chip_select, bits; bool asked; uint32_t sent, answer; } s_own_wire;

static bool own_wired(void)
{
    if (!s_own_wire.asked) {
        s_own_wire.asked = true;
        s_own_wire.clock = s_own_wire.data_in = -1;
        const char *pins = getenv("SIM_XPT_OWN"), *select = getenv("SIM_XPT_CS");
        if (pins && select) {
            sscanf(pins, "%d,%d,%d", &s_own_wire.clock, &s_own_wire.data_out, &s_own_wire.data_in);
            s_own_wire.chip_select = atoi(select);
        }
    }
    return s_own_wire.clock >= 0;
}

static int own_wire_level(int gpio)
{
    if (!own_wired() || gpio != s_own_wire.data_in || g_gpio.out[s_own_wire.chip_select] || s_own_wire.bits <= 8) {
        return -1;
    }
    return s_own_wire.answer >> (24 - s_own_wire.bits) & 1;   /* the bit of this clock, read while it is high */
}

static void own_wire_clocked(int gpio, uint32_t level)
{
    if (!own_wired()) {
        return;
    }
    if (gpio == s_own_wire.chip_select) {
        s_own_wire.bits = 0;
        s_own_wire.sent = 0;
    }
    if (gpio != s_own_wire.clock || !level || g_gpio.out[s_own_wire.chip_select]) {
        return;
    }
    if (s_own_wire.bits < 8) {
        s_own_wire.sent = s_own_wire.sent << 1 | g_gpio.out[s_own_wire.data_out];
    }
    if (++s_own_wire.bits == 8) {
        s_own_wire.answer = (uint32_t) xpt_counts((uint8_t) s_own_wire.sent) << 3;
    }
}

esp_err_t spi_device_transmit(spi_device_handle_t device, spi_transaction_t *transaction)
{
    (void) device;
    uint16_t word = (uint16_t) (xpt_counts(transaction->tx_data[0]) << 3);
    transaction->rx_data[0] = 0;
    transaction->rx_data[1] = word >> 8;
    transaction->rx_data[2] = word & 0xFF;
    return ESP_OK;
}

esp_err_t spi_bus_free(spi_host_device_t host)
{
    (void) host;
    lcd_trace_line("spi_bus_free");
    if (g_lcd.sck >= 0) {
        s_rises[g_lcd.sck] = 0;
        level_settled(g_lcd.sck);
    }
    route(g_lcd.sck, false);
    route(g_lcd.mosi, false);
    g_lcd.sck = g_lcd.mosi = g_lcd.miso = -1;
    return ESP_OK;
}

/* ---- console transports: no UART, so console.c keeps its queue and nothing else */
/* A board with a UART bridge sees one typed line on UART0 (the page's `run`),
 * which is what relaxes native USB's 19/20 for the session (console.c,
 * pl_native_usb_relaxed); a native-USB-only board never does. */
static int s_uart_fed;

esp_err_t uart_driver_install(uart_port_t p, int rx, int tx, int qsize,
                              QueueHandle_t *q, int flags)
{
    (void) p; (void) rx; (void) tx; (void) qsize; (void) q; (void) flags;
    s_uart_fed = 0;
    return T.uart_bridge || T.native_usb ? ESP_OK : ESP_FAIL;
}

int uart_read_bytes(uart_port_t p, void *buf, uint32_t len, TickType_t wait)
{
    (void) p; (void) len; (void) wait;
    static const char RUN[] = "run\n";
    if (T.uart_bridge && s_uart_fed < (int) sizeof(RUN) - 1) {
        if (s_uart_fed == 0 && T.uart_late_ms) {
            vTaskDelay(pdMS_TO_TICKS(T.uart_late_ms));
        }
        *(char *) buf = RUN[s_uart_fed++];
        return 1;
    }
    for (;;) {
        vTaskDelay(3600u * 1000u);
    }
}

bool usb_serial_jtag_is_driver_installed(void) { return false; }
esp_err_t usb_serial_jtag_driver_install(usb_serial_jtag_driver_config_t *c)
{
    (void) c;
    return T.native_usb ? ESP_OK : ESP_FAIL;
}
int usb_serial_jtag_read_bytes(void *buf, uint32_t len, TickType_t wait)
{
    (void) len; (void) wait;
    static int fed;
    static const char RUN[] = "run\n";
    if (T.native_usb && fed < (int) sizeof(RUN) - 1) {
        *(char *) buf = RUN[fed++];
        return 1;
    }
    for (;;) {
        vTaskDelay(3600u * 1000u);
    }
}

/* ---- nvs: an in-memory namespace, which is the run's result --------------- */
static bool s_nvs_init;

esp_err_t nvs_flash_init(void) { s_nvs_init = true; return ESP_OK; }
esp_err_t nvs_flash_erase(void) { memset(&g_nvs, 0, sizeof(g_nvs)); return ESP_OK; }

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *out)
{
    (void) mode;
    if (!s_nvs_init) {
        return ESP_ERR_NVS_NOT_INITIALIZED;
    }
    if (!strcmp(ns, "probe")) {   /* @req HW-84: expander.c's switch in flight and blacklist */
        *out = 2;
        return ESP_OK;
    }
    if (strcmp(ns, "panelcfg") != 0) {
        return ESP_ERR_NOT_FOUND;
    }
    *out = 1;
    return ESP_OK;
}

/* @req HW-84. The probe namespace's strings: a few, and they outlive simulated_board_reset() as NVS does. */
static struct {
    char key[16], value[72];
} s_probe_rows[8];

static int probe_row(const char *key, bool make)
{
    int empty = -1;
    for (int index = 0; index < 8; index++) {
        if (!strcmp(s_probe_rows[index].key, key)) {
            return index;
        }
        empty = empty < 0 && !s_probe_rows[index].key[0] ? index : empty;
    }
    if (make && empty >= 0) {
        snprintf(s_probe_rows[empty].key, sizeof s_probe_rows[empty].key, "%s", key);
    }
    return make ? empty : -1;
}

esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out, size_t *length)   // namecheck: ok ESP-IDF's name
{
    int index = handle == 2 ? probe_row(key, false) : -1;
    if (index < 0 || strlen(s_probe_rows[index].value) + 1 > *length) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    snprintf(out, *length, "%s", s_probe_rows[index].value);
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    int index = handle == 2 ? probe_row(key, false) : -1;
    if (index < 0) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    memset(&s_probe_rows[index], 0, sizeof s_probe_rows[index]);
    return ESP_OK;
}

esp_err_t nvs_erase_all(nvs_handle_t h)
{
    (void) h;
    g_nvs.n_rows = 0;
    g_nvs.committed = false;
    return ESP_OK;
}

static nvs_row_t *row(const char *k)
{
    for (int i = 0; i < g_nvs.n_rows; i++) {
        if (!strcmp(g_nvs.rows[i].key, k)) {
            return &g_nvs.rows[i];
        }
    }
    if (g_nvs.n_rows >= (int) (sizeof(g_nvs.rows) / sizeof(g_nvs.rows[0]))) {
        sim_note("nvs", "more than 96 keys - row %s dropped", k);
        return NULL;
    }
    nvs_row_t *r = &g_nvs.rows[g_nvs.n_rows++];
    memset(r, 0, sizeof(*r));
    snprintf(r->key, sizeof(r->key), "%s", k);
    return r;
}

esp_err_t nvs_set_i32(nvs_handle_t h, const char *k, int32_t v)
{
    (void) h;
    nvs_row_t *r = row(k);
    if (r) { r->kind = 0; r->i = v; }
    return ESP_OK;
}

esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v)
{
    (void) h;
    nvs_row_t *r = row(k);
    if (r) { r->kind = 1; r->i = v; }
    return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t h, const char *k, const char *v)
{
    int index = h == 2 ? probe_row(k, true) : -1;
    if (h == 2) {
        if (index >= 0) {
            snprintf(s_probe_rows[index].value, sizeof s_probe_rows[index].value, "%s", v);
        }
        return index >= 0 ? ESP_OK : ESP_FAIL;
    }
    nvs_row_t *r = row(k);
    if (r) { r->kind = 2; snprintf(r->s, sizeof(r->s), "%s", v); }
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h) { (void) h; g_nvs.committed = true; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void) h; }

/* ---- esp_lcd ------------------------------------------------------------------ */
struct sim_lcd_io {
    esp_lcd_panel_io_color_trans_done_cb_t done;
    void *ctx;
    bool touch;
    int chip_select;   /* a touch part's own SPI device */
};
struct sim_lcd_panel { int dummy; };
/* @req HW-98. The e-paper fake's state (below, before draw_bitmap). */
static struct {
    bool live;
    epd_done_cb_t done;
    void *context;
    bool stuck;
    unsigned inks;   /* @req HW-251: a 4 bpp colour glass's, else 0 */
    int bits;   /* a pixel in the frame: 2 on a JD79676, else 1 */
} s_epd;
static char s_epd_log[640];   /* one entry per refresh, kept for the whole run */
struct sim_lcd_i80 { int dummy; };
static struct sim_lcd_panel s_panel_obj;
static struct sim_lcd_i80 s_i80_obj;
static struct sim_lcd_io *s_io_lcd;

static int s_drawn_width, s_drawn_height;   /* the extent the probe drew to, the frame SIM_FRAME_PPM writes */

/* @req WEB-106. SIM_FRAME_PPM=PATH: the controller's memory as the probe wrote it, over the extent it drew, one binary PPM a panel. */
static void frame_write(void)
{
    const char *path = getenv("SIM_FRAME_PPM");
    FILE *file = path && g_lcd.fb && s_drawn_width > 0 ? fopen(path, "wb") : NULL;
    if (!file) {
        return;
    }
    fprintf(file, "P6\n%d %d\n255\n", s_drawn_width, s_drawn_height);
    for (int y = 0; y < s_drawn_height; y++) {
        for (int x = 0; x < s_drawn_width; x++) {
            uint16_t word = g_lcd.fb[(size_t) y * (size_t) g_lcd.fbw + (size_t) x];
            uint8_t pixel[3] = {(uint8_t) ((word >> 11) * 255 / 31), (uint8_t) ((word >> 5 & 63) * 255 / 63), (uint8_t) ((word & 31) * 255 / 31)};
            fwrite(pixel, 1, sizeof pixel, file);
        }
    }
    fclose(file);
}

static void frame_extend(int right, int bottom)
{
    s_drawn_width = right > s_drawn_width && right <= g_lcd.fbw ? right : s_drawn_width;
    s_drawn_height = bottom > s_drawn_height && bottom <= g_lcd.fbh ? bottom : s_drawn_height;
}

/* The panel object goes; the bus and its io (torn down separately, after it,
 * by probe_panel_down) keep their pins until their own del call. */
static void lcd_forget(void)
{
    frame_write();
    s_drawn_width = s_drawn_height = 0;
    free(g_lcd.fb);
    lcd_state_t keep = g_lcd;
    memset(&g_lcd, 0, sizeof(g_lcd));
    g_lcd.sck = keep.sck; g_lcd.mosi = keep.mosi; g_lcd.miso = keep.miso;
    g_lcd.cs = keep.cs; g_lcd.dc = keep.dc; g_lcd.wr = keep.wr;
    memcpy(g_lcd.data, keep.data, sizeof(g_lcd.data));
    g_lcd.bus_width = keep.bus_width;
    g_lcd.swap_bytes = keep.swap_bytes;
    g_lcd.pclk_neg = keep.pclk_neg;
    g_lcd.dc_cmd_level = keep.dc_cmd_level;
    g_lcd.pclk_hz = keep.pclk_hz;
    g_lcd.bus = keep.bus == BUS_RGB ? 0 : keep.bus;
    g_lcd.de = g_lcd.vsync = g_lcd.hsync = g_lcd.pclk = g_lcd.rst = -1;
    for (int i = 0; i < 16; i++) {
        g_lcd.rgb_data[i] = -1;
    }
}

void simhw_reset(void)
{
    memset(&g_gpio, 0, sizeof(g_gpio));
    for (int gpio = 0; gpio < 64; gpio++) {
        g_gpio.drive[gpio] = board_io_pad_default(gpio);
    }
    free(g_lcd.fb);
    memset(&g_lcd, 0, sizeof(g_lcd));
    g_lcd.sck = g_lcd.mosi = g_lcd.miso = g_lcd.cs = g_lcd.dc = g_lcd.wr = -1;
    for (int i = 0; i < 24; i++) {
        g_lcd.data[i] = -1;
    }
    lcd_forget();
    memset(&g_nvs, 0, sizeof(g_nvs));
}

/* The panel io both buses make: the done callback, CS and the clock. */
static esp_lcd_panel_io_handle_t new_io(esp_lcd_panel_io_color_trans_done_cb_t done,
                                        void *ctx, int cs, unsigned pclk_hz)
{
    struct sim_lcd_io *io = calloc(1, sizeof(*io));
    io->done = done;
    io->ctx = ctx;
    g_lcd.cs = cs;
    g_lcd.pclk_hz = pclk_hz;
    route(cs, true);
    s_io_lcd = io;
    return io;
}

esp_err_t esp_lcd_panel_io_register_event_callbacks(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_io_callbacks_t *callbacks, void *context)
{
    struct sim_lcd_io *fake = (struct sim_lcd_io *) io;
    fake->done = callbacks->on_color_trans_done;
    fake->ctx = context;
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_io_spi(esp_lcd_spi_bus_handle_t bus,
                                   const esp_lcd_panel_io_spi_config_t *c,
                                   esp_lcd_panel_io_handle_t *out)
{
    (void) bus;
    if (c->dc_gpio_num < 0 && !c->flags.quad_mode) {   /* a touch part's own device: no display state is touched */
        struct sim_lcd_io *io = calloc(1, sizeof(*io));
        io->touch = true;
        io->chip_select = c->cs_gpio_num;
        *out = io;
        return ESP_OK;
    }
    HAL_DRIVE();
    lcd_trace_io_spi(c);
    g_lcd.bus = c->flags.quad_mode ? BUS_QSPI : BUS_SPI;
    g_lcd.dc = c->dc_gpio_num;
    route(c->dc_gpio_num, true);
    *out = new_io(c->on_color_trans_done, c->user_ctx, c->cs_gpio_num, c->pclk_hz);
    return ESP_OK;
}

esp_err_t esp_lcd_new_i80_bus(const esp_lcd_i80_bus_config_t *c,
                              esp_lcd_i80_bus_handle_t *out)
{
    HAL_DRIVE();
    lcd_trace_i80_bus(c);
    g_lcd.bus = BUS_I80;
    g_lcd.wr = c->wr_gpio_num;
    g_lcd.dc = c->dc_gpio_num;
    g_lcd.bus_width = (int) c->bus_width;
    for (int i = 0; i < 24; i++) {
        g_lcd.data[i] = i < (int) c->bus_width ? c->data_gpio_nums[i] : -1;
    }
    route(c->wr_gpio_num, true);
    route(c->dc_gpio_num, true);
    for (int i = 0; i < (int) c->bus_width; i++) {
        route(c->data_gpio_nums[i], true);
    }
    *out = &s_i80_obj;
    return ESP_OK;
}

esp_err_t esp_lcd_del_i80_bus(esp_lcd_i80_bus_handle_t b)
{
    (void) b;
    lcd_trace_line("i80_bus_del");
    route(g_lcd.wr, false);
    route(g_lcd.dc, false);
    for (int i = 0; i < g_lcd.bus_width; i++) {
        route(g_lcd.data[i], false);
        g_lcd.data[i] = -1;
    }
    g_lcd.wr = -1;
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_io_i80(esp_lcd_i80_bus_handle_t bus,
                                   const esp_lcd_panel_io_i80_config_t *c,
                                   esp_lcd_panel_io_handle_t *out)
{
    HAL_DRIVE();
    (void) bus;
    lcd_trace_io_i80(c);
    g_lcd.swap_bytes = c->flags.swap_color_bytes;
    g_lcd.pclk_neg = c->flags.pclk_active_neg;
    g_lcd.dc_cmd_level = (int) c->dc_levels.dc_cmd_level;
    *out = new_io(c->on_color_trans_done, c->user_ctx, c->cs_gpio_num, c->pclk_hz);
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_io_i2c(i2c_master_bus_handle_t bus,
                                   const esp_lcd_panel_io_i2c_config_t *c,
                                   esp_lcd_panel_io_handle_t *out)
{
    (void) bus; (void) c;
    struct sim_lcd_io *io = calloc(1, sizeof(*io));
    io->touch = true;
    *out = io;
    return ESP_OK;
}

esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io)
{
    if (io && !io->touch) {
        lcd_trace_line("io_del");
        route(g_lcd.cs, false);
        route(g_lcd.dc, false);
        g_lcd.cs = g_lcd.dc = -1;
        if (io == s_io_lcd) {
            s_io_lcd = NULL;
        }
    }
    free(io);
    return ESP_OK;
}

static const char *driver_trace_name(int driver)
{
    static const char *const NAMES[] = {"none", "ili9341", "ili9488", "st7789", "st7796", "gc9a01", "st7735", "hx8357d", "ssd1963", "ssd1351", "gc9107", "axs15231b", "sh8601", "co5300"};
    return NAMES[driver];
}

static esp_err_t new_traced_panel(int driver, const esp_lcd_panel_dev_config_t *config, int quad, int buffer,
                                  esp_lcd_panel_handle_t *out)
{
    lcd_trace_panel_new(driver_trace_name(driver), config, quad, buffer);
    g_lcd.exists = true;
    g_lcd.driver = driver;
    g_lcd.rst = config->reset_gpio_num;
    g_lcd.bgr = config->rgb_ele_order == LCD_RGB_ELEMENT_ORDER_BGR;
    route(config->reset_gpio_num, true);
    *out = &s_panel_obj;
    return ESP_OK;
}

static esp_err_t new_panel(int driver, const esp_lcd_panel_dev_config_t *config, int buffer, esp_lcd_panel_handle_t *out)
{
    return new_traced_panel(driver, config, -1, buffer, out);
}

esp_err_t esp_lcd_new_panel_ili9341(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_panel_dev_config_t *c,
                                    esp_lcd_panel_handle_t *out)
{ (void) io; return new_panel(DRV_9341, c, -1, out); }
esp_err_t esp_lcd_new_panel_st7789(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *c,
                                   esp_lcd_panel_handle_t *out)
{ (void) io; return new_panel(DRV_7789, c, -1, out); }
esp_err_t esp_lcd_new_panel_st7796(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *c,
                                   esp_lcd_panel_handle_t *out)
{ (void) io; return new_panel(DRV_7796, c, -1, out); }
esp_err_t esp_lcd_new_panel_gc9a01(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *c,
                                   esp_lcd_panel_handle_t *out)
{ (void) io; return new_panel(DRV_9A01, c, -1, out); }
/* board_io_rgb666.c only wraps the driver below (HW-283). */
esp_err_t board_io_rgb666_new(esp_lcd_panel_io_handle_t io, esp_lcd_panel_handle_t inner, esp_lcd_panel_handle_t *out)
{
    (void) io;
    *out = inner;
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_ili9488(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_panel_dev_config_t *c,
                                    size_t buffer_size, esp_lcd_panel_handle_t *out)
{ (void) io; return new_panel(DRV_9488, c, (buffer_size != 0), out); }

/* board_io_rgb.c links for the shared panel code; the probe never asks for the vsync restart. */
esp_err_t esp_lcd_rgb_panel_restart(esp_lcd_panel_handle_t panel) { (void) panel; return ESP_OK; }
esp_err_t esp_lcd_rgb_panel_register_event_callbacks(esp_lcd_panel_handle_t panel, const esp_lcd_rgb_panel_event_callbacks_t *callbacks,
                                                     void *context)
{ (void) panel; (void) callbacks; (void) context; return ESP_OK; }

esp_err_t esp_lcd_new_rgb_panel(const esp_lcd_rgb_panel_config_t *c,
                                esp_lcd_panel_handle_t *out)
{
    HAL_DRIVE();
    lcd_trace_rgb(c);
    g_lcd.bus = BUS_RGB;
    g_lcd.exists = true;
    g_lcd.de = c->de_gpio_num;
    g_lcd.vsync = c->vsync_gpio_num;
    g_lcd.hsync = c->hsync_gpio_num;
    g_lcd.pclk = c->pclk_gpio_num;
    for (int i = 0; i < 16; i++) {
        g_lcd.rgb_data[i] = c->data_gpio_nums[i];
    }
    const esp_lcd_rgb_timing_t *t = &c->timings;
    g_lcd.t.pclk_hz = (int) t->pclk_hz;
    g_lcd.t.h_res = (int) t->h_res;
    g_lcd.t.v_res = (int) t->v_res;
    g_lcd.t.hsync_pulse_width = (int) t->hsync_pulse_width;
    g_lcd.t.hsync_back_porch = (int) t->hsync_back_porch;
    g_lcd.t.hsync_front_porch = (int) t->hsync_front_porch;
    g_lcd.t.vsync_pulse_width = (int) t->vsync_pulse_width;
    g_lcd.t.vsync_back_porch = (int) t->vsync_back_porch;
    g_lcd.t.vsync_front_porch = (int) t->vsync_front_porch;
    g_lcd.t.hsync_idle_low = t->flags.hsync_idle_low;
    g_lcd.t.vsync_idle_low = t->flags.vsync_idle_low;
    g_lcd.t.de_idle_high = t->flags.de_idle_high;
    g_lcd.t.pclk_active_neg = t->flags.pclk_active_neg;
    g_lcd.fbw = (int) t->h_res;
    g_lcd.fbh = (int) t->v_res;
    g_lcd.fb = calloc((size_t) g_lcd.fbw * (size_t) g_lcd.fbh, sizeof(uint16_t));
    /* The real driver logs and carries on for a pin it cannot route, so
     * routing here follows the reservation table rather than refusing. */
    route(c->de_gpio_num, true);
    route(c->vsync_gpio_num, true);
    route(c->hsync_gpio_num, true);
    route(c->pclk_gpio_num, true);
    for (int i = 0; i < 16; i++) {
        route(c->data_gpio_nums[i], true);
    }
    *out = &s_panel_obj;
    return ESP_OK;
}

#if SOC_MIPI_DSI_SUPPORTED
static const char *s_dsi_controller;

const char *board_io_dsi_driven_controller(void)
{
    return s_dsi_controller;
}

/* SIM_DSI_FAIL=1: the panel does not come up. The frame is the panel's size, as the DPI panel's PSRAM frame is. */
esp_err_t board_io_dsi_open(const board_io_dsi_t *config, esp_lcd_panel_handle_t *panel, esp_lcd_panel_io_handle_t *command_io)
{
    HAL_DRIVE();
    s_dsi_controller = config->controller;
    expander_note("dsi:open:%s@%dx%d/%dx%d/ldo%d:%d/pclk%d/sync%d,%d,%d,%d,%d,%d/rst%d%s", config->controller, config->width, config->height, config->lanes, config->lane_mbps,
                  config->ldo_channel, config->ldo_millivolts, config->pclk_hz, config->sync.hsync_pulse, config->sync.hsync_back, config->sync.hsync_front, config->sync.vsync_pulse,
                  config->sync.vsync_back, config->sync.vsync_front, config->reset_gpio, config->bgr ? "/bgr" : "");
    if (getenv("SIM_DSI_FAIL")) {
        return ESP_FAIL;
    }
    g_lcd.bus = BUS_DSI;
    g_lcd.exists = true;
    g_lcd.fbw = config->width;
    g_lcd.fbh = config->height;
    g_lcd.fb = calloc((size_t) g_lcd.fbw * (size_t) g_lcd.fbh, sizeof(uint16_t));
    g_lcd.started = true;
    world_lcd_started();
    struct sim_lcd_io *io = calloc(1, sizeof *io);
    io->touch = true;
    *command_io = io;
    *panel = &s_panel_obj;
    return ESP_OK;
}

void board_io_dsi_close(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t command_io)
{
    expander_note("dsi:close");
    esp_lcd_panel_del(panel);
    free(command_io);
}
#endif

esp_err_t esp_lcd_panel_reset(esp_lcd_panel_handle_t panel)
{
    (void) panel;
    HAL_DRIVE();
    lcd_trace_line("panel_reset");
    return ESP_OK;
}

esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t p)
{
    HAL_DRIVE();
    (void) p;
    lcd_trace_line("panel_init");
    if (g_lcd.bus != BUS_RGB && !s_epd.live) {   /* an e-paper's bytes are components/board_io/test's epd.trace */
        lcd_trace_panel_init(driver_trace_name(g_lcd.driver), g_lcd.bgr);
    }
    if (g_lcd.bus != BUS_RGB && !g_lcd.fb) {
        /* The controller's own frame memory, addressed in its native order:
         * sized generously so any window the probe opens lands somewhere. */
        g_lcd.fbw = 1024;
        g_lcd.fbh = 1024;
        g_lcd.fb = calloc((size_t) g_lcd.fbw * (size_t) g_lcd.fbh, sizeof(uint16_t));
    }
    g_lcd.started = true;
    world_lcd_started();
    return ESP_OK;
}

esp_err_t esp_lcd_panel_del(esp_lcd_panel_handle_t p)
{
    (void) p;
    s_epd.live = false;
    s_epd.stuck = false;
    lcd_trace_line("panel_del");
    if (g_lcd.bus == BUS_RGB) {
        route(g_lcd.de, false);
        route(g_lcd.vsync, false);
        route(g_lcd.hsync, false);
        route(g_lcd.pclk, false);
        for (int i = 0; i < 16; i++) {
            route(g_lcd.rgb_data[i], false);
        }
    } else {
        route(g_lcd.rst, false);
    }
    lcd_forget();
    world_lcd_stopped();
    return ESP_OK;
}

/* ---- epd_panel.c, the probe's side (HW-98): board_io's own bytes are components/board_io/test's; here the frame and the pins ---- */

esp_err_t epd_panel_new(esp_lcd_panel_io_handle_t io, const epd_panel_config_t *config, esp_lcd_panel_handle_t *out)
{
    (void) io;
    HAL_DRIVE();
    bool busy_low = config->controller == EPD_UC8179 || config->controller == EPD_JD79676 || config->controller == EPD_FOUR_BIT;   /* SSD1677 too only once it reads as an SSD2677 */
    lcd_trace_line("panel_new driver=%s reset=%d busy=%d size=%dx%d colour=%d",
                   config->controller == EPD_FOUR_BIT ? "epd_colour" : config->controller == EPD_UC8179 ? "uc8179" : config->controller == EPD_JD79676 ? "jd79676" : "ssd1683",
                   config->rst, config->busy, config->width, config->height, config->colour);
    gpio_config_t reset_pin = {.pin_bit_mask = 1ULL << config->rst, .mode = GPIO_MODE_OUTPUT};
    gpio_config_t busy_pin = {.pin_bit_mask = 1ULL << config->busy, .mode = GPIO_MODE_INPUT,
                              .pull_down_en = !busy_low, .pull_up_en = busy_low};
    if (config->rst >= 0) {
        gpio_config(&reset_pin);
    }
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
    for (int side = 0; config->profile && config->profile->dual && side < 2; side++) {   /* epd_panel.c's start() */
        gpio_config_t select_pin = {.pin_bit_mask = 1ULL << config->chip_selects[side], .mode = GPIO_MODE_OUTPUT};
        gpio_set_level(config->chip_selects[side], 1);
        gpio_config(&select_pin);
    }
#endif
    gpio_config(&busy_pin);
    g_lcd.exists = true;
    g_lcd.rst = config->rst;
    memset(&s_epd, 0, sizeof s_epd);
    s_epd.live = true;
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
    for (int ink = 0; config->controller == EPD_FOUR_BIT && ink < EPD_COLOUR_INKS; ink++) {
        s_epd.inks |= (config->profile->codes[ink] != EPD_COLOUR_NO_INK) << ink;
    }
#endif
    s_epd.bits = config->controller == EPD_JD79676 ? 2 : 1;
    *out = &s_panel_obj;
    return ESP_OK;
}

void epd_panel_on_done(esp_lcd_panel_handle_t panel, epd_done_cb_t callback, void *context)
{
    (void) panel;
    s_epd.done = callback;
    s_epd.context = context;
}

unsigned epd_panel_inks(esp_lcd_panel_handle_t panel)
{
    (void) panel;
    return s_epd.inks;
}

bool epd_panel_busy(esp_lcd_panel_handle_t panel)
{
    (void) panel;
    return s_epd.stuck;
}

/* @req HW-251: 4 bpp inks, two a byte; the first row's inks in the order they appear, and its ink changes. */
static esp_err_t epd_draw_inks(int x0, int y0, int x1, int y1, const uint8_t *frame)
{
    int width = x1 - x0, height = y1 - y0;
    unsigned long white = 0;
    char order[EPD_COLOUR_INKS + 1] = "";
    int edges = 0;
    for (int x = 0; x < width; x++) {
        int ink = frame[x / 2] >> (x % 2 ? 0 : 4) & 0x0f;
        edges += x > 0 && ink != (frame[(x - 1) / 2] >> ((x - 1) % 2 ? 0 : 4) & 0x0f);
        if (!strchr(order, '0' + ink) && strlen(order) < EPD_COLOUR_INKS) {
            order[strlen(order)] = (char) ('0' + ink);
        }
    }
    for (size_t at = 0; at < (size_t) width / 2 * (size_t) height; at++) {
        white += (frame[at] >> 4) == EPD_COLOUR_WHITE;
        white += (frame[at] & 0x0f) == EPD_COLOUR_WHITE;
    }
    snprintf(s_epd_log + strlen(s_epd_log), sizeof s_epd_log - strlen(s_epd_log), "%s%dx%d:inks=%s,white=%lu,edges=%d",
             s_epd_log[0] ? " " : "", width, height, order, white, edges);
    lcd_trace_line("epd_draw %d,%d-%d,%d", x0, y0, x1, y1);
    if (s_epd.done && !getenv("SIM_EPD_SILENT")) {
        s_epd.done(s_epd.context);
    }
    return ESP_OK;
}

int epd_panel_cap_ms(esp_lcd_panel_handle_t panel)
{
    (void) panel;
    return 10000;
}

int epd_panel_pixel_bits(esp_lcd_panel_handle_t panel)
{
    (void) panel;
    return s_epd.bits;
}

/* Pixel x of a row: 1 is white at 1 bpp and at 2 (JD79676's code 01). */
static int epd_pixel(const uint8_t *row, int x)
{
    int bit = x * s_epd.bits;
    return row[bit / 8] >> (8 - s_epd.bits - bit % 8) & ((1 << s_epd.bits) - 1);
}

/* The driver takes a whole frame of s_epd.bits a pixel, 1 = white; SIM_EPD_STUCK keeps BUSY high through the cap, SIM_EPD_SILENT never calls back. */
static esp_err_t epd_draw_frame(int x0, int y0, int x1, int y1, const uint8_t *frame)
{
    HAL_DRIVE();
    if (s_epd.inks) {
        return epd_draw_inks(x0, y0, x1, y1, frame);
    }
    int width = x1 - x0, height = y1 - y0, row_bytes = width * s_epd.bits / 8, edges = 0;
    unsigned long white = 0;
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            white += epd_pixel(frame + y * row_bytes, x) == 1;
        }
    }
    for (int x = 1; x < width; x++) {
        edges += epd_pixel(frame, x) != epd_pixel(frame, x - 1);
    }
    snprintf(s_epd_log + strlen(s_epd_log), sizeof s_epd_log - strlen(s_epd_log), "%s%dx%d:white=%lu,tl=%d,br=%d,edges=%d",
             s_epd_log[0] ? " " : "", width, height, white, epd_pixel(frame, 0) == 1,
             epd_pixel(frame + (size_t) (height - 1) * row_bytes, width - 1) == 1, edges);
    lcd_trace_line("epd_draw %d,%d-%d,%d", x0, y0, x1, y1);
    s_epd.stuck = getenv("SIM_EPD_STUCK") != NULL;
    if (s_epd.done && !getenv("SIM_EPD_SILENT")) {
        s_epd.done(s_epd.context);
    }
    return ESP_OK;
}

void epd_text(char *out, size_t size)
{
    snprintf(out, size, "%s", s_epd_log);
}

esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t p, int x0, int y0,
                                    int x1, int y1, const void *data)
{
    if (s_epd.live) {
        (void) p;
        return epd_draw_frame(x0, y0, x1, y1, data);
    }
    HAL_DRIVE();
    (void) p;
    lcd_trace_draw(x0, y0, x1, y1);
    frame_extend(x1, y1);
    const uint16_t *px = data;
    int w = x1 - x0;
    note_square(x0, y0, x1, y1, px[0]);
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            if (g_lcd.fb && x >= 0 && y >= 0 && x < g_lcd.fbw && y < g_lcd.fbh) {
                g_lcd.fb[(size_t) y * (size_t) g_lcd.fbw + (size_t) x]
                    = px[(y - y0) * w + (x - x0)];
            }
        }
    }
    if (s_io_lcd && s_io_lcd->done && g_lcd.bus != BUS_RGB) {
        s_io_lcd->done(s_io_lcd, NULL, s_io_lcd->ctx);
    }
    world_lcd_changed();
    return ESP_OK;
}

esp_err_t esp_lcd_panel_swap_xy(esp_lcd_panel_handle_t p, bool swap)
{ (void) p; lcd_trace_line("panel_swap_xy %d", swap); g_lcd.swap_xy = swap; world_lcd_changed(); return ESP_OK; }
esp_err_t esp_lcd_panel_mirror(esp_lcd_panel_handle_t p, bool mx, bool my)
{ (void) p; lcd_trace_line("panel_mirror %d %d", mx, my); g_lcd.mirror_x = mx; g_lcd.mirror_y = my; world_lcd_changed(); return ESP_OK; }
esp_err_t esp_lcd_panel_set_gap(esp_lcd_panel_handle_t p, int x, int y)
{ (void) p; lcd_trace_line("panel_gap %d %d", x, y); g_lcd.gap_x = x; g_lcd.gap_y = y; world_lcd_changed(); return ESP_OK; }
esp_err_t esp_lcd_panel_invert_color(esp_lcd_panel_handle_t p, bool on)
{ (void) p; lcd_trace_line("panel_invert %d", on); g_lcd.invert = on; world_lcd_changed(); return ESP_OK; }
esp_err_t esp_lcd_panel_disp_on_off(esp_lcd_panel_handle_t p, bool on)
{ (void) p; lcd_trace_line("panel_disp_on %d", on); g_lcd.disp_on = on; world_lcd_changed(); return ESP_OK; }

/* ---- touch: taps land where the operator puts a finger ------------------- */

/* @req HW-123. SIM_TOUCH_PART=NAME[@ADDR,ADDR] answers as the one I2C family NAME (a GT911 only at the addresses listed); every open is logged "name@addr reset=N;". Unset, an FT5x06 answers. */
static bool part_answers(const char *family, int address)
{
    const char *named = getenv("SIM_TOUCH_PART");
    size_t length = strlen(family);
    if (!named) {
        return !strcmp(family, "FT5x06");
    }
    if (strncasecmp(named, family, length) || (named[length] && named[length] != '@')) {
        return false;
    }
    for (const char *list = named[length] ? named + length + 1 : NULL; list; list = strchr(list, ',') ? strchr(list, ',') + 1 : NULL) {
        if ((int) strtol(list, NULL, 0) == address) {
            return true;
        }
    }
    return !named[length];
}

static void touch_log(const char *format, ...);

static esp_err_t handle_new(const esp_lcd_touch_config_t *config, esp_lcd_touch_handle_t *out)
{
    struct sim_touch *t = calloc(1, sizeof(*t));
    t->config = *config;
    *out = t;
    return ESP_OK;
}

static esp_err_t part_new(const char *family, int address, const esp_lcd_touch_config_t *config, esp_lcd_touch_handle_t *out)
{
    if (getenv("SIM_TOUCH_PART")) {
        touch_log("%s@0x%02x reset=%d;", family, address, config->rst_gpio_num);
    }
    return part_answers(family, address) ? handle_new(config, out) : ESP_FAIL;
}

esp_err_t esp_lcd_touch_new_i2c_ft5x06(esp_lcd_panel_io_handle_t io,
                                       const esp_lcd_touch_config_t *c,
                                       esp_lcd_touch_handle_t *out)
{
    (void) io;
    return part_new("FT5x06", 0, c, out);
}

esp_err_t esp_lcd_touch_new_i2c_gt911(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *c,
                                      esp_lcd_touch_handle_t *out)
{
    (void) io;
    const esp_lcd_touch_io_gt911_config_t *own = c->driver_data;
    return part_new("GT911", own ? own->dev_addr : 0, c, out);
}

esp_err_t esp_lcd_touch_new_spi_stmpe610(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config,
                                         esp_lcd_touch_handle_t *out)
{
    return part_new("STMPE610", io->chip_select, config, out);
}

esp_err_t esp_lcd_touch_new_spi_xpt2046(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config,
                                        esp_lcd_touch_handle_t *out)
{
    return part_new("XPT2046", io->chip_select, config, out);
}

/* @req HW-123. SIM_CST816=<hex id>|none scripts a CST816 with the registry driver's traffic (reset, 0xA7, five bytes at 0x02), logged. */
static char s_touch_log[700];

static void touch_log(const char *format, ...)
{
    size_t used = strlen(s_touch_log);
    va_list args;
    va_start(args, format);
    if (used + 40 < sizeof s_touch_log) {
        vsnprintf(s_touch_log + used, sizeof s_touch_log - used, format, args);
    }
    va_end(args);
}

const char *touch_script_log(void) { return s_touch_log; }

static int cst816_id(void)
{
    const char *named = getenv("SIM_CST816");
    return named && strcmp(named, "none") ? (int) strtol(named, NULL, 16) : -1;
}

esp_err_t esp_lcd_touch_new_i2c_cst816s(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *c,
                                        esp_lcd_touch_handle_t *out)
{
    touch_log("reset=%d;", c->rst_gpio_num);
    uint8_t id = 0;
    if (!getenv("SIM_CST816") || esp_lcd_panel_io_rx_param(io, 0xA7, &id, 1) != ESP_OK) {
        return ESP_FAIL;
    }
    return handle_new(c, out);
}

esp_err_t esp_lcd_new_panel_axs15231b(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *c,
                                      esp_lcd_panel_handle_t *out)
{
    (void) io;
    const axs15231b_vendor_config_t *vendor = c->vendor_config;
    return new_traced_panel(DRV_AXS15231B, c, vendor->flags.use_qspi_interface, -1, out);
}

esp_err_t esp_lcd_new_panel_sh8601(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *c,
                                   esp_lcd_panel_handle_t *out)
{
    (void) io;
    const sh8601_vendor_config_t *vendor = c->vendor_config;
    return new_traced_panel(DRV_SH8601, c, vendor->flags.use_qspi_interface, -1, out);
}

esp_err_t esp_lcd_new_panel_co5300(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *c,
                                   esp_lcd_panel_handle_t *out)
{
    (void) io;
    const co5300_vendor_config_t *vendor = c->vendor_config;
    return new_traced_panel(DRV_CO5300, c, vendor->flags.use_qspi_interface, -1, out);
}

esp_err_t esp_lcd_new_panel_st7735(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config,
                                   esp_lcd_panel_handle_t *out)
{ (void) io; return new_panel(DRV_7735, config, -1, out); }

static int dcs_driver(const dcs_panel_config_t *config)
{
    static const struct { board_io_panel_kind_t kind; int driver; } ROWS[] = {
        {BOARD_IO_PANEL_SSD1963, DRV_1963}, {BOARD_IO_PANEL_SSD1351, DRV_1351}, {BOARD_IO_PANEL_GC9107, DRV_9107}, {BOARD_IO_PANEL_HX8357D, DRV_8357D}};
    for (size_t row = 0; row < sizeof ROWS / sizeof ROWS[0]; row++) {
        if (config->init == board_io_sequence(ROWS[row].kind)->commands) {
            return ROWS[row].driver;
        }
    }
    return DRV_NONE;
}

esp_err_t dcs_panel_new(esp_lcd_panel_io_handle_t io, const dcs_panel_config_t *config, esp_lcd_panel_handle_t *out)
{
    (void) io;
    esp_lcd_panel_dev_config_t device = lcd_trace_dcs_device(config);
    int driver = dcs_driver(config);
    return new_panel(driver, &device, -1, out);
}

esp_err_t esp_lcd_touch_new_i2c_tt21100(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config,
                                        esp_lcd_touch_handle_t *out)
{
    (void) io;
    return part_new("TT21100", 0, config, out);
}

esp_err_t esp_lcd_touch_new_i2c_gt1151(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config,
                                       esp_lcd_touch_handle_t *out)
{
    (void) io;
    return part_new("GT1151", 0, config, out);
}

esp_err_t esp_lcd_touch_new_i2c_cst328(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *c,
                                       esp_lcd_touch_handle_t *out)
{
    (void) io;
    return part_new("CST328", 0, c, out);
}

esp_err_t esp_lcd_touch_new_i2c_axs15231b(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *c,
                                          esp_lcd_touch_handle_t *out)
{
    (void) io;
    return part_new("AXS15231B", 0, c, out);
}

esp_err_t esp_lcd_touch_new_i2c_st7123(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *c,
                                       esp_lcd_touch_handle_t *out)
{
    (void) io;
    return part_new("ST7123", 0, c, out);
}

/* board_io_chsc6x.c is not built here. */
esp_err_t board_io_touch_new_chsc6x(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *c,
                                    esp_lcd_touch_handle_t *out)
{
    (void) io;
    return part_new("CHSC6x", 0, c, out);
}

esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int command, const void *parameters, size_t size)
{
    HAL_DRIVE();
    (void) io;
    if (getenv("SIM_CST816") && size == 1) {
        touch_log("tx %02x=%02x;", command, *(const uint8_t *) parameters);
    }
    return ESP_OK;
}

esp_err_t esp_lcd_panel_io_rx_param(esp_lcd_panel_io_handle_t io, int command, void *parameters, size_t size)
{
    (void) io;
    int id = cst816_id();
    if (getenv("SIM_CST816") && command == 0xA7 && size == 1) {
        touch_log(id < 0 ? "rx a7 nack;" : "rx a7=%02x;", id);
        *(uint8_t *) parameters = (uint8_t) id;
        return id < 0 ? ESP_FAIL : ESP_OK;
    }
    if (getenv("SIM_TOUCH_PART") && !strncasecmp(getenv("SIM_TOUCH_PART"), "GT911", 5) && command == 0x8140 && size == 4) {
        /* The product id (SIM_GT911_ID=9271 a GT9271); the range at 0x8048 stays unreadable and is logged by board_io. */
        const char *product = getenv("SIM_GT911_ID") ? getenv("SIM_GT911_ID") : "911";
        memset(parameters, 0, 4);
        memcpy(parameters, product, strnlen(product, 4));
        return ESP_OK;
    }
    return ESP_FAIL;
}

esp_err_t esp_lcd_touch_del(esp_lcd_touch_handle_t t) { free(t); return ESP_OK; }

/* @req HW-194 */
/* SIM_TOUCH_GLASS=W,H (the map's): a finger where the square landed on the glass, reported in the glass's own frame. */
static void glass_point(bool pressed, int *x, int *y)
{
    const char *frame = getenv("SIM_TOUCH_GLASS");
    int draw_width = 0, draw_height = 0;
    if (!pressed || !frame || sscanf(frame, "%d,%d", &draw_width, &draw_height) != 2) {
        return;
    }
    int glass_width = g_lcd.swap_xy ? draw_height : draw_width, glass_height = g_lcd.swap_xy ? draw_width : draw_height;
    int across = g_lcd.swap_xy ? *y : *x, down = g_lcd.swap_xy ? *x : *y;
    *x = g_lcd.mirror_x ? glass_width - across : across;
    *y = g_lcd.mirror_y ? glass_height - down : down;
}

/* @req HW-107. SIM_TOUCH_TAPS=t;t;..., each `m` (on the mark) or `X,Y`, one per tap in order and `m` after the last; SIM_TOUCH_OFFSET=DX,DY moves every finger by that much. */
static void finger_point(int tap, int *x, int *y)
{
    const char *script = getenv("SIM_TOUCH_TAPS");
    int offset_x = 0, offset_y = 0;
    for (int skipped = 0; script && skipped < tap; skipped++) {
        script = strchr(script, ';');
        script = script ? script + 1 : NULL;
    }
    if (script && *script != 'm') {
        sscanf(script, "%d,%d", x, y);
    }
    if (getenv("SIM_TOUCH_OFFSET") && sscanf(getenv("SIM_TOUCH_OFFSET"), "%d,%d", &offset_x, &offset_y) == 2) {
        *x += offset_x;
        *y += offset_y;
    }
}

/* @req HW-107. SIM_TOUCH_WIRING=SWAP,MX,MY,W,H: the controller is wired so that board_io's read through that triple lands the finger where it is;
 * the point is moved back through the triple, over the maxima it frames, into the controller's own counts. */
static void wired_point(int *x, int *y)
{
    int swap, mirror_x, mirror_y, width, height;
    if (!getenv("SIM_TOUCH_WIRING") || sscanf(getenv("SIM_TOUCH_WIRING"), "%d,%d,%d,%d,%d", &swap, &mirror_x, &mirror_y, &width, &height) != 5) {
        return;
    }
    int x_max = swap ? height : width, y_max = swap ? width : height;
    int before_x = swap ? *y : *x, before_y = swap ? *x : *y;
    *x = mirror_x ? x_max - before_x : before_x;
    *y = mirror_y ? y_max - before_y : before_y;
}

esp_err_t esp_lcd_touch_read_data(esp_lcd_touch_handle_t t)
{
    int x, y;
    static int reads;
    if (getenv("SIM_TOUCH_MARK")) {   /* @req HW-107: a finger on the last square drawn, 3 reads on, 3 off */
        x = s_mark_x;
        y = s_mark_y;
        t->pressed = (++reads / 3) % 2 == 1 && s_mark_green;
        finger_point(reads / 6, &x, &y);
        wired_point(&x, &y);
    } else {
        t->pressed = world_tap(&x, &y);
    }
    glass_point(t->pressed, &x, &y);
    if (t->pressed && getenv("SIM_CST816")) {   /* the 5-byte frame at 0x02: count, then 12-bit x and y (high nibble first) */
        uint8_t frame[6] = {1, (uint8_t) (x >> 8 & 0x0F), (uint8_t) x, (uint8_t) (y >> 8 & 0x0F), (uint8_t) y, 0};
        touch_log("rx 02 %02x%02x%02x%02x%02x;", frame[0], frame[1], frame[2], frame[3], frame[4]);
        x = (frame[1] & 0x0F) << 8 | frame[2];
        y = (frame[3] & 0x0F) << 8 | frame[4];
    }
    if (t->pressed) {
        /* What the driver reports: raw controller coordinates with the configured
         * transform applied in esp_lcd_touch's order - mirror against the maxima, then swap. */
        if (t->config.flags.mirror_x) { x = t->config.x_max - x; }
        if (t->config.flags.mirror_y) { y = t->config.y_max - y; }
        if (t->config.flags.swap_xy) { int s = x; x = y; y = s; }
        t->x = x;
        t->y = y;
    }
    return ESP_OK;
}

esp_err_t esp_lcd_touch_get_data(esp_lcd_touch_handle_t t,
                                 esp_lcd_touch_point_data_t *pts, uint8_t *cnt,
                                 uint8_t max)
{
    (void) max;
    *cnt = t->pressed ? 1 : 0;
    if (t->pressed) {
        pts[0].x = (uint16_t) t->x;
        pts[0].y = (uint16_t) t->y;
    }
    return ESP_OK;
}

/* pinchar.c times pins on the CPU cycle counter, so it is replaced here and says so in every transcript. */
#include "probe.h"

void probe_pins_characterise(int only_gpio, const probe_board_t *board)
{
    (void) only_gpio; (void) board;
    probe_emitf("{\"t\":\"note\",\"msg\":\"host backtest: pin characterisation "
                "is not modelled\"}");
}

/* @req HW-96. The pin race's loads from each pad's RC network, one sample per 50 ns; 0 never flips. */
int race_model_samples(int gpio, bool rising)
{
    int crossing = world_pad_race_nanoseconds(gpio, rising);
    return crossing < 0 ? 0 : 1 + crossing / 50;
}

/* The fingerprint's quick sweep from each pad's RC network (world_pad_decay); the full one and the console's own are not modelled. */
void probe_pins_decay_sweep(const char **state, const probe_decay_opts_t *opts)
{
    if (!state || !opts || !opts->quick || !opts->on_pin) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"host backtest: only the fingerprint's quick decay sweep "
                    "is modelled\"}");
        return;
    }
    bool classic = T.chip == PL_CHIP_ESP32;
    if (opts->scan) {
        *opts->scan = (bfp_decay_scan_t) {.quick = true, .descending = opts->descending, .cap_us = BFP_DECAY_CAP_US,
                                          .pull_cap_us = 1000, .trials = 1, .temp_dc = classic ? BFP_TEMP_NONE : 243,
                                          .id = opts->sid, .input = classic ? "gpio_in" : "dedic",
                                          .poll_cycles = classic ? 1525 : 150, .floor_cycles = -1};
    }
    for (int index = 0; index < 49; index++) {
        int gpio = opts->descending ? 48 - index : index;
        if (state[gpio] && !probe_pin_is_dangerous(gpio)) {
            bfp_decay_obs_t observation;
            world_pad_decay(gpio, &observation);
            opts->on_pin(opts->ctx, &observation);
        }
    }
}
