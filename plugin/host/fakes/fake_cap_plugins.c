/* @req PLG-21
 * @req PLG-77
 *
 * The `plugins` capability's double, which is the capability.
 *
 * @double-uses-real plugin/caps/cap_plugins/cap_plugins.c
 *
 * Same shape and same reasoning as fake_cap_store.c: cap_plugins.c is four
 * function pointers plus one word-to-enum mapping, and the behaviour worth
 * scripting is the *application* behind them - a board with nothing on
 * storage, a board holding two modules, a request nobody answered. So the
 * double is the real capability, and this file is the panel it is given.
 *
 * The default matters. With nothing provided the real capability answers
 * unavailable, an empty list, NONE, and refuses a request and a removal with
 * a sentence - which is an image composed with this capability whose
 * application never registered, and a plugin manager should draw that as "this
 * image cannot" rather than as an empty screen with live buttons. A test
 * starts there; fake_plugins_provide_defaults() is how it stops.
 */
#include "cap_plugins.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

#define HELD_MAX CAP_PLUGINS_MAX

static struct {
    char     id[CAP_PLUGINS_ID_LEN];
    char     version[CAP_PLUGINS_VERSION_LEN];
    uint32_t length;
} s_held[HELD_MAX];
static size_t s_n_held;

static char     s_asked_id[CAP_PLUGINS_ID_LEN];
static char     s_state[16];
static uint32_t s_written, s_total;

static char s_refuse_ask[128];
static char s_refuse_drop[128];
static char s_last_ask[CAP_PLUGINS_ID_LEN];
static char s_last_drop[CAP_PLUGINS_ID_LEN];
static int  s_asks, s_drops;
static char s_refuse_install[128];
static char s_last_install[CAP_PLUGINS_ID_LEN];
static int  s_installs;

static size_t p_list(char *ids, size_t idn, char *versions, size_t vern,
                     uint32_t *lengths, size_t max)
{
    for (size_t i = 0; i < s_n_held && i < max; i++) {
        snprintf(ids + i * idn, idn, "%s", s_held[i].id);
        snprintf(versions + i * vern, vern, "%s", s_held[i].version);
        lengths[i] = s_held[i].length;
    }
    /* The count, not what fitted - the contract a real provider keeps. */
    return s_n_held;
}

static const char *p_ask(const char *id)
{
    s_asks++;
    snprintf(s_last_ask, sizeof(s_last_ask), "%s", id ? id : "");
    if (s_refuse_ask[0]) {
        return s_refuse_ask;
    }
    /* What a real ask does: it opens a request and publishes. The board then
     * reports `waiting` until something answers, which is the state this
     * double must start in or a test would never see the case that matters. */
    snprintf(s_asked_id, sizeof(s_asked_id), "%s", id ? id : "");
    snprintf(s_state, sizeof(s_state), "waiting");
    s_written = s_total = 0;
    return NULL;
}

static const char *p_drop(const char *id)
{
    s_drops++;
    snprintf(s_last_drop, sizeof(s_last_drop), "%s", id ? id : "");
    if (s_refuse_drop[0]) {
        return s_refuse_drop;
    }
    for (size_t i = 0; i < s_n_held; i++) {
        if (!strcmp(s_held[i].id, id ? id : "")) {
            s_held[i] = s_held[s_n_held - 1];
            s_n_held--;
            return NULL;
        }
    }
    return "no such plugin on this board";
}

static bool provided_install(const char *id, const char *kind, const char *url, uint32_t bytes,
                      const char *sha256, const char *version, const char *caps, char *why, size_t why_size)
{
    (void) kind; (void) url; (void) sha256; (void) caps;
    s_installs++;
    snprintf(s_last_install, sizeof(s_last_install), "%s", id ? id : "");
    if (s_refuse_install[0]) {
        snprintf(why, why_size, "%s", s_refuse_install);
        return false;
    }
    fake_plugins_hold(id, version ? version : "1", bytes);
    return true;
}

static bool p_asked(char *id, size_t idn, char *state, size_t staten,
                    uint32_t *written, uint32_t *total)
{
    if (!s_asked_id[0]) {
        return false;
    }
    snprintf(id, idn, "%s", s_asked_id);
    snprintf(state, staten, "%s", s_state);
    *written = s_written;
    *total = s_total;
    return true;
}

void fake_plugins_reset(void)
{
    /* Back to an image whose application never registered. */
    cap_plugins_provide(NULL, NULL, NULL, NULL);
    cap_plugins_provide_install(NULL);
    s_n_held = 0;
    s_asked_id[0] = '\0';
    s_state[0] = '\0';
    s_written = s_total = 0;
    s_refuse_ask[0] = '\0';
    s_refuse_drop[0] = '\0';
    s_last_ask[0] = '\0';
    s_last_drop[0] = '\0';
    s_asks = s_drops = 0;
    s_refuse_install[0] = '\0';
    s_last_install[0] = '\0';
    s_installs = 0;
}

void fake_plugins_provide_defaults(void)
{
    cap_plugins_provide(p_list, p_ask, p_drop, p_asked);
    cap_plugins_provide_install(provided_install);
}

void fake_plugins_hold(const char *id, const char *version, uint32_t length)
{
    if (s_n_held >= HELD_MAX) {
        return;
    }
    snprintf(s_held[s_n_held].id, sizeof(s_held[s_n_held].id), "%s", id ? id : "");
    snprintf(s_held[s_n_held].version, sizeof(s_held[s_n_held].version),
             "%s", version ? version : "");
    s_held[s_n_held].length = length;
    s_n_held++;
}

/* Move whatever was asked for to another state, as the board would - the
 * answering push starting, finishing, or never coming. The word is the seam's
 * own vocabulary (panel/main/plug_request.c), passed through unchecked on
 * purpose: a test that wants to see what a screen does with a word it does not
 * know should be able to hand it one. */
void fake_plugins_request_state(const char *state, uint32_t written, uint32_t total)
{
    snprintf(s_state, sizeof(s_state), "%s", state ? state : "");
    s_written = written;
    s_total = total;
}

void fake_plugins_refuse_request(const char *why)
{
    snprintf(s_refuse_ask, sizeof(s_refuse_ask), "%s", why ? why : "refused");
}

void fake_plugins_refuse_remove(const char *why)
{
    snprintf(s_refuse_drop, sizeof(s_refuse_drop), "%s", why ? why : "refused");
}

const char *fake_plugins_last_request(void) { return s_last_ask; }
const char *fake_plugins_last_remove(void)  { return s_last_drop; }
int         fake_plugins_request_count(void) { return s_asks; }
int         fake_plugins_remove_count(void)  { return s_drops; }

void fake_plugins_refuse_install(const char *why)
{
    snprintf(s_refuse_install, sizeof(s_refuse_install), "%s", why ? why : "refused");
}

const char *fake_plugins_last_install(void)  { return s_last_install; }
int         fake_plugins_install_count(void) { return s_installs; }
