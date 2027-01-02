/* @req PLG-30
 * @req PLAB-16
 *
 * The `esp_wifi` + `esp_netif` + `esp_event` binding's double.
 *
 * @mirrors components/esp_wifi/include/esp_wifi.h
 * @mirrors components/esp_wifi/include/esp_wifi_default.h
 * @mirrors components/esp_netif/include/esp_netif.h
 * @mirrors components/esp_event/include/esp_event.h
 * @mirrors components/esp_hw_support/include/esp_mac.h
 *   refuse  esp_wifi_scan_start() with nothing      -> ESP_ERR_NOT_FOUND, and
 *           scripted                                  no records
 *   refuse  esp_wifi_scan_get_ap_records() before   -> ESP_ERR_WIFI_NOT_STARTED
 *           a scan
 *   refuse  esp_wifi_connect() before esp_wifi_start() -> ESP_ERR_WIFI_NOT_STARTED
 *   refuse  a scripted join failure                 -> WIFI_EVENT_STA_DISCONNECTED,
 *                                                      never GOT_IP
 *   accept  esp_wifi_init / set_mode / set_config / -> ESP_OK, recorded
 *           start / esp_netif_init / the two
 *           create_default_wifi_* / the event loop
 *   accept  a scripted join                         -> WIFI_EVENT_STA_START,
 *                                                      then IP_EVENT_STA_GOT_IP
 *                                                      with the scripted address
 *
 * Three things about it are the fidelity and the rest is bookkeeping.
 *
 * The event *order* is what main.c and panel_wifi.c depend on, so it is
 * modelled rather than approximated: start comes before connect and connect
 * before an address, a disconnect carries no address, and nothing arrives
 * before a handler was registered for it. panel_wifi.c decides whether to
 * connect at all inside its STA_START handler, so a double that delivered
 * GOT_IP without a START would exercise a path the device cannot reach.
 *
 * Handlers run on a task, not inside the call that posted the event, because
 * that is where they run on a device and because a handler may wait. Delivered
 * inline, that would delay whoever posted - the OS's own boot, in the case of esp_wifi_start().
 *
 * And the base pointers are compared by identity. esp_event_base_t is a
 * `const char *` in IDF, WIFI_EVENT and IP_EVENT are two such pointers, and
 * panel_wifi.c switches on `base == WIFI_EVENT`. A double that made them two
 * equal strings at different addresses would send every event to the wrong
 * arm and look like a bug in the OS.
 *
 * The host's own radio is never touched. There is no nmcli here, no iw and
 * nothing read out of /sys/class/net: a scan answers a list a scenario wrote,
 * a join succeeds because a scenario said so, and what this file knows about
 * the machine it runs on is nothing. A test that wanted a real radio would
 * need a radio and this tier does not have one - which is also why nothing
 * here can catch a driver bug, an authmode this build cannot negotiate, or a
 * router that answers ARP and drops TLS.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/task.h"
#include "platform.h"

/* Two distinct addresses, which is what makes `base == WIFI_EVENT` work. */
static const char s_wifi_base[] = "WIFI_EVENT";
static const char s_ip_base[]   = "IP_EVENT";
esp_event_base_t WIFI_EVENT = s_wifi_base;
esp_event_base_t IP_EVENT   = s_ip_base;

#define MAX_HANDLERS 8
#define MAX_QUEUED   16
#define MAX_ACCESS_POINTS 128   /* a block of flats and then some: the picker's 63 rows and past them */

typedef struct {
    esp_event_base_t    base;
    int32_t             id;
    esp_event_handler_t fn;
    void               *arg;
} reg_t;

typedef struct {
    esp_event_base_t base;
    int32_t          id;
    int64_t          due_us;            /* not before this */
    ip_event_got_ip_t ip;
} queued_t;

static reg_t    s_reg[MAX_HANDLERS];
static int      s_nreg;
static queued_t s_queue[MAX_QUEUED];
static int      s_nqueued;
static bool     s_loop_up;
static bool     s_pump_task;

static bool      s_inited, s_started;
static esp_err_t s_init_err, s_start_err;
static int       s_connects_refused;
static int       s_mode;
static int       s_starts, s_connects, s_scans;
static char      s_sta_ssid[33], s_sta_pass[65], s_ap_ssid[33];
static wifi_sta_config_t s_station_config;   /* the whole station config last set, for the get */
static uint8_t   s_mac[6] = {0x24, 0x6F, 0x28, 0x11, 0x22, 0x33};
static bool      s_no_radio;   /* a chip without Wi-Fi of its own, as the P4 */

