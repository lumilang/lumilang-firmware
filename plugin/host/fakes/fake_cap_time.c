/* @req PLG-21
 *
 * The `time` capability's double, which is the capability.
 *
 * @double-uses-real plugin/caps/cap_time/cap_time.c
 *
 * cap_time.c is four function pointers and the tri-state composed out of two
 * of them; the clock itself is panel/main/panel_time.c, which is on the other
 * side of the registration seam. So the double is the real file plus a
 * scripted application behind it, and what a test programs here is the panel:
 * exactly the seam the capability was built around, and the same arrangement
 * fake_cap_store.c uses for the same reason.
 *
 * That the formatting is real matters more than it looks. cap_time_format()
 * is the call a plugin draws a clock with, and this double runs the same
 * strftime() against the same struct tm the panel would - so a test asserting
 * on `14:05` is asserting on the conversion and not on a canned string. What
 * it cannot exercise is the step from an SNTP reply, because there is no SNTP
 * client on this tier: a scripted answer is set, not received.
 *
 * The default matters and is easy to get wrong. With nothing registered the
 * real capability answers CAP_TIME_UNASKED, false from cap_time_now(), an
 * empty cap_time_format() and ESP_ERR_INVALID_STATE from cap_time_sync() -
 * because an image composed with this capability whose application forgot to
 * register is a real composition mistake and should read as a panel that does
 * not know the time. A test starts in that state; the three
 * fake_captime_* setters below are how it stops being in it.
 *
 * The helpers are `fake_captime_` and not `fake_time_`: plugin/host/platform/
 * fake_time.c already owns `fake_time_*` for the OS tier's clock, both files
 * are linked into an OS-tier build that carries this capability, and two
 * definitions of fake_time_reset() is a link error rather than a warning.
 */
#include "cap_time.h"

#include <string.h>
#include <time.h>

#include "fakes.h"

static bool   s_asked;
static bool   s_synced;
static time_t s_at;
static int    s_syncs;

static bool p_now(time_t *out)
{
    if (!s_synced) {
        return false;
    }
    if (out) {
        *out = s_at;
    }
    return true;
}

static bool p_asked(void)
{
    return s_asked;
}

static size_t p_format(char *out, size_t n, const char *fmt)
{
    time_t t;
    if (!out || n == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!p_now(&t)) {
        return 0;
    }
    struct tm tm;
    localtime_r(&t, &tm);
    return strftime(out, n, fmt, &tm);
}

static esp_err_t p_sync(void)
{
    s_syncs++;
    s_asked = true;
    return ESP_OK;
}

void fake_captime_reset(void)
{
    /* Back to an image whose application never registered a clock. */
    cap_time_provide(NULL, NULL, NULL, NULL);
    s_asked = false;
    s_synced = false;
    s_at = 0;
    s_syncs = 0;
}

/* A panel that is registered and has not asked: CAP_TIME_UNASKED, with a real
 * application behind it. The state a board is in for the first instants of a
 * boot. */
void fake_captime_provide_defaults(void)
{
    cap_time_provide(p_now, p_asked, p_format, p_sync);
}

/* Asked, no answer: CAP_TIME_WAITING. A panel on a network with no route out,
 * which is the state this capability exists to be able to name. */
void fake_captime_waiting(void)
{
    fake_captime_provide_defaults();
    s_asked = true;
    s_synced = false;
}

/* An answer landed, at this instant: CAP_TIME_SYNCED. */
void fake_captime_answers(int64_t unix_seconds)
{
    fake_captime_provide_defaults();
    s_asked = true;
    s_synced = true;
    s_at = (time_t) unix_seconds;
}

/* How many times something called cap_time_sync(). A plugin that asks for the
 * time in init() is the behaviour this records. */
int fake_captime_sync_count(void)
{
    return s_syncs;
}

/* The zone setter behind cap_time_zone() (1.1): records what the panel was told. */
static char s_zone[64];

static esp_err_t p_zone(const char *posix)
{
    if (!posix || strlen(posix) >= sizeof s_zone) return ESP_ERR_INVALID_ARG;
    strcpy(s_zone, posix);
    return ESP_OK;
}

void fake_captime_provide_zone(void)
{
    s_zone[0] = '\0';
    cap_time_provide_zone(p_zone);
}

const char *fake_captime_zone(void)
{
    return s_zone;
}

/* The setter behind cap_time_server() (1.2): records the last time the server gave, refusing as the panel does. */
static int64_t s_server_seconds;

static esp_err_t record_server(int64_t unix_seconds)
{
    if (unix_seconds < 1577836800LL || unix_seconds >= 4102444800LL) return ESP_ERR_INVALID_ARG;
    s_server_seconds = unix_seconds;
    return ESP_OK;
}

void fake_captime_provide_server(void)
{
    s_server_seconds = 0;
    cap_time_provide_server(record_server);
}

int64_t fake_captime_server_seconds(void)
{
    return s_server_seconds;
}
