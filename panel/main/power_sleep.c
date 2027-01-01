/* @req PWR-1 @req PWR-2 @req PWR-7 @req PWR-8 @req PWR-14 */
#include "power_sleep.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include <time.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_bit_defs.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_random.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/dhcp.h"
#include "lwip/netif.h"
#include "lwip/prot/dhcp.h"
#include "sdkconfig.h"

#include "ctrl_channel.h"
#include "lumilang.h"
#include "power_battery.h"
#include "power_charge.h"
#include "panel_globals.h"
#include "panel_wake.h"
#include "power_config.h"
#include "power_link.h"
#include "power_monitor.h"
#include "power_report.h"
#include "power_state.h"
#include "power_store.h"

static const char *TAG = "power";

#define HELD_PINS_MAX 8
#define WAKE_KEY_WINDOW_MS 3000   /* a press that began before boot shows up in this long, else it was let go */
#define SETTLE_MS 15000           /* an image with no transport has nothing to wait for: this long for a late one, then done */
#define POLL_MS 1000              /* the OTA state is read from flash: once a second is plenty */
#define QUIET_MS 2000             /* the glass is still and nothing was drawn for this long */
#define CLOCK_KNOWN_EPOCH 1700000000
#define LONG_WAKE_MS 60000        /* a wake awake longer than this says which leases hold it */
#define ADDRESS_POLL_US 20000     /* lwIP posts no event between the server's acknowledgement and the bound address */
#define ADDRESS_POLL_MAX_MS 20000
#define SETUP_HOLD_SECONDS 600    /* no stored credentials: a person at the setup portal, which signals no activity */

static RTC_NOINIT_ATTR power_record_t s_record;   /* RTC slow memory: kept across deep sleep, random at power-on */
static power_state_t s_state;
static power_config_t s_config;
static const char *s_wake_source;   /* the registry's name of the source that woke this wake; NULL for none or the timer */
static uint32_t s_wake_keys;
static int s_held[HELD_PINS_MAX];
static int s_held_count;
static bool s_key_pending;
static bool s_unconfirmed_leased;
static bool s_active;
static bool s_resumed;                    /* this boot is a wake from deep sleep with a record that held */
static power_wake_t s_wake;
static power_gate_t s_gate;               /* a sleeping wake draws nothing until the retained screen is in or the gate's deadline */
static volatile bool s_release;
static bool s_settled;
static bool s_drawn;                      /* a frame went out this wake: the next is a partial */
static power_link_t s_link;               /* written by the transport's task, read by the LVGL task: one word at a time */
static power_config_t s_staged;
static volatile bool s_staged_pending;    /* the transport's task stages a retained config, the LVGL task adopts it */
static volatile uint32_t s_hold_seconds;  /* a tool's HOLD, taken by the LVGL task: the verb runs on another */
static volatile bool s_hold_asked;
static bool s_noted;                      /* a plugin told what the glass is built from this wake */
static uint32_t s_noted_revision;
static uint64_t s_noted_document, s_noted_state;
static bool s_glass_kept;                 /* the retained revision equals the record's: the glass is current, nothing is drawn */
static volatile int s_check_result;      /* the update check of this wake: 0 running, 1 reached the source, 2 did not */
static bool s_check_asked, s_check_over;
static uint32_t s_progress_seen, s_progress_ms;
static bool s_update_refused;             /* the cell was too low for a check or a download this wake */
static power_battery_pins_t s_pins;
static bool s_has_battery;                /* the cell was read at rest this boot */
static uint16_t s_millivolts;
static uint8_t s_percent;
static power_band_t s_band;
static bool s_battery_due;                /* this check-in carries the battery in the report */
static bool s_below_floor;                /* nothing is written to flash or drawn until the cell is charged */
static bool s_monitored;                  /* no divider; the line's power monitor answered, its reading is reported only */
static bool s_charge_pins;                /* bsense= names a charger's pins (PWR-14) */
static panel_battery_t s_last_cell;       /* @req UI-125: the last reading that found a cell, the record's at boot */
static power_awake_t s_awake;             /* what a panel that stays awake last reported */
static volatile uint32_t s_wifi_ms;
static uint32_t s_broker_ms, s_render_ms;
/* Stamps in ms from the wake's start, 0 until seen: @req PWR-7 */
static volatile uint32_t s_radio_ms, s_association_ms, s_acknowledged_ms;
static uint32_t s_mqtt_ms, s_subscribed_ms, s_release_ms;
static uint32_t s_boot_ms;                /* the timer's reading at the wake's start */
static uint32_t s_long_leases;            /* every lease seen held after LONG_WAKE_MS */
static bool s_long_said;
static power_draws_t s_draws = { .open = -1 };
static esp_timer_handle_t s_address_poll;
static struct netif *volatile s_station_netif;

