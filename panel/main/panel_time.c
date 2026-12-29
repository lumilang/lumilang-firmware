/* @req PLG-35
 * @req UI-10
 *
 * The panel's one clock.
 *
 * Two things live here and they were previously in four places between them:
 * starting the SNTP client, which the clock screen did in its last four
 * lines, and deciding whether the resulting time means anything, which was
 * the same `tm_year < 120` written out in three screens.
 *
 * When the request goes out, and why that changed
 * -----------------------------------------------
 * It used to go out from the Wi-Fi association callback:
 * the clock's own sync call had exactly one caller, on_wifi() in main.c, reached
 * only through panel_wifi_start(), which is inside `#if !PANEL_SIM`. So the
 * clock was a function of *being associated to Wi-Fi* rather than of *having
 * a route*. A board composed with a non-Wi-Fi link gets an address and never
 * asks; the emulator, which always has a route and never has Wi-Fi, never
 * asked at all. A capability whose whole purpose is to report sync state
 * cannot be built on that, because its answer on a perfectly connected board
 * would be `waiting` for a reason that has nothing to do with the network.
 *
 * So the request now goes out at boot, from app_main, on every board and on
 * the bench, and the association callback is left as a nudge rather than the
 * trigger. The reason that is safe and not merely convenient is that lwIP's
 * SNTP client is already written for a route that is not there yet: a request
 * that gets no answer is retried on a backoff that doubles to a cap of tens
 * of seconds, indefinitely, so a link that comes up two minutes into a boot
 * is picked up within a minute of doing so. Making the start conditional on
 * an event was re-implementing that badly, and getting it wrong for every
 * link that does not post the one event it watched.
 *
 * esp_netif_init() is called here rather than assumed, for the same reason
 * cap_tcp_up() calls it: it is idempotent, and lwIP's core has to be up
 * before sntp_init() can create a socket. An image whose set asked for no
 * network capability still pays for it - one lwIP task - and that is the
 * honest cost of a panel that knows the time in every image. It is RAM and
 * not flash: this file is compiled unconditionally and names
 * esp_netif_sntp_init(), so lwIP is linked into every panel image anyway.
 *
 * How "answered" is known
 * -----------------------
 * Two signals, and the first is the real one.
 *
 *   1. The SNTP client's own sync callback. `sync_cb` is a field of
 *      esp_sntp_config_t, which plugin/host/shim/esp_netif_sntp.h already
 *      declares, so this is a question both tiers can answer - which the
 *      comment in ui_settings.c said was the thing standing between the panel
 *      and a real answer. It fires when a server's reply is applied.
 *
 *   2. A clock that is already plausible. `tm_year >= 120` - 2020, a year no
 *      board reaches by counting up from its own boot - covers the case where
 *      something other than this file set the time, and it is the *only*
 *      surviving copy of that arithmetic in the tree. It is kept because the
 *      callback cannot fire for a step this file did not make, and it is kept
 *      here so that the day somebody adds an RTC there is one line to change.
 *
 * Neither can be unlearned. A synced panel that loses its network keeps the
 * clock it was given and keeps saying so, which is true: the time is still
 * approximately right, and drift is not what this state is about.
 */
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "nvs.h"

#include "panel_time.h"
#include "screen_confirm.h"   /* panel_nvs_text_get */

static const char *TAG = "panel.time";

/* Until the server names the zone (HA-40): Central European time with the EU's daylight rule. */
#define PANEL_TZ  "CET-1CEST,M3.5.0,M10.5.0/3"
#define PANEL_TZ_NS "time"

#define PANEL_NTP "pool.ntp.org"

/* 2020, as tm_year counts it. The last copy of this number in the tree. */
#define PANEL_TIME_PLAUSIBLE_YEAR 120

/* The server's times a panel takes: 2020-01-01 up to 2100-01-01, UTC, in seconds. */
#define PANEL_TIME_SERVER_FIRST 1577836800LL
#define PANEL_TIME_SERVER_END   4102444800LL

/* NTP first; the server's time (HA-40) once NTP is silent this long after the network came up, or since its last
 * answer. SNTP never stops, so NTP takes the clock back. lwIP fails a first attempt in 5 s delay + 15 s timeout; at
 * ±10 ppm a day-old NTP time is off by under 1 s. */