typedef struct { char ssid[33]; int8_t rssi; bool open; } ap_t;
static ap_t      s_access_points[MAX_ACCESS_POINTS];
static int       s_naps;
static esp_err_t s_scan_err;
static bool      s_scan_done;
static int       s_access_points_read;      /* the driver's list is read from the front, gone once read or cleared */

static enum { JOIN_UNSCRIPTED, JOIN_OK, JOIN_FAIL } s_join = JOIN_UNSCRIPTED;
static uint32_t  s_ip;
static int       s_drop_after_ms = -1;
static bool      s_have_ip;

/* ------------------------------------------------------------- the loop */

static void post_in(esp_event_base_t base, int32_t id, int delay_ms,
                    uint32_t ip)
{
    if (s_nqueued >= MAX_QUEUED) {
        return;
    }
    queued_t *q = &s_queue[s_nqueued++];
    memset(q, 0, sizeof(*q));
    q->base = base;
    q->id = id;
    q->due_us = esp_timer_get_time() + (int64_t) delay_ms * 1000;
    q->ip.ip_info.ip.addr = ip;
    host_task_unpark_all();
}

esp_err_t esp_event_post(esp_event_base_t event_base, int32_t event_id, const void *event_data, size_t event_data_size,
                         uint32_t ticks_to_wait)
{
    (void) event_data;
    (void) event_data_size;
    (void) ticks_to_wait;
    if (!s_loop_up) {
        return ESP_ERR_INVALID_STATE;
    }
    post_in(event_base, event_id, 0, 0);
    return ESP_OK;
}

static void deliver(queued_t *q)
{
    for (int i = 0; i < s_nreg; i++) {
        if (s_reg[i].base != q->base) {
            continue;
        }
        if (s_reg[i].id != ESP_EVENT_ANY_ID && s_reg[i].id != q->id) {
            continue;
        }
        void *data = (q->base == IP_EVENT) ? (void *) &q->ip : NULL;
        s_reg[i].fn(s_reg[i].arg, q->base, q->id, data);
    }
}

/* The default event loop's task. On a device it is `sys_evt`; here it takes
 * the baton like every other task, so exactly one thing is inside OS code at
 * a time and the interleaving is the same on every run. */
static void event_task(void *arg)
{
    (void) arg;
    for (;;) {
        int64_t now = esp_timer_get_time(), soonest_us = INT64_MAX;
        int pick = -1;
        for (int i = 0; i < s_nqueued; i++) {
            if (s_queue[i].due_us <= now) {
                pick = i;
                break;
            }
            soonest_us = s_queue[i].due_us < soonest_us ? s_queue[i].due_us : soonest_us;
        }
        if (pick < 0) {
            /* A post wakes it: no poll while the queue holds nothing due. @req APP-11 */
            if (soonest_us == INT64_MAX) {
                host_task_park();
            } else {
                host_task_park_until(soonest_us);
            }
            continue;
        }
        queued_t q = s_queue[pick];
        for (int i = pick; i < s_nqueued - 1; i++) {
            s_queue[i] = s_queue[i + 1];
        }
        s_nqueued--;
        if (q.base == IP_EVENT && q.id == IP_EVENT_STA_GOT_IP) {
            s_have_ip = true;
            if (s_drop_after_ms >= 0) {
                post_in(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                        s_drop_after_ms, 0);
            }
        }
        deliver(&q);
    }
}

esp_err_t esp_event_loop_create_default(void)
{
    if (s_loop_up) {
        return ESP_ERR_INVALID_STATE;
    }
    s_loop_up = true;
    if (!s_pump_task) {
        s_pump_task = xTaskCreate(event_task, "sys_evt", 4096, NULL, 20, NULL)
                      == pdPASS;
    }
    return ESP_OK;
}

esp_err_t esp_event_handler_instance_register(esp_event_base_t event_base,
                                              int32_t event_id,
                                              esp_event_handler_t event_handler,
                                              void *event_handler_arg,
                                              esp_event_handler_instance_t *instance)
{
    if (instance) {
        *instance = NULL;
    }
    if (!s_loop_up) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!event_handler || s_nreg >= MAX_HANDLERS) {
        return ESP_ERR_NO_MEM;
    }
    s_reg[s_nreg++] = (reg_t) {event_base, event_id, event_handler,
                               event_handler_arg};
    return ESP_OK;
}

/* -------------------------------------------------------------- esp_netif */

esp_err_t esp_netif_init(void) { return ESP_OK; }

/* Two distinct non-NULL handles, because the OS keeps neither and only the
 * difference between "made one" and "did not" is observable. */
static struct esp_netif_obj *s_ap_netif = (struct esp_netif_obj *) 0x1;
static struct esp_netif_obj *s_sta_netif = (struct esp_netif_obj *) 0x2;