/* cap_control.h's cap_control_sleep_t, in its order: this component does not see that header, and an image without the
 * capability has no such function at all. */
enum { SLEEP_KIND_NONE, SLEEP_KIND_FIRST, SLEEP_KIND_RESUMED };
bool cap_control_goodbye(const char *power_json, size_t length) __attribute__((weak));
bool cap_control_power_report(const char *power_json, size_t length) __attribute__((weak));

/* Chips that hold each pad on its own (the P4) have no global switch. */
static void hold_all_pads(bool on)
{
#if !SOC_GPIO_SUPPORT_HOLD_SINGLE_IO_IN_DSLP
    if (on) gpio_deep_sleep_hold_en();
    else gpio_deep_sleep_hold_dis();
#else
    (void) on;
#endif
}

static uint32_t now_ms(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

static uint32_t wake_ms(void)
{
    return now_ms() - s_state.awake_since_ms;
}

/* The controller's first frame after a wake is full; the one choice power_record_drawn also makes. */
static power_refresh_t draw_kind(void)
{
    return s_drawn ? POWER_REFRESH_PARTIAL : POWER_REFRESH_FULL;
}

/* The DHCP client has no event between the server's acknowledgement and the bound address; its state is read, unlocked, to time the address check. */
static void address_poll(void *argument)
{
    (void) argument;
    struct netif *station = s_station_netif;
    struct dhcp *client = station ? netif_dhcp_data(station) : NULL;
    if (client && client->state == DHCP_STATE_CHECKING && !s_acknowledged_ms) s_acknowledged_ms = wake_ms();
    if (s_acknowledged_ms || s_wifi_ms || wake_ms() > ADDRESS_POLL_MAX_MS + s_association_ms) esp_timer_stop(s_address_poll);
}

static void wifi_stamp(void *argument, esp_event_base_t base, int32_t id, void *data)
{
    (void) argument; (void) base; (void) data;
    if (id == WIFI_EVENT_STA_START && !s_radio_ms) {
        s_radio_ms = wake_ms();
    } else if (id == WIFI_EVENT_STA_CONNECTED && !s_association_ms) {
        s_association_ms = wake_ms();
        esp_netif_t *station = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        s_station_netif = station ? esp_netif_get_netif_impl(station) : NULL;
        if (s_address_poll) esp_timer_start_periodic(s_address_poll, ADDRESS_POLL_US);
    }
}

/* Before Wi-Fi starts: the default event loop is created by whoever comes first and the others tolerate it. */
static void watch_wifi(void)
{
    const esp_timer_create_args_t poll = { .callback = address_poll, .name = "address_poll" };
    esp_err_t loop = esp_event_loop_create_default();
    if ((loop != ESP_OK && loop != ESP_ERR_INVALID_STATE) || esp_timer_create(&poll, &s_address_poll) != ESP_OK) return;
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_START, wifi_stamp, NULL);
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, wifi_stamp, NULL);
}

void power_hold_note(int gpio)
{
    gpio_hold_dis((gpio_num_t) gpio);
    for (int slot = 0; slot < s_held_count; slot++)
        if (s_held[slot] == gpio) return;
    if (s_held_count < HELD_PINS_MAX) s_held[s_held_count++] = gpio;
    else ESP_LOGW(TAG, "GPIO %d is not latched for sleep: %d pins already are", gpio, HELD_PINS_MAX);
}

