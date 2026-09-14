/*
 * The plugins capability: four function pointers, and the one piece of
 * translation the seam needs.
 *
 * No policy here, deliberately - which ids may be asked for, how long a
 * request waits, whether a removal is allowed while a push is open, all live
 * on the panel side where a host `cc` tests them (panel/main/plug_request.c,
 * panel/test/test_plug_request.py). What this file owns is the shape a plugin
 * sees: a struct instead of six out-parameters, an enum instead of a word.
 *
 * Every accessor answers safely when nothing registered. An image composed
 * with this capability and an application that never provided one is a real
 * composition mistake, and it should show up as an empty list and a refusal
 * with a sentence, not a crash on the first tap - the same reasoning
 * cap_store.c states for the same shape.
 */
/* @req PLG-77 */
#include <stdio.h>
#include <string.h>

#include "cap_plugins.h"

static bool (*s_nth)(size_t, char *, size_t, char *, size_t, uint32_t *);
static const char *(*s_ask)(const char *);
static const char *(*s_drop)(const char *);
static bool (*s_asked)(char *, size_t, char *, size_t, uint32_t *, uint32_t *);

void cap_plugins_provide(
    bool (*nth)(size_t i, char *id, size_t idn, char *version, size_t vern,
                uint32_t *length),
    const char *(*ask)(const char *id),
    const char *(*drop)(const char *id),
    bool (*asked)(char *id, size_t idn, char *state, size_t staten,
                  uint32_t *written, uint32_t *total))
{
    s_nth   = nth;
    s_ask   = ask;
    s_drop  = drop;
    s_asked = asked;
}

bool cap_plugins_available(void)
{
    return s_nth != NULL;
}

size_t cap_plugins_installed(cap_plugins_entry_t *out, size_t max)
{
    if (!s_nth) {
        return 0;
    }
    size_t n = 0;
    /* Bounded by CAP_PLUGINS_MAX rather than by `max`: the return has to be
     * the board's real count even when the caller's array is smaller, which is
     * the contract this call shares with snprintf(). The provider stops
     * answering at its own ceiling, so this loop terminates on `nth` returning
     * false; the bound is the belt for a provider that ever did not. */
    for (size_t i = 0; i < CAP_PLUGINS_MAX; i++) {
        char     id[CAP_PLUGINS_ID_LEN];
        char     version[CAP_PLUGINS_VERSION_LEN];
        uint32_t length = 0;
        if (!s_nth(i, id, sizeof(id), version, sizeof(version), &length)) {
            break;
        }
        if (n < max && out != NULL) {
            snprintf(out[n].id, sizeof(out[n].id), "%s", id);
            snprintf(out[n].version, sizeof(out[n].version), "%s", version);
            out[n].length = length;
        }
        n++;
    }
    return n;
}

/* The one translation. An unrecognised word is NONE rather than whichever
 * enumerator happens to sit at a stale value - see cap_plugins.h on why the
 * seam carries a word at all. */
static cap_plugins_req_t state_of(const char *word)
{
    if (!strcmp(word, "waiting"))    { return CAP_PLUGINS_WAITING; }
    if (!strcmp(word, "arriving"))   { return CAP_PLUGINS_ARRIVING; }
    if (!strcmp(word, "installed"))  { return CAP_PLUGINS_INSTALLED; }
    if (!strcmp(word, "unanswered")) { return CAP_PLUGINS_UNANSWERED; }
    return CAP_PLUGINS_NONE;
}

void cap_plugins_status(cap_plugins_status_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    char word[16] = {0};
    if (s_asked && s_asked(out->id, sizeof(out->id), word, sizeof(word),
                           &out->written, &out->total)) {
        out->state = state_of(word);
    }
    if (out->state != CAP_PLUGINS_ARRIVING) {
        /* Said once, here, rather than trusted of every provider: bytes are
         * the receiver's open session and there is no session in any other
         * state. */
        out->written = 0;
        out->total = 0;
    }
}

/* cap_plugins_request() and cap_plugins_remove() are the same three steps
 * against different pointers - no provider, the provider's own refusal, or
 * done - so they share them rather than saying them twice. */
static esp_err_t forward(const char *(*fn)(const char *), const char *id,
                         const char *absent, char *why, size_t whyn)
{
    if (!fn) {
        if (why && whyn) {
            snprintf(why, whyn, "%s", absent);
        }
        return ESP_ERR_NOT_SUPPORTED;
    }
    const char *refused = fn(id);
    if (refused) {
        if (why && whyn) {
            snprintf(why, whyn, "%s", refused);
        }
        return ESP_ERR_INVALID_STATE;
    }
    if (why && whyn) {
        why[0] = '\0';
    }
    return ESP_OK;
}

esp_err_t cap_plugins_request(const char *id, char *why, size_t whyn)
{
    return forward(s_ask, id, "this image cannot ask for a plugin", why, whyn);
}

esp_err_t cap_plugins_remove(const char *id, char *why, size_t whyn)
{
    return forward(s_drop, id, "this image has no plugin storage", why, whyn);
}