esp_netif_t *esp_netif_create_default_wifi_ap(void)  { return s_ap_netif; }
esp_netif_t *esp_netif_create_default_wifi_sta(void) { return s_sta_netif; }

/* ---------------------------------------------------------------- esp_mac */

esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type)
{
    if (!mac) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_no_radio && (type == ESP_MAC_WIFI_STA || type == ESP_MAC_WIFI_SOFTAP)) {
        return ESP_ERR_NOT_SUPPORTED;   /* as on the P4: `mac` is left as it was */
    }
    memcpy(mac, s_mac, 6);
    /* The soft-AP address is the station's plus one in the last octet, which
     * is what the silicon derives and what makes panel-setup-XXXX differ from
     * the station MAC the flashing page matches on. */
    if (type == ESP_MAC_WIFI_SOFTAP) {
        mac[5] = (uint8_t) (mac[5] + 1);
    }
    return ESP_OK;
}

/* --------------------------------------------------------------- esp_wifi */

esp_err_t esp_wifi_init(const wifi_init_config_t *config)
{
    (void) config;
    if (s_init_err != ESP_OK) {
        return s_init_err;
    }
    s_inited = true;
    return ESP_OK;
}

esp_err_t esp_wifi_set_mode(wifi_mode_t mode)
{
    if (!s_inited) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    s_mode = (int) mode;
    return ESP_OK;
}

esp_err_t esp_wifi_set_config(wifi_interface_t interface, wifi_config_t *conf)
{
    if (!s_inited) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    if (!conf) {
        return ESP_ERR_INVALID_ARG;
    }
    if (interface == WIFI_IF_STA) {
        snprintf(s_sta_ssid, sizeof(s_sta_ssid), "%.32s", (char *) conf->sta.ssid);
        snprintf(s_sta_pass, sizeof(s_sta_pass), "%.64s", (char *) conf->sta.password);
        s_station_config = conf->sta;
    } else {
        snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%.32s", (char *) conf->ap.ssid);
    }
    return ESP_OK;
}

esp_err_t esp_wifi_get_config(wifi_interface_t interface, wifi_config_t *config)
{
    if (!s_inited) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    if (!config || interface != WIFI_IF_STA) {
        return ESP_ERR_INVALID_ARG;
    }
    config->sta = s_station_config;
    return ESP_OK;
}

/* No access point to describe: the double joins nothing real. */
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *access_point)
{
    (void) access_point;
    return ESP_ERR_WIFI_STATE;
}

esp_err_t esp_wifi_start(void)
{
    if (!s_inited) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    if (s_start_err != ESP_OK) {
        return s_start_err;
    }
    s_started = true;
    s_starts++;
    post_in(WIFI_EVENT, WIFI_EVENT_STA_START, 0, 0);
    return ESP_OK;
}

esp_err_t esp_wifi_stop(void)
{
    s_started = false;
    return s_inited ? ESP_OK : ESP_ERR_WIFI_NOT_INIT;
}

esp_err_t esp_wifi_deinit(void)
{
    if (!s_inited || s_started) {
        return s_inited ? ESP_ERR_WIFI_NOT_STOPPED : ESP_ERR_WIFI_NOT_INIT;
    }
    s_inited = false;
    return ESP_OK;
}

esp_err_t esp_wifi_connect(void)
{
    if (!s_started) {
        return ESP_ERR_WIFI_NOT_STARTED;
    }
    s_connects++;
    if (s_connects_refused > 0) {
        s_connects_refused--;
        return ESP_ERR_WIFI_CONN;
    }
    if (s_join == JOIN_OK) {
        post_in(IP_EVENT, IP_EVENT_STA_GOT_IP, 120, s_ip);
    } else if (s_join == JOIN_FAIL) {
        post_in(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, 120, 0);
    }
    /* Unscripted: the radio is on, the association never completes and
     * nothing reports a failure either. That is a real state - a panel in
     * range of nothing - and it is the default because a double that joined
     * on its own would make every offline branch unreachable. */
    return ESP_OK;
}

esp_err_t esp_wifi_scan_start(const wifi_scan_config_t *config, bool block)
{
    (void) config;
    (void) block;
    if (!s_started) {
        return ESP_ERR_WIFI_NOT_STARTED;
    }
    s_scans++;
    if (s_scan_err != ESP_OK) {
        return s_scan_err;
    }
    if (s_naps == 0) {
        /* Not an empty list. "There are no networks here" is a different
         * fact from "nobody said what is here", and the OS shows a different
         * screen for each. */
        return ESP_ERR_NOT_FOUND;
    }
    s_scan_done = true;
    s_access_points_read = 0;
    return ESP_OK;
}