_Static_assert(POWER_BAND_OK == 0 && POWER_BAND_LOW == 1 && POWER_BAND_CRITICAL == 2, "g.batt.alert is the band");
_Static_assert(POWER_RECORD_NO_LEVEL == PANEL_BATTERY_NONE && POWER_RECORD_UNREAD == PANEL_BATTERY_UNREAD, "the record's levels are the globals'");

/* @req UI-125. The record's glass battery, as panel_globals_battery_glass() packs it. */
static uint16_t recorded_glass(void)
{
    return (uint16_t) ((s_record.battery_facts & ~POWER_RECORD_BATTERY_MISSED) << 8 | s_record.battery_level);
}

/* g.batt.state from what a charger says, `otherwise` where the image or the board has none. */
static uint8_t glass_state(int charging, int external, int fault, uint8_t otherwise)
{
#if POWER_CHARGER
    return power_charge_glass_state(power_charge_state(charging, external, fault), otherwise);
#else
    (void) charging;
    (void) external;
    (void) fault;
    return otherwise;
#endif
}

/* The divider's: it cannot tell charging, so 1, on battery, unless the pins say more. */
static uint8_t divider_state(void)
{
    power_charge_facts_t facts = power_charge_now();
    return glass_state(facts.charging, facts.external, facts.fault, 1);
}

/* @req UI-125. g.batt.* from this reading, estimated from the voltage; a sense line that finds no cell once keeps the last
 * reading that did (the record's on a wake), twice shows none. */
static void battery_to_globals(bool sensed, bool read, uint8_t percent, uint8_t state, power_band_t band)
{
    uint8_t shown = s_record.battery_level == POWER_RECORD_UNREAD ? POWER_RECORD_NO_LEVEL : s_record.battery_level;
    panel_battery_t battery = { .present = read, .percent = percent, .state = state, .alert = (uint8_t) band, .estimate = 1, .shown = shown };
    bool missed_before = s_record.battery_facts & POWER_RECORD_BATTERY_MISSED;
    if (read) s_record.battery_facts &= (uint8_t) ~POWER_RECORD_BATTERY_MISSED;
    else if (sensed) s_record.battery_facts |= POWER_RECORD_BATTERY_MISSED;
    power_record_seal(&s_record);
    if (read) s_last_cell = battery;
    else if (sensed && !missed_before) battery = s_last_cell;
    panel_globals_battery(&battery);
}

/* @req UI-125. An awake board with a divider and no monitor: its cell once a minute, as report_awake reads the monitor's. */
static void reread_divider(uint32_t now)
{
    static uint32_t last_ms;
    if (s_monitored || !s_has_battery || now - last_ms < 60000) return;
    last_ms = now;
    uint16_t millivolts;
    bool read = power_battery_read(&s_pins, &millivolts);
    uint8_t percent = read ? power_battery_percent(s_pins.chemistry, millivolts) : 0;
    if (read) s_band = power_battery_band(s_band, percent, s_config.low_percent, s_config.critical_percent);
    battery_to_globals(true, read, percent, divider_state(), s_band);
}

/* A pack a chip on the line watches: logged at boot, so the reading reaches the broker on a panel that never sleeps. */
static void take_monitor(const panel_config_t *config)
{
    power_charge_facts_t facts = power_charge_now();
    power_report_t reading = { .charging = facts.charging, .external = facts.external, .fault = facts.fault };
    s_monitored = power_monitor_open(config->parts, config->touch_sda, config->touch_scl);
    bool cell = s_monitored && power_monitor_read(&reading) && reading.has_battery;
    if (cell) {
        ESP_LOGI(TAG, "power monitor: pack %u mV, %u %%", (unsigned) reading.battery_millivolts, (unsigned) reading.battery_percent);
        if (reading.has_current) ESP_LOGI(TAG, "power monitor: %ld mA, charging positive", (long) reading.battery_milliamperes);
    }
    if (cell) {   /* the band's hysteresis carries across wakes in the record, as the divider's does */
        s_band = power_battery_band((power_band_t) s_record.battery_band, reading.battery_percent, s_config.low_percent, s_config.critical_percent);
        s_record.battery_band = (uint8_t) s_band;
    }
    battery_to_globals(config->battery[0] >= 0 || s_monitored, cell, reading.battery_percent,
                       glass_state(reading.charging, reading.external, reading.fault, 0), s_band);
}

