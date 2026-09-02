/* @req PLG-30
 * @req PLAB-16
 *
 * The SNTP / time binding's double: a clock that does not move.
 *
 * @mirrors components/esp_netif/include/esp_netif_sntp.h
 *   refuse  esp_netif_sntp_init() with no scripted  -> ESP_OK, and the time
 *           answer                                     never changes
 *   refuse  a scripted failure                      -> that error, and the
 *                                                      time never changes
 *   accept  a scripted answer                       -> the clock jumps to it,
 *                                                      once, on init
 *
 * The refusal here is unusual and worth reading twice: an SNTP client that
 * cannot reach a server does not report an error to its caller, it simply
 * never syncs, and ui_clock.c is written for exactly that - it draws
 * `--:--:--` while `tm_year < 120` and the wall clock afterwards. So the
 * default is a panel whose time request went nowhere, which is the state a
 * panel is in for the first seconds of every boot and forever on a network
 * with no route out.
 *
 * The reason the clock is here at all rather than being the host's is the same
 * reason plugin/host/shim/esp_timer.h exists. A screen with a time on it is a
 * screen whose dump differs on every run, and an assertion that survives that
 * is an assertion that checks for a colon. Frozen, `ui_clock`'s output is a
 * string a test can write down.
 *
 * time() and localtime_r() are the host's own, driven from this offset, so
 * the strftime() in ui_clock.c is the same strftime() - what changes is only
 * what it is given. TZ is whatever the OS set with setenv(), which is how
 * ui_clock_sync_time() ends, so the conversion from the scripted instant to
 * the digits on the glass is the OS's own arithmetic and not this file's.
 *
 * What this cannot see: nothing about real timing. No round-trip delay, no
 * step versus slew, no leap second, and no way for a sync to land halfway
 * through a redraw. Those are the bugs a frozen clock buys the assertability
 * with.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_netif_sntp.h"
#include "platform.h"

/* Before 2020, so tm_year < 120 and ui_clock.c draws its "no time yet" face.
 * 2019-06-01T00:00:00Z, chosen for being unambiguously in that range and
 * nowhere near a DST boundary in the zone panel/main sets. */
#define UNSYNCED_EPOCH 1559347200

static int64_t   s_now = UNSYNCED_EPOCH;
static int64_t   s_answer;
static bool      s_have_answer;
static esp_err_t s_init_err;
static int       s_inits;
static char      s_server[64];
/* The callback the OS handed in. It is a field of esp_sntp_config_t rather
 * than a call of its own, which is why panel_time.c can ask "did an answer
 * land?" in a form this tier answers too - and why this double has to
 * actually make the call. A double that took the callback and never invoked
 * it would leave the panel's sync state permanently `waiting` on the host
 * while the device reported `answered`, which is the one difference between
 * the tiers that this whole binding exists to not have. */
static esp_sntp_time_cb_t s_sync_cb;

/* The host's time(), taken over. panel/main calls time(NULL) directly - it is
 * C, not IDF - so the seam is the libc symbol and not an IDF one. */
time_t time(time_t *t)
{
    time_t v = (time_t) s_now;
    if (t) {
        *t = v;
    }
    return v;
}

/* Apply a scripted answer and tell whoever asked, exactly as a reply landing
 * on the device does. Split out because an answer can be scripted before the
 * client starts or after it - a panel whose route appears two minutes into a
 * boot is the second - and both have to reach the callback. */
static void deliver(void)
{
    s_now = s_answer;
    if (s_sync_cb) {
        struct timeval tv = { .tv_sec = (time_t) s_now, .tv_usec = 0 };
        s_sync_cb(&tv);
    }
}

esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *config)
{
    s_inits++;
    if (config && config->num_of_servers > 0 && config->servers[0]) {
        snprintf(s_server, sizeof(s_server), "%s", config->servers[0]);
    }
    if (s_init_err != ESP_OK) {
        return s_init_err;
    }
    s_sync_cb = config ? config->sync_cb : NULL;
    if (s_have_answer) {
        deliver();
    }
    return ESP_OK;
}

/* --------------------------------------------------- what a scenario drives */

void fake_time_reset(void)
{
    s_now = UNSYNCED_EPOCH;
    s_answer = 0;
    s_have_answer = false;
    s_init_err = ESP_OK;
    s_inits = 0;
    s_server[0] = '\0';
    s_sync_cb = NULL;
}

void fake_time_set(int64_t unix_seconds) { s_now = unix_seconds; }
void fake_time_advance(int seconds)      { s_now += seconds; }

void fake_sntp_answers(int64_t unix_seconds)
{
    s_answer = unix_seconds;
    s_have_answer = true;
    if (s_inits > 0 && s_init_err == ESP_OK) {
        /* The client is already running, so this is a reply arriving rather
         * than one scripted in advance. Same path, same callback. */
        deliver();
    }
}

void fake_sntp_fail(esp_err_t err) { s_init_err = err; }

int         fake_sntp_init_count(void) { return s_inits; }
const char *fake_sntp_server(void)     { return s_server; }
