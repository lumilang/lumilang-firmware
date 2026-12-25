/*
 * The time capability: a registry of four function pointers.
 *
 * There is no clock here on purpose. The SNTP client, the timezone rule and
 * the test for whether an answer arrived live in panel/main/panel_time.c,
 * where the panel's own three screens read them; a second answer here would
 * be a second opinion, which is the whole defect this capability was written
 * to remove. What this file owns is the indirection that lets a plugin ask
 * the panel's clock without the application having to be reachable from a
 * component - which it is not: IDF links `main` first, so a component
 * referencing back into it does not resolve, and naming `main` in REQUIRES is
 * a cycle because main already depends on everything. Both fail at link time
 * and both fail quietly.
 *
 * The one piece of logic that is here rather than there is the tri-state, and
 * it is here because it costs no type at the registration seam: `synced` is
 * "there is a trustworthy time", `asked` is "a request went out", and the
 * three states are the three combinations that can occur. That is what lets
 * the application declare cap_time_provide() weak without including this
 * header, exactly as it does for cap_store.
 *
 * Every accessor answers safely when nothing was registered. An image
 * composed with this capability and an application that forgot to register is
 * a real composition mistake, and it should show up as a panel that does not
 * know the time rather than as a crash on the first tick.
 */
/* @req PLG-35 */
/* @req PLG-1 */
#include "cap_time.h"

static bool      (*s_now)(time_t *);
static bool      (*s_asked)(void);
static size_t    (*s_format)(char *, size_t, const char *);
static esp_err_t (*s_sync)(void);

void cap_time_provide(bool (*now)(time_t *),
                      bool (*asked)(void),
                      size_t (*format)(char *, size_t, const char *),
                      esp_err_t (*sync)(void))
{
    s_now    = now;
    s_asked  = asked;
    s_format = format;
    s_sync   = sync;
}

cap_time_state_t cap_time_state(void)
{
    time_t t;
    if (s_now && s_now(&t)) {
        return CAP_TIME_SYNCED;
    }
    /* Asked but not answered is WAITING; anything else - including an image
     * that registered no clock - is UNASKED. Nothing here can distinguish
     * "the request is in flight" from "the request was refused by a stack
     * that is not up", and it should not pretend to: both are a panel that
     * asked and has no answer, and the age of the state is what tells them
     * apart. That is the caller's uptime, not this capability's. */
    if (s_asked && s_asked()) {
        return CAP_TIME_WAITING;
    }
    return CAP_TIME_UNASKED;
}

bool cap_time_now(time_t *out)
{
    return s_now ? s_now(out) : false;
}

size_t cap_time_format(char *out, size_t n, const char *fmt)
{
    if (!out || n == 0) {
        return 0;
    }
    if (!s_format) {
        out[0] = '\0';
        return 0;
    }
    return s_format(out, n, fmt);
}

esp_err_t cap_time_sync(void)
{
    return s_sync ? s_sync() : ESP_ERR_INVALID_STATE;
}

static esp_err_t (*s_zone)(const char *);
static esp_err_t (*s_server)(int64_t);

void cap_time_provide_zone(esp_err_t (*zone)(const char *posix))
{
    s_zone = zone;
}

void cap_time_provide_server(esp_err_t (*server)(int64_t unix_seconds))
{
    s_server = server;
}

esp_err_t cap_time_zone(const char *posix)
{
    return s_zone ? s_zone(posix) : ESP_ERR_INVALID_STATE;
}

esp_err_t cap_time_server(int64_t unix_seconds)
{
    return s_server ? s_server(unix_seconds) : ESP_ERR_INVALID_STATE;
}