/* At rest, before Wi-Fi: a board with no sense line reads nothing and reports no battery. */
static void take_battery(const panel_config_t *config)
{
    s_charge_pins = power_charge_open(config->battery_sense);
    s_pins = (power_battery_pins_t) { config->battery[0], config->battery[1], config->battery[2], config->battery[3] };
    s_has_battery = power_battery_read(&s_pins, &s_millivolts);
    if (!s_has_battery) {
        take_monitor(config);
        return;
    }
    s_percent = power_battery_percent(s_pins.chemistry, s_millivolts);
    s_below_floor = power_battery_below_floor(s_millivolts);
    s_band = power_battery_band((power_band_t) s_record.battery_band, s_percent, s_config.low_percent, s_config.critical_percent);
    s_battery_due = s_active && power_battery_report_due(&s_record, s_config.battery_every, s_band);
    ESP_LOGI(TAG, "battery %u mV, %u %%%s", (unsigned) s_millivolts, (unsigned) s_percent, s_below_floor ? ", below the floor" : "");
    battery_to_globals(true, true, s_percent, divider_state(), s_band);
}

void power_boot(const panel_config_t *config)
{
    bool after_deep_sleep = esp_reset_reason() == ESP_RST_DEEPSLEEP;
    if (after_deep_sleep) hold_all_pads(false);
    bool record_kept = after_deep_sleep && power_record_valid(&s_record);
    if (!record_kept) power_record_reset(&s_record);

    panel_wake_start(config->keys, config->wake);
    power_wake_t wake = POWER_WAKE_FIRST;   /* power-on, a restart, an update, a crash or a bad record: stay for the window */
    if (record_kept) {
        int pin;
        wake = panel_wake_cause(&s_wake_source, &pin);
        if (s_wake_source) ESP_LOGI(TAG, "woken by %s, GPIO %d", s_wake_source, pin);
    }
    power_store_load(&s_config);
    s_wake_keys = panel_wake_key_mask();
    s_active = s_config.mode == POWER_MODE_DEEP && !panel_chain_table();   /* @req PWR-5: the loader has no sleep code */
    s_resumed = record_kept;
    s_last_cell = panel_globals_battery_of_glass(recorded_glass());
    take_battery(config);
    s_wake = wake;
    bool has_credentials = panel_wifi_have_creds();
    power_gate_begin(&s_gate, s_active, wake, has_credentials, now_ms());
    if (s_config.mode == POWER_MODE_LIGHT) ESP_LOGW(TAG, "light sleep is not built; the panel stays awake");
    s_key_pending = wake == POWER_WAKE_KEY;
    power_wake_begin(&s_state, s_config.mode, wake, 0, now_ms());
    if (wake == POWER_WAKE_FIRST && !has_credentials) power_hold_request(&s_state, SETUP_HOLD_SECONDS, now_ms());
    s_boot_ms = s_state.awake_since_ms;
    if (s_active) watch_wifi();
    ESP_LOGI(TAG, "wake %s, sleep %s, wake keys 0x%x, record seq %u",
             wake == POWER_WAKE_KEY ? "key" : wake == POWER_WAKE_TIMER ? "timer" : "first",
             s_config.mode == POWER_MODE_OFF ? "off" : s_config.mode == POWER_MODE_LIGHT ? "light" : "deep",
             (unsigned) s_wake_keys, (unsigned) s_record.sequence);
}

bool power_wake_key_consumed(void)
{
    if (!s_key_pending) return false;
    s_key_pending = false;
    return now_ms() < WAKE_KEY_WINDOW_MS + s_state.awake_since_ms;
}

void power_key_activity(void)
{
    power_key_pressed(&s_state, now_ms());
}

