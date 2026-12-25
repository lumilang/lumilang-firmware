/*
 * The panel's clock (panel_time.c) choosing between NTP and the server's time (HA-40), on a fake wall clock, a fake
 * uptime and a fake SNTP client: NTP wins; the server's time sets the clock only after NTP's 30 s from the network
 * coming up, or a day after NTP's last answer; NTP's return takes the clock back; SNTP is never stopped.
 * @req HA-40 @req PLG-35
 *
 *     python3 panel/test/test_panel_globals.py    (runs this beside the globals' test)
 */
#include <stdio.h>
#include <string.h>

#include "panel_time.c"

static time_t s_clock;
static int64_t s_uptime_us;
static int s_starts, s_steps;
static esp_sntp_time_cb_t s_reply;
static int s_failures;

time_t time(time_t *out)
{
    if (out) *out = s_clock;
    return s_clock;
}

int settimeofday(const struct timeval *now, const struct timezone *zone)
{
    (void) zone;
    s_clock = now->tv_sec;
    s_steps++;
    return 0;
}

int64_t esp_timer_get_time(void) { return s_uptime_us; }

esp_err_t esp_netif_init(void) { return ESP_OK; }

esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *config)
{
    s_starts++;
    s_reply = config->sync_cb;
    return ESP_OK;
}

bool panel_nvs_text_get(const char *space, const char *key, char *out, size_t size)
{
    (void) space, (void) key, (void) out, (void) size;
    return false;
}

esp_err_t nvs_open(const char *space, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    (void) space, (void) mode, (void) handle;
    return ESP_FAIL;   /* the zone is not under test here */
}
esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value) { (void) handle, (void) key, (void) value; return ESP_FAIL; }
esp_err_t nvs_commit(nvs_handle_t handle) { (void) handle; return ESP_FAIL; }
void nvs_close(nvs_handle_t handle) { (void) handle; }

static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) s_failures++;
}

/* A fresh boot at uptime 2 s with an unsynced clock (2019), the network up and NTP asked. */
static void boot(void)
{
    s_clock = 1559347200;
    s_uptime_us = 2000000;
    s_asked = false;
    s_answered = false;
    s_source = PANEL_TIME_FROM_NONE;
    s_ntp_at = s_network_at = s_server_offset = s_followed = 0;
    s_starts = s_steps = 0;
    s_reply = NULL;
    panel_time_sync();
}

static void after(int64_t seconds)
{
    s_uptime_us += seconds * 1000000;
    s_clock += (time_t) seconds;
}

static void ntp_answers(time_t at)
{
    s_clock = at;   /* lwIP steps the clock itself, then calls back */
    s_reply(&(struct timeval){.tv_sec = at});
}

static void ntp_wins(void)
{
    boot();
    check(s_starts == 1 && panel_time_state() == PANEL_TIME_WAITING, "boot asks NTP and waits");
    check(panel_time_server(1546300800LL) == ESP_ERR_INVALID_ARG && panel_time_server(4102444800LL) == ESP_ERR_INVALID_ARG,
          "a server time before 2020 or from 2100 on is refused");
    check(panel_time_server(1766664000LL) == ESP_OK && s_steps == 0 && panel_time_state() == PANEL_TIME_WAITING,
          "the server's time 3 s after the network came up is held: NTP has its 30 s");
    after(20);
    ntp_answers(1766664100);
    check(panel_time_source() == PANEL_TIME_FROM_NTP && panel_time_state() == PANEL_TIME_SYNCED, "NTP answers within 30 s: NTP wins");
    after(60);
    check(panel_time_now(NULL) && s_steps == 0 && s_clock == 1766664160, "the held server time is never applied over it");
    after(3600);
    check(panel_time_server(1766667700LL) == ESP_OK && s_steps == 0 && panel_time_source() == PANEL_TIME_FROM_NTP,
          "nor is the hourly server time while NTP answered within a day");
}

static void offline_then_ntp_returns(void)
{
    boot();
    panel_time_server(1766664000LL);   /* uptime 2 s: offset 1766663998 */
    after(29);
    check(panel_time_now(NULL) == false && s_steps == 0, "offline: 29 s after the network came up the clock still waits");
    after(1);
    char clock_text[16];
    setenv("TZ", "UTC0", 1);
    tzset();
    check(panel_time_format(clock_text, sizeof clock_text, "%H:%M:%S") == 8 && !strcmp(clock_text, "12:00:30") && s_steps == 1,
          "at 30 s the held server time is taken, advanced by the time it was held");
    check(panel_time_source() == PANEL_TIME_FROM_SERVER && panel_time_state() == PANEL_TIME_SYNCED,
          "the source reads server, and the clock counts as synced for g.time.valid and up/health");
    check(s_reply != NULL && s_starts == 1, "SNTP keeps running: NTP may come back");
    panel_time_now(NULL);
    panel_time_server(1766664030LL);   /* the same instant again */
    check(s_steps == 1, "a server time that matches the clock steps nothing");
    after(3600);
    check(panel_time_server(1766667631LL) == ESP_OK && s_steps == 2 && s_clock == 1766667631, "the hourly server time sets it again");
    after(10);
    ntp_answers(1766667641);
    check(panel_time_source() == PANEL_TIME_FROM_NTP && s_clock == 1766667641, "NTP returns and takes over");
    after(3600);
    check(panel_time_server(1766671200LL) == ESP_OK && s_steps == 2 && s_clock == 1766671241, "and the server's time yields to it again");

    after(86400 - 3600 - 10);
    panel_time_server(1766754000LL);
    check(s_steps == 2, "an NTP answer under a day old still wins");
    after(3600);
    check(panel_time_server(1766757600LL) == ESP_OK && s_steps == 3 && s_clock == 1766757600 &&
              panel_time_source() == PANEL_TIME_FROM_SERVER,
          "a day after NTP's last answer the server's time takes over");
}

static void late_server_time(void)
{
    boot();
    after(40);
    check(panel_time_server(1766664000LL) == ESP_OK && s_clock == 1766664000 && s_steps == 1,
          "a server time arriving after the 30 s is taken at once");
    panel_time_sync();
    after(5);
    panel_time_server(1766664100LL);
    check(s_steps == 1, "a new network start gives NTP its 30 s again");
}

int main(void)
{
    ntp_wins();
    offline_then_ntp_returns();
    late_server_time();
    return s_failures != 0;
}
