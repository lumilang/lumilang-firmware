/*
 * ctrl_health() cut out of ctrl_channel.c, every source it reads faked: `widest` fills each field to its widest, `bench` is an
 * esp32s3 or esp32p4 after an agent-control restart (DEV-41) with PSRAM and five NVS namespaces, as display-fleet#4748 saw it.
 * Prints the line ctrl_health() gives a buffer of `size`, or FALSE. test_control_health.py parses every size.
 * @req DEV-12 @req DEV-56 @req UI-21 @req OTA-21
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define MALLOC_CAP_DEFAULT 1
#define MALLOC_CAP_INTERNAL 2
#define PANEL_TIME_SYNCED 2
#define PANEL_UPDATE_CHANNEL 1
#define NVS_USAGE_TOP 5
#define PANEL_HEALTH_CPU 1u
#define PANEL_HEALTH_PSRAM 2u
#define PANEL_HEALTH_TEMPERATURE 4u

static bool s_wide;
#ifdef CONFIG_IDF_TARGET_ESP32P4
#define CHIP "esp32p4"
#else
#define CHIP "esp32s3"
#endif
#define PANEL_TARGET (s_wide ? "esp32s3-4mb-quad" : CHIP)

typedef struct { uint32_t total_size, free_size, free_biggest_size, frag_pct, max_used; } lv_mem_monitor_t;
typedef struct { uint32_t refr_ms, poll_gap_ms, read_gap_ms, flushes; } panel_perf_t;   // namecheck: ok panel.h's fields
typedef struct { uint32_t used, free, total, namespaces; struct { char name[16]; uint32_t entries; } top[NVS_USAGE_TOP]; } nvs_usage_t;
typedef struct { const char *id; } plug_entry_t;
typedef struct { unsigned have; int32_t cpu, psram, psram_min, temperature; } panel_health_figures_t;
typedef struct { uint32_t jobs, max_us, p99_us, guarded, timeouts, recoveries, backoff_ms; } board_io_ppa_stats_t;
typedef struct { uint32_t frames, late, gap_max_us, gated, gate_wait_max_us, gate_timeouts; } board_io_frame_stats_t;

#define WIDEST 4294967295u
static uint32_t wide(uint32_t usual) { return s_wide ? WIDEST : usual; }
static const char *text(const char *usual, const char *widest) { return s_wide ? widest : usual; }

static void lv_mem_monitor(lv_mem_monitor_t *monitor) { *monitor = (lv_mem_monitor_t) { wide(98304), wide(60000), wide(50000), s_wide ? 100 : 3, wide(41000) }; }
static int64_t esp_timer_get_time(void) { return s_wide ? INT64_MAX / 2 : 3600000000LL; }
static int esp_reset_reason(void) { return s_wide ? 10 : 3; }
static uint32_t esp_get_free_heap_size(void) { return wide(6071807); }
static uint32_t esp_get_minimum_free_heap_size(void) { return wide(6023336); }
static size_t heap_caps_get_largest_free_block(int caps) { (void) caps; return wide(5767168); }
static size_t heap_caps_get_free_size(int caps) { (void) caps; return wide(251399); }
static size_t heap_caps_get_minimum_free_size(int caps) { (void) caps; return wide(205436); }
static const char *panel_ota_running_version(void) { return text("0.1.3+18fe0b2a.42", "0.1.3+18fe0b2a.dev-1234567890123"); }
__attribute__((unused)) static int esp_app_get_elf_sha256(char *out, size_t size) { return snprintf(out, size, "0123456789abcdef0123"); }
static const char *panel_ota_mqtt_approval(void) { return "unapproved"; }
static void panel_perf_read(panel_perf_t *figures) { *figures = (panel_perf_t) { wide(3), wide(1), wide(1), wide(812) }; }   // namecheck: ok the core's function this double replaces
static int panel_time_state(void) { return PANEL_TIME_SYNCED; }
__attribute__((unused)) static const char *panel_ota_channel(void) { return text("dev", "experimental-ab"); }
static const char *panel_ota_rolled_back(void) { return text("", "0.1.2+18fe0b2a.dev-1234567890123"); }
static const char *panel_ota_rolled_back_why(void) { return text("", "not confirmed in time"); }
static bool panel_ota_unconfirmed(void) { return s_wide; }
static bool panel_ota_crash_loop(void) { return s_wide; }
static const char *panel_ota_key(void) { return s_wide ? "0123456789abcdef" : NULL; }
static void plug_override_summary(char *out, size_t size)
{
    snprintf(out, size, "%s", text("", "scarf-hare@0123456789abcdef,python-host@0123456789abcdef,plugin-manager@0123456789abcdef,x@01"));
}
__attribute__((unused)) static void board_io_dsi_ppa_stats(board_io_ppa_stats_t *stats) { *stats = (board_io_ppa_stats_t) { wide(1812), wide(2400), wide(2048), wide(3), wide(0), wide(0), wide(0) }; }
__attribute__((unused)) static bool board_io_dsi_ppa_dead(void) { return s_wide; }
__attribute__((unused)) static const char *esp_get_idf_version(void) { return "v6.1.1-dirty-0123456789"; }
__attribute__((unused)) static void board_io_dsi_frame_stats(board_io_frame_stats_t *stats) { *stats = (board_io_frame_stats_t) { wide(1800), wide(2), wide(41000), wide(1700), wide(16000), wide(0) }; }

/* crash_report.c's: the fault object whole, or 0 and nothing kept. */
static size_t crash_report_health(char *out, size_t size)
{
    const char *fault = s_wide
        ? ",\"fault\":{\"kind\":\"restart\",\"cause\":\"agent control lapsed for 300 s xx\",\"task\":\"lvgl-task-012345\",\"pc\":\"0x40380000\",\"bt\":[\"0x42001234\",\"0x42005678\"]}"
        : ",\"fault\":{\"kind\":\"restart\",\"cause\":\"agent control lapsed\",\"task\":\"lvgl\",\"pc\":\"0x00000000\",\"bt\":[]}";
    int written = snprintf(out, size, "%s", fault);
    return written > 0 && (size_t) written < size ? (size_t) written : 0;
}
static const char *ident_state(void) { return text("key-made", "certified"); }
static const char *(*cap_ident_state_name)(void) = ident_state;
static bool panel_epd_tri(char *option, size_t size) { snprintf(option, size, "%s", s_wide ? "tri" : ""); return true; }   // namecheck: ok the core's function this double replaces
static bool panel_display_epd_palette(void) { return true; }
static const plug_entry_t *plug_active(void) { static plug_entry_t wide_entry = { "plugin-manager-0123456789abcdef" }, usual = { "launcher" }; return s_wide ? &wide_entry : &usual; }
__attribute__((unused)) static void panel_globals_health(panel_health_figures_t *figures, bool published)
{
    (void) published;
    *figures = s_wide ? (panel_health_figures_t) { 7, 100, 2147483647, 2147483647, -2147483647 }
                      : (panel_health_figures_t) { 3, 12, 5820408, 5817900, 0 };
}
static void display_pass_longest_ms(uint32_t *boot, uint32_t *recent) { *boot = wide(1129); *recent = wide(12); }
static const char *wake_present_name(int present) { (void) present; return "active"; }
static int panel_present(void) { return 0; }
static uint32_t panel_present_since_seconds(void) { return wide(61); }
static void panel_screen_state(uint32_t *dim, uint32_t *off, uint32_t *held) { *dim = *off = wide(86400); *held = wide(1800); }
static esp_err_t panel_nvs_erased(bool *kept) { *kept = s_wide; return s_wide ? ESP_FAIL : ESP_OK; }
static const char *esp_err_to_name(esp_err_t error) { (void) error; return "ESP_ERR_NVS_NEW_VERSION_FOUND"; }
static esp_err_t panel_nvs_error(void) { return s_wide ? ESP_FAIL : ESP_OK; }
static const nvs_usage_t *nvs_usage_read(void)
{
    static nvs_usage_t usage;
    usage = s_wide ? (nvs_usage_t) { WIDEST, WIDEST, WIDEST, WIDEST, { { "namespace-01234", WIDEST }, { "namespace-12345", WIDEST },
                                     { "namespace-23456", WIDEST }, { "namespace-34567", WIDEST }, { "namespace-45678", WIDEST } } }
                   : (nvs_usage_t) { 74, 682, 756, 7, { { "panelcfg", 26 }, { "ident", 20 }, { "phy", 12 }, { "nvs.net80211", 9 }, { "ota", 4 } } };
    return &usage;
}
static bool panel_touch_raw(int *x, int *y, int *strength) { *x = *y = -32768; *strength = 0; return s_wide; }
static const char *panel_confirm_shown(void) { return s_wide ? "bottom-right" : NULL; }

#define ESP_PLATFORM 1   /* the cut appends `build` only on a chip */
#include "cut_health.inc"

int main(int argc, char **argv)
{
    if (argc != 3) return 2;
    s_wide = !strcmp(argv[1], "widest");
    size_t size = (size_t) atoi(argv[2]);
    char *out = malloc(size + 16);
    memset(out, '#', size + 16);
    bool ok = ctrl_health(out, size);
    if (out[size] != '#') { printf("OVERRUN\n"); return 1; }
    printf("%s\n", ok ? out : "FALSE");
    free(out);
    return 0;
}