void power_key_answer(bool wake_key)
{
    if (power_gate_press(&s_gate, wake_key)) s_release = true;
    if (!wake_key && power_wake_keeps_glass(s_wake, lumilang_doc_id() || ui_settings_visible())) ui_boot_end();   /* a person asks: not a dead glass */
}

bool power_join_hint(uint8_t access_point[6], uint8_t *channel)
{
    return s_resumed && power_wifi_hint(&s_record, access_point, channel);
}

void power_joined(const uint8_t access_point[6], uint8_t channel)
{
    s_wifi_ms = wake_ms();
    if (s_active) power_wifi_remember(&s_record, access_point, channel);
}

void power_join_failed(void)
{
    power_wifi_forget(&s_record);
}

bool power_flash_blocked(void)
{
    return s_below_floor;
}

void power_hold_for(uint32_t seconds)
{
    s_hold_seconds = seconds;
    s_hold_asked = true;
}

uint32_t power_hold_granted(uint32_t requested, bool forced, unsigned *percent)
{
    *percent = s_percent;
    return power_battery_hold_seconds(s_has_battery, s_percent, requested, forced);
}

bool power_sleeper(void)
{
    return s_active;
}

/* A sleeper confirms a new image itself, after a wake that reached the update source. */
bool power_confirm_deferred(void)
{
    return s_active;
}

bool power_updates_follow_wakes(void)
{
    return s_active;
}

void power_update_finished(bool reached)
{
    s_check_result = reached ? 1 : 2;
}

bool power_update_install_allowed(void)
{
    bool allowed = !s_has_battery || power_battery_allows_update(s_percent);
    if (!allowed) s_update_refused = true;
    return allowed;
}

bool power_update_midway_ok(void)
{
    uint16_t millivolts;
    return !s_has_battery || !power_battery_read(&s_pins, &millivolts) || !power_battery_below_floor(millivolts);
}

bool power_frame_wanted(const uint8_t *frame, size_t bytes, uint32_t *hash, bool *gathering)
{
    if (s_below_floor) {
        *gathering = false;
        return false;
    }
    if (!s_active) return true;
    *gathering = s_gate.closed || power_wake_keeps_glass(s_wake, lumilang_doc_id() || ui_settings_visible());
    if (*gathering || s_glass_kept) return false;
    *hash = power_frame_hash(frame, bytes);
    bool wanted = power_refresh_choose(&s_record, *hash, false) != POWER_REFRESH_NONE;
    power_draws_begin(&s_draws, *hash, wake_ms(), wanted ? draw_kind() : POWER_REFRESH_NONE);
    return wanted;
}

/* The esp_timer task: the record is read by the LVGL task, which only sleeps once the glass has been quiet for a while. */
void power_frame_drawn(uint32_t hash)
{
    if (!s_active) return;
    power_draws_end(&s_draws, wake_ms());
    power_record_drawn(&s_record, draw_kind(), hash);
    s_drawn = true;
}

power_wake_t power_boot_wake(void)
{
    return s_wake;
}

int core_sleep_kind(void)
{
    return !s_active ? SLEEP_KIND_NONE : s_resumed ? SLEEP_KIND_RESUMED : SLEEP_KIND_FIRST;
}

void power_link_event(int event)   /* UP, SUBSCRIBED, MESSAGE: power_link_event_t's order, cap_control_link_event_t's too */
{
    power_link_note(&s_link, (power_link_event_t) event, now_ms());
    if (event == POWER_LINK_UP && !s_mqtt_ms) s_mqtt_ms = wake_ms();
    if (event == POWER_LINK_SUBSCRIBED) s_subscribed_ms = wake_ms();
}

bool core_rev_known(uint64_t *document, uint64_t *state)   /* only a timer wake may skip: a key wake wants the screen */
{
    if (!s_active || !s_resumed || s_wake != POWER_WAKE_TIMER || !s_record.document_hash || !s_record.state_hash) return false;
    /* @req UI-125: a battery step the glass's document reads is drawn at this wake */
    if (s_record.battery_level != POWER_RECORD_UNREAD && panel_globals_battery_glass() != recorded_glass()) return false;
    *document = s_record.document_hash;
    *state = s_record.state_hash;
    return true;
}