static void record_fill(int index, wifi_ap_record_t *record)
{
    memset(record, 0, sizeof(*record));
    /* Copied bounded rather than formatted: a formatted copy is where a scan
     * result silently loses its last character. */
    memcpy(record->ssid, s_access_points[index].ssid, sizeof(record->ssid));
    record->ssid[sizeof(record->ssid) - 1] = '\0';
    record->rssi = s_access_points[index].rssi;
    record->authmode = s_access_points[index].open ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
}

esp_err_t esp_wifi_scan_get_ap_num(uint16_t *number)
{
    if (!s_scan_done) {
        return ESP_ERR_WIFI_NOT_STARTED;
    }
    *number = (uint16_t) (s_naps - s_access_points_read);
    return ESP_OK;
}

esp_err_t esp_wifi_scan_get_ap_record(wifi_ap_record_t *record)
{
    if (!s_scan_done || s_access_points_read >= s_naps) {
        return ESP_ERR_WIFI_NOT_STARTED;
    }
    record_fill(s_access_points_read++, record);
    return ESP_OK;
}

esp_err_t esp_wifi_clear_ap_list(void)
{
    s_scan_done = false;
    return ESP_OK;
}

esp_err_t esp_wifi_scan_get_ap_records(uint16_t *number,
                                       wifi_ap_record_t *ap_records)
{
    if (!s_scan_done) {
        return ESP_ERR_WIFI_NOT_STARTED;
    }
    if (!number || !ap_records) {
        return ESP_ERR_INVALID_ARG;
    }
    int unread = s_naps - s_access_points_read, count = unread < (int) *number ? unread : (int) *number;
    for (int index = 0; index < count; index++) {
        record_fill(s_access_points_read + index, &ap_records[index]);
    }
    *number = (uint16_t) count;
    s_scan_done = false;
    return ESP_OK;
}

/* --------------------------------------------------- what a scenario drives */

void fake_wifi_reset(void)
{
    s_nreg = 0;
    s_nqueued = 0;
    s_loop_up = false;
    s_inited = s_started = false;
    s_init_err = s_start_err = ESP_OK;
    s_connects_refused = 0;
    s_mode = 0;
    s_starts = s_connects = s_scans = 0;
    s_sta_ssid[0] = s_sta_pass[0] = s_ap_ssid[0] = '\0';
    s_naps = 0;
    s_scan_err = ESP_OK;
    s_scan_done = false;
    s_join = JOIN_UNSCRIPTED;
    s_ip = 0;
    s_drop_after_ms = -1;
    s_have_ip = false;
}

void fake_wifi_set_mac(const uint8_t mac[6]) { memcpy(s_mac, mac, 6); }
void fake_wifi_no_radio(bool none) { s_no_radio = none; }

void fake_wifi_add_ap(const char *ssid, int8_t rssi, bool open)
{
    if (s_naps >= MAX_ACCESS_POINTS) {
        fprintf(stderr, "fake_wifi: at most %d networks; %s is not heard\n", MAX_ACCESS_POINTS, ssid ? ssid : "");
        return;
    }
    snprintf(s_access_points[s_naps].ssid, sizeof(s_access_points[s_naps].ssid), "%s", ssid ? ssid : "");
    s_access_points[s_naps].rssi = rssi;
    s_access_points[s_naps].open = open;
    s_naps++;
}

void fake_wifi_scan_fail(esp_err_t err) { s_scan_err = err; }

void fake_wifi_join_succeeds(uint32_t ip_be)
{
    s_join = JOIN_OK;
    s_ip = ip_be;
}

void fake_wifi_join_fails(void) { s_join = JOIN_FAIL; }

void fake_wifi_disconnect_after(int ms) { s_drop_after_ms = ms; }

void fake_wifi_init_fail(esp_err_t err) { s_init_err = err; }
void fake_wifi_start_fail(esp_err_t err) { s_start_err = err; }
void fake_wifi_refuse_connects(int count) { s_connects_refused = count; }
bool fake_wifi_holds_driver(void) { return s_inited; }

int         fake_wifi_mode(void)          { return s_mode; }
const char *fake_wifi_sta_ssid(void)      { return s_sta_ssid; }
const char *fake_wifi_sta_pass(void)      { return s_sta_pass; }
const char *fake_wifi_ap_ssid(void)       { return s_ap_ssid; }
int         fake_wifi_connect_count(void) { return s_connects; }
int         fake_wifi_scan_count(void)    { return s_scans; }
int         fake_wifi_start_count(void)   { return s_starts; }
int         fake_wifi_handler_count(void) { return s_nreg; }
