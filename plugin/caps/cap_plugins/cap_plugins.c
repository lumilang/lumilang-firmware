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

static size_t (*s_list)(char *, size_t, char *, size_t, uint32_t *, size_t);
static const char *(*s_ask)(const char *);
static const char *(*s_drop)(const char *);
static bool (*s_asked)(char *, size_t, char *, size_t, uint32_t *, uint32_t *);
static bool (*s_install)(const char *, const char *, const char *, uint32_t, const char *, const char *,
                         const char *, char *, size_t);
static bool (*s_can_install)(const char *);
static bool (*s_put)(const char *, const char *, uint32_t, cap_plugins_pull_t, void *, char *, size_t);
static long (*s_read)(const char *, uint32_t, void *, size_t);
static uint32_t (*s_stamp)(void);

void cap_plugins_provide(
    size_t (*list)(char *ids, size_t idn, char *versions, size_t vern,
                   uint32_t *lengths, size_t max),
    const char *(*ask)(const char *id),
    const char *(*drop)(const char *id),
    bool (*asked)(char *id, size_t idn, char *state, size_t staten,
                  uint32_t *written, uint32_t *total))
{
    s_list  = list;
    s_ask   = ask;
    s_drop  = drop;
    s_asked = asked;
}

void cap_plugins_provide_install(
    bool (*install)(const char *id, const char *kind, const char *url, uint32_t bytes, const char *sha256,
                    const char *version, const char *caps, char *why, size_t why_size),
    bool (*can_install)(const char *caps))
{
    s_install = install;
    s_can_install = can_install;
}

bool cap_plugins_can_install(const char *caps)
{
    return s_install && s_can_install && s_can_install(caps);
}

bool cap_plugins_available(void)
{
    return s_ask != NULL;
}

size_t cap_plugins_installed(cap_plugins_entry_t *out, size_t max)
{
    if (!s_list) {
        return 0;
    }
    /* One crossing, into three flat arrays, then shaped into the struct a
     * plugin was promised. The intermediate is what lets the seam stay free of
     * a type neither side may name (cap_plugins.h) without either side
     * guessing the other's layout - each array's stride travels with it.
     *
     * On this stack rather than static: it is live only for this call, the
     * ceiling is eight, and a screen redrawing itself is the only caller. */
    char     ids[CAP_PLUGINS_MAX][CAP_PLUGINS_ID_LEN];
    char     versions[CAP_PLUGINS_MAX][CAP_PLUGINS_VERSION_LEN];
    uint32_t lengths[CAP_PLUGINS_MAX];

    size_t got = s_list(&ids[0][0], CAP_PLUGINS_ID_LEN,
                        &versions[0][0], CAP_PLUGINS_VERSION_LEN,
                        lengths, CAP_PLUGINS_MAX);
    /* The provider's return may exceed what it was given room for - the
     * contract this call passes on to its own caller. Only what fits was
     * written, so only that much may be copied out. */
    size_t have = got < CAP_PLUGINS_MAX ? got : CAP_PLUGINS_MAX;
    size_t shown = 0;
    for (size_t index = 0; index < have; index++) {
        if (ids[index][0] == '.') { got--; continue; }   /* a design on trial (PLG-198): nobody installed it */
        if (shown >= max || out == NULL) continue;
        /* A precision, not a bare %s: the arrays and the struct fields are the
         * same width, and gcc cannot see that a provider terminated what it
         * wrote, so it reads the copy as up to a whole row into a field of one
         * row and refuses (-Werror=format-truncation, on the target's
         * 32-bit build - the host tier does not run this warning). Saying the
         * bound out loud is also the honest thing: a provider that did not
         * terminate is exactly the case this stops. */
        snprintf(out[shown].id, sizeof(out[shown].id), "%.*s",
                 (int) (CAP_PLUGINS_ID_LEN - 1), ids[index]);
        snprintf(out[shown].version, sizeof(out[shown].version), "%.*s",
                 (int) (CAP_PLUGINS_VERSION_LEN - 1), versions[index]);
        out[shown++].length = lengths[index];
    }
    return got;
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
        /* The single owner of "bytes mean nothing outside ARRIVING". A
         * provider is not asked to enforce it too - two enforcement points
         * for one rule is how a third state that should carry bytes gets
         * added in one of them. */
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

esp_err_t cap_plugins_install(const char *id, const char *kind, const char *url, uint32_t bytes,
                              const char *sha256, const char *version, const char *caps,
                              char *why, size_t why_size)
{
    char sentence[160] = "this image cannot install from the store";
    bool done = s_install && s_install(id, kind, url, bytes, sha256, version, caps, sentence, sizeof sentence);
    if (why && why_size) {
        snprintf(why, why_size, "%s", done ? "" : sentence);
    }
    return done ? ESP_OK : s_install ? ESP_ERR_INVALID_STATE : ESP_ERR_NOT_SUPPORTED;
}

void cap_plugins_provide_local(
    bool (*put)(const char *id, const char *kind, uint32_t bytes, cap_plugins_pull_t pull, void *context,
                char *why, size_t why_size),
    long (*read)(const char *id, uint32_t at, void *out, size_t room), uint32_t (*stamp)(void))
{
    s_put = put;
    s_read = read;
    s_stamp = stamp;
}

esp_err_t cap_plugins_put(const char *id, const char *kind, uint32_t bytes, cap_plugins_pull_t pull, void *context,
                          char *why, size_t why_size)
{
    char sentence[160] = "this image has no plugin storage";
    bool done = s_put && s_put(id, kind, bytes, pull, context, sentence, sizeof sentence);
    if (why && why_size) {
        snprintf(why, why_size, "%s", done ? "" : sentence);
    }
    return done ? ESP_OK : s_put ? ESP_ERR_INVALID_STATE : ESP_ERR_NOT_SUPPORTED;
}

long cap_plugins_read(const char *id, uint32_t at, void *out, size_t room)
{
    return s_read ? s_read(id, at, out, room) : -1;
}

uint32_t cap_plugins_stamp(void) { return s_stamp ? s_stamp() : 0; }