void core_rev_note(uint32_t revision, uint64_t document, uint64_t state)
{
    s_noted_revision = revision;
    s_noted_document = document;
    s_noted_state = state;
    s_noted = true;
}

void core_rev_skip(void)
{
    s_glass_kept = true;
}

void power_config_changed(void)
{
    if (s_staged_pending) return;
    power_store_load(&s_staged);
    s_staged_pending = true;
}

bool core_power_config(const char *json, size_t length)
{
    if (!power_store_accept(json, length)) return false;
    power_config_changed();
    return true;
}

static uint32_t minute_of_day(void)
{
    time_t now = time(NULL);
    struct tm local;
    if (now < CLOCK_KNOWN_EPOCH || !localtime_r(&now, &local)) return 1440;
    return (uint32_t) (local.tm_hour * 60 + local.tm_min);
}

static void latch_rails(void)
{
    for (int slot = 0; slot < s_held_count; slot++) gpio_hold_en((gpio_num_t) s_held[slot]);
    hold_all_pads(true);
}

/* What this wake knows for `up/power`; the divider's battery when it is due, the monitor's is read by the caller; the
 * charger's pins every time (PWR-14). */
static void describe(power_report_t *report, power_mode_t mode, uint32_t seconds)
{
    power_charge_facts_t facts = power_charge_now();
    *report = (power_report_t) {
        .mode = mode, .wake = s_wake, .interval_seconds = seconds, .sequence = s_record.sequence,
        .config_revision = s_config.revision, .revision_seen = s_record.revision, .document_hash = s_record.document_hash, .state_hash = s_record.state_hash, .failures = s_record.failures,
        .timings = { s_wifi_ms, s_broker_ms, s_render_ms, wake_ms(), s_radio_ms, s_association_ms, s_acknowledged_ms }, .charging = facts.charging, .external = facts.external, .fault = facts.fault,
        .boot_ms = s_boot_ms, .draws = &s_draws, .wake_source = s_wake_source,
        .update_refused = s_update_refused, .has_battery = s_has_battery && s_battery_due, .battery_millivolts = s_millivolts, .battery_percent = s_percent,
    };
}

/* Not inlined: its report buffer would sit in power_service's frame under say_goodbye's. */
static __attribute__((noinline)) void report_awake(uint32_t now)
{
    power_charge_watch(now);
    reread_divider(now);
    if (!s_monitored && !s_charge_pins) return;
    power_report_t report;
    describe(&report, POWER_MODE_OFF, 0);
    if (s_monitored) {
        power_monitor_read(&report);
        if (report.has_battery) s_band = power_battery_band(s_band, report.battery_percent, s_config.low_percent, s_config.critical_percent);
        battery_to_globals(true, report.has_battery, report.battery_percent,
                           glass_state(report.charging, report.external, report.fault, 0), s_band);   /* @req UI-125: an LCD's level, once a minute at most */
    }
    if (!cap_control_power_report) return;
    char json[POWER_REPORT_JSON_MAX];
    if (power_awake_due(&s_awake, &report, s_band, now) && power_report_json(&report, json, sizeof json) && cap_control_power_report(json, strlen(json)))
        power_awake_sent(&s_awake, &report, s_band, now);
}

/* The retained report and `sleeping`, said over the transport before the radio goes; nothing when the image has none. */
static void say_goodbye(uint32_t seconds)
{
    char lease[POWER_LEASE_NAMES_MAX];
    power_report_t report;
    describe(&report, s_config.mode, seconds);
    if (s_long_leases && power_lease_names(s_long_leases, lease, sizeof lease)) report.lease = lease;
    if (s_monitored) power_monitor_read(&report);
    char allowed[POWER_WAKE_OFF_TEXT];
    if (panel_wake_allowed(s_below_floor, s_config.wake_off, allowed, sizeof allowed)) report.wake_allowed = allowed;
    char json[POWER_REPORT_JSON_MAX];
    if (cap_control_goodbye && power_report_json(&report, json, sizeof json)) cap_control_goodbye(json, strlen(json));
}