#define NTP_GRACE_SECONDS 30u
#define NTP_FRESH_SECONDS 86400u

static bool                         s_asked;
static volatile bool                s_answered;
static volatile panel_time_source_t s_source;
/* Uptime seconds + 1 (0: never) of NTP's last answer and of the network coming up; 32-bit, so any task reads them whole. */
static volatile uint32_t s_ntp_at, s_network_at;
/* The server's latest time as unix seconds minus uptime seconds (0: none), and the one the clock was last stepped to. */
static volatile uint32_t s_server_offset, s_followed;

static uint32_t uptime_seconds(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000000) + 1;
}
#if CONFIG_PANEL_CLOCK_CHIP
static bool s_from_chip;
static void (*s_on_answer)(void);

void panel_time_set_from_chip(time_t seconds)
{
    struct timeval chip = {.tv_sec = seconds};
    settimeofday(&chip, NULL);
    s_from_chip = true;
}

void panel_time_on_answer(void (*callback)(void))
{
    s_on_answer = callback;
}
#endif

/* Called by the SNTP client on the lwIP task when a reply is applied. It does
 * one store and nothing else: this runs on somebody else's task, and a flag
 * a reader polls is the whole of the crossing. */
static void on_sync(struct timeval *tv)
{
    (void) tv;
    s_ntp_at = uptime_seconds();
    s_followed = 0;
    s_source = PANEL_TIME_FROM_NTP;
    s_answered = true;
#if CONFIG_PANEL_CLOCK_CHIP
    if (s_on_answer) s_on_answer();
#endif
}

esp_err_t panel_time_sync(void)
{
    s_network_at = uptime_seconds();
    if (s_asked) {
        return ESP_OK;
    }

    /* The zone first, so that a reply landing between these two lines is
     * converted with the rule already in place. */
    char zone[PANEL_TIME_ZONE_MAX];
    if (!panel_nvs_text_get(PANEL_TZ_NS, "posix", zone, sizeof zone)) strcpy(zone, PANEL_TZ);
    setenv("TZ", zone, 1);
    tzset();

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "no network stack (%s); this panel will not learn the time",
                 esp_err_to_name(err));
        return err;
    }

    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG(PANEL_NTP);
    cfg.sync_cb = on_sync;
    /* The default config asks for a sync semaphore. Nothing here ever waits
     * on one - a panel draws `--:--` and carries on rather than blocking a
     * boot on a server that may not be reachable - so it is an allocation
     * with no reader. */
    cfg.wait_for_sync = false;

    err = esp_netif_sntp_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "the time request did not start (%s)", esp_err_to_name(err));
        return err;
    }

    s_asked = true;
    ESP_LOGI(TAG, "asking %s what time it is", PANEL_NTP);
    return ESP_OK;
}

esp_err_t panel_time_zone(const char *posix)
{
    if (!panel_time_zone_ok(posix)) {
        ESP_LOGW(TAG, "zone refused: not a POSIX TZ rule of under %d bytes", PANEL_TIME_ZONE_MAX);
        return ESP_ERR_INVALID_ARG;
    }
    const char *now = getenv("TZ");
    if (now && !strcmp(now, posix)) return ESP_OK;
    setenv("TZ", posix, 1);
    tzset();
    nvs_handle_t h;
    esp_err_t err = nvs_open(PANEL_TZ_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_str(h, "posix", posix);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "zone %s%s", posix, err == ESP_OK ? "" : " (not kept: flash refused it)");
    return ESP_OK;
}

/* Steps the clock to the server's latest time once NTP has had its chance; any task, cheap when nothing is new. */
static void follow_server(void)
{
    uint32_t offset = s_server_offset;
    if (!offset || offset == s_followed) return;
    uint32_t now = uptime_seconds();
    if ((s_ntp_at && now - s_ntp_at < NTP_FRESH_SECONDS) || now - s_network_at < NTP_GRACE_SECONDS) return;
    struct timeval server = {.tv_sec = (time_t) offset + now};
    settimeofday(&server, NULL);
    s_followed = offset;
    if (s_source != PANEL_TIME_FROM_SERVER) ESP_LOGI(TAG, "the server's time set the clock: no NTP answer");
    s_source = PANEL_TIME_FROM_SERVER;
    s_answered = true;
#if CONFIG_PANEL_CLOCK_CHIP
    if (s_on_answer) s_on_answer();
#endif
}