static void enter_sleep(bool work_unfinished)
{
    uint32_t seconds = power_config_interval(&s_config, minute_of_day(), s_band != POWER_BAND_OK);
    seconds = power_backoff_seconds(seconds, s_record.failures);
    seconds = power_clamp_interval(POWER_MODE_DEEP, power_spread_seconds(seconds, esp_random() % 1001));
    if (s_below_floor) seconds = POWER_BATTERY_FLOOR_SLEEP_SECONDS;
    if (s_noted && !s_below_floor && !work_unfinished) {   /* only a wake that drew what it was told can vouch for the glass */
        s_record.revision = s_noted_revision;
        s_record.document_hash = s_noted_document;
        s_record.state_hash = s_noted_state;
        uint16_t glass = panel_globals_battery_read() ? panel_globals_battery_glass() : POWER_RECORD_UNREAD;
        s_record.battery_level = (uint8_t) glass;
        s_record.battery_facts = (uint8_t) (glass >> 8) | (s_record.battery_facts & POWER_RECORD_BATTERY_MISSED);
    }
    power_record_wake_end(&s_record, seconds, work_unfinished);
    ESP_LOGI(TAG, "deep sleep for %u s%s, wake keys 0x%x", (unsigned) seconds, work_unfinished ? " (the wake did not finish)" : "",
             (unsigned) s_wake_keys);
    ESP_LOGI(TAG, "stamps ms: boot %u radio %u assoc %u ack %u ip %u mqtt %u subscribed %u settled %u release %u sleep %u, draws %u",
             (unsigned) s_boot_ms, (unsigned) s_radio_ms, (unsigned) s_association_ms, (unsigned) s_acknowledged_ms, (unsigned) s_wifi_ms,
             (unsigned) s_mqtt_ms, (unsigned) s_subscribed_ms, (unsigned) s_broker_ms, (unsigned) s_release_ms, (unsigned) wake_ms(),
             (unsigned) s_draws.total);
    say_goodbye(seconds);
    panel_display_power_down();
    if (!panel_wake_arm_deep(seconds, s_below_floor, s_config.wake_off)) {
        ESP_LOGE(TAG, "no wake source could be armed: the panel stays awake");
        return;
    }
    if (s_monitored) power_monitor_close();
    latch_rails();
    esp_deep_sleep_start();
}

/* The transport's word when the image has one; else a late one is given SETTLE_MS before the wake counts as having nothing to fetch. */
static bool retained_in(uint32_t now)
{
    if (ctrl_link_state()) return power_link_settled(&s_link, now);
    return now - s_state.awake_since_ms >= SETTLE_MS;
}

static void adopt_staged_config(void)
{
    if (!s_staged_pending) return;
    s_config = s_staged;
    s_staged_pending = false;
    s_state.mode = s_config.mode;
    s_active = s_config.mode == POWER_MODE_DEEP && !panel_chain_table();
}

/* An image not yet confirmed holds the panel awake until it is, or rolls back on purpose. */
static void follow_image_lease(uint32_t now)
{
    bool unconfirmed = panel_ota_unconfirmed();
    if (unconfirmed && !s_unconfirmed_leased) power_lease_take(&s_state, POWER_LEASE_UNCONFIRMED_IMAGE, now);
    if (!unconfirmed) power_lease_release(&s_state, POWER_LEASE_UNCONFIRMED_IMAGE);
    s_unconfirmed_leased = unconfirmed;
}

/* The retained screen is in, or a person's wake ran out of patience: the gate opens and the wake draws, once. */
static void follow_link(bool retained, uint32_t now)
{
    if (retained && !s_settled) {
        s_settled = true;
        s_broker_ms = now - s_state.awake_since_ms;
    }
    if (power_gate_step(&s_gate, retained, now)) s_release = true;
    if (s_release) {
        s_release = false;
        s_release_ms = wake_ms();
        panel_display_release();
    }
}

/* The wake's one update check, asked for once the retained screen is in; a start the watch task cannot take is asked again. */
static void ask_update(uint32_t now)
{
    power_update_t what = power_update_decide(&s_record, s_config.update_check_seconds, panel_ota_unconfirmed(), s_has_battery, s_percent);
    s_update_refused |= what == POWER_UPDATE_LOW_BATTERY;
    s_check_over = what != POWER_UPDATE_CHECK;
    s_check_asked = s_check_over || panel_ota_wake_check();
    if (!s_check_over) s_progress_ms = now;
}

/* The check's answer into the record; a transfer silent for two minutes is let go. */
static void settle_check(uint32_t now, bool moving)
{
    if (!s_check_asked || s_check_over) return;
    if (moving) s_progress_ms = now;
    if (s_check_result) {
        s_check_over = true;
        if (s_check_result == 1) power_record_update_checked(&s_record);
        else power_record_update_failed(&s_record);
    } else if (power_transfer_stalled(s_progress_ms, now)) {
        s_check_over = true;
    }
}

/* The lease follows the check and the claim on the update slot. */
static void follow_update(uint32_t now, bool retained)
{
    uint32_t progress = panel_ota_progress_count();
    bool moving = progress != s_progress_seen;
    s_progress_seen = progress;
    if (!s_check_asked && retained) ask_update(now);
    settle_check(now, moving);
    if (s_check_asked && !s_check_over) power_lease_take(&s_state, POWER_LEASE_TRANSFER, s_progress_ms);
    else if (!panel_ota_in_progress()) power_lease_release(&s_state, POWER_LEASE_TRANSFER);
    if (s_check_result == 1 && s_state.work_done && !panel_display_dark()) panel_ota_confirm();   /* one full cycle that also reached the source */
}

/* A wake past LONG_WAKE_MS says once which leases hold it and what else is unfinished; the report names every one seen. */
static void note_long_wake(uint32_t now, bool retained, bool quiet)
{
    if (now - s_state.awake_since_ms < LONG_WAKE_MS) return;
    s_long_leases |= s_state.leases;
    if (s_long_said) return;
    s_long_said = true;
    char names[POWER_LEASE_NAMES_MAX];
    if (!power_lease_names(s_state.leases, names, sizeof names)) names[0] = '\0';
    ESP_LOGW(TAG, "awake over %d s: leases \"%s\", work %s, retained %s, quiet %s, gathering %s", LONG_WAKE_MS / 1000, names,
             s_state.work_done ? "done" : "open", retained ? "in" : "not in", quiet ? "yes" : "no", s_gate.closed ? "yes" : "no");
}

void power_service(bool network_ready)
{
    static uint32_t last_ms;
    uint32_t now = now_ms();
    if (now - last_ms < POLL_MS) return;
    last_ms = now;
    adopt_staged_config();
    if (!s_active) {
        report_awake(now);
        return;
    }
    if (s_hold_asked) {
        s_hold_asked = false;
        if (s_hold_seconds) power_hold_request(&s_state, s_hold_seconds, now);
        else power_lease_release(&s_state, POWER_LEASE_HOLD_REQUEST);
    }
    if (!panel_display_is_epd()) {
        ESP_LOGW(TAG, "deep sleep needs a panel that holds its image without power; staying awake");
        s_active = false;
        return;
    }
    if (s_below_floor) enter_sleep(false);   /* a key or the day's timer wakes it again */
    follow_image_lease(now);
    bool retained = network_ready && retained_in(now);
    follow_link(retained, now);
    follow_update(now, retained);
    bool quiet = panel_display_quiet_ms() >= QUIET_MS;
    if (!s_state.work_done && retained && quiet) {
        s_render_ms = now - s_state.awake_since_ms - s_broker_ms;
        power_work_done(&s_state);
    }
    note_long_wake(now, retained, quiet);
    power_decision_t decision = power_decide(&s_state, now);
    if (decision != POWER_STAY && quiet) {
        if (power_probation_over(panel_ota_unconfirmed(), decision)) panel_ota_rollback();   /* @req PWR-5: the image had its ten minutes */
        enter_sleep(decision == POWER_SLEEP_FORCED);
    }
}
#endif