esp_err_t panel_time_server(int64_t unix_seconds)
{
    if (unix_seconds < PANEL_TIME_SERVER_FIRST || unix_seconds >= PANEL_TIME_SERVER_END) {
        ESP_LOGW(TAG, "the server's time refused: outside 2020 to 2099");
        return ESP_ERR_INVALID_ARG;
    }
    s_server_offset = (uint32_t) (unix_seconds - uptime_seconds());
    follow_server();
    return ESP_OK;
}

#if PANEL_SIM
/* The bench's clock (CLOCKSET): the time set as an answer, whatever NTP said, so a test can make the clock right or wrong. */
void panel_time_bench_set(int64_t unix_seconds)
{
    struct timeval now = {.tv_sec = (time_t) unix_seconds};
    settimeofday(&now, NULL);
    s_source = PANEL_TIME_FROM_SERVER;
    s_answered = true;
}
#endif

/* Whether NTP or the server answered in this boot: a clock that survived a software restart, or that the chip held, is a time and not an answer. */
bool panel_time_answered(void)
{
    return s_answered;
}

/* A refusal by the clock's own dates asks NTP again: never twice within NTP_REASK_SECONDS, so a server that keeps a bad certificate
 * cannot make the panel flood the pool. The answer, if any, is judged at the next handshake. */
#define NTP_REASK_SECONDS 300u

void panel_time_ask_again(void)
{
    static uint32_t s_reasked;
    uint32_t now = uptime_seconds();
    if (!s_asked || (s_reasked && now - s_reasked < NTP_REASK_SECONDS)) return;
    s_reasked = now;
    if (esp_sntp_enabled()) esp_sntp_restart();
    ESP_LOGI(TAG, "a certificate is outside its dates by this clock: asking %s again", PANEL_NTP);
}

panel_time_source_t panel_time_source(void)
{
    return s_source;
}

bool panel_time_asked(void)
{
    return s_asked;
}

time_t panel_time_clock(void)
{
    return time(NULL);
}

bool panel_time_now(time_t *out)
{
    follow_server();
    time_t now = time(NULL);

    if (!s_answered) {
        struct tm tm;
        localtime_r(&now, &tm);
        if (tm.tm_year < PANEL_TIME_PLAUSIBLE_YEAR) {
            return false;
        }
    }
    if (out) {
        *out = now;
    }
    return true;
}

panel_time_state_t panel_time_state(void)
{
    time_t t;
#if CONFIG_PANEL_CLOCK_CHIP
    if (s_from_chip && !s_answered) {   /* a time, not an answer */
        return s_asked ? PANEL_TIME_WAITING : PANEL_TIME_UNASKED;
    }
#endif
    if (panel_time_now(&t)) {
        return PANEL_TIME_SYNCED;
    }
    return s_asked ? PANEL_TIME_WAITING : PANEL_TIME_UNASKED;
}

size_t panel_time_format(char *out, size_t n, const char *fmt)
{
    time_t now;
    if (!out || n == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!panel_time_now(&now)) {
        return 0;
    }
    struct tm tm;
    localtime_r(&now, &tm);
    return strftime(out, n, fmt, &tm);
}

/* Defined by cap_time, when a set asked for the `time` capability. Declared
 * here rather than included because the header ships with the capability and
 * is absent from an image composed without it; weak so this compiles and
 * links either way. The same shape as cap_store_provide() in main.c, and none
 * of the four arguments names a type from that header - which is why the
 * tri-state is composed on the capability's side out of `now` and `asked`. */
__attribute__((weak)) void cap_time_provide(
    bool (*now)(time_t *),
    bool (*asked)(void),
    size_t (*format)(char *, size_t, const char *),
    esp_err_t (*sync)(void));

__attribute__((weak)) void cap_time_provide_zone(esp_err_t (*zone)(const char *posix));
__attribute__((weak)) void cap_time_provide_server(esp_err_t (*server)(int64_t unix_seconds));

void panel_time_publish(void)
{
    if (cap_time_provide) {
        cap_time_provide(panel_time_now, panel_time_asked,
                         panel_time_format, panel_time_sync);
    }
    if (cap_time_provide_zone) cap_time_provide_zone(panel_time_zone);
    if (cap_time_provide_server) cap_time_provide_server(panel_time_server);
}
