#pragma once
/*
 * @req PLG-77
 *
 * One outstanding "please push me this plugin", as portable logic.
 *
 * PLG-46's receiver and everything built on it (PLG-47/48/49/50) is
 * external-initiated: a board takes a push, it never asks for one. This is the
 * asking half, and it is deliberately a decision rather than a mechanism -
 * there is no socket, no broker and no clock in this file. The caller supplies
 * `now_us`, supplies what it knows about the board, and publishes the line this
 * file formats. panel_plug_req.c is that caller on a real panel;
 * panel/test/test_plug_request.c is that caller on a host `cc`, which is the
 * point of the split (the same split plug_requires.c made for PLG-47's
 * dependency decision).
 *
 * What completes the loop is not in this file and is not in this image: the
 * request goes out on disp/<id>/up/plug/request and a person or a tool
 * watching that topic answers with an ordinary dn/plug/ push. That is the
 * honest shape of this system today - there is no service that watches up/ and
 * pushes back, and a half-built auto-responder here would be a device
 * reporting a loop that does not close. requirements/PLG-77.md carries the
 * transport decision and why the HTTPS-direct alternative was not taken.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* PLUGINFS_PLUGIN_ID_LEN restated rather than included: this file is compiled
 * by a host `cc` with no ESP-IDF and no panel component on its include path,
 * and pluginfs.h drags in a block-device interface a request has no use for.
 * panel_plug_req.c is where the two meet, and it carries the _Static_assert
 * that keeps them equal. */
#define PLUG_REQUEST_ID_LEN 16u
/* PLUGINFS_VERSION_LEN, restated and asserted the same way. */
#define PLUG_REQUEST_VERSION_LEN 16u

/* How long a request waits before it is called unanswered, and why this
 * number.
 *
 * 120 s is two of PANEL_MQTT_STALE_US (panel_ota_mqtt.h) - the 60 s
 * panel_plug_mqtt.c itself waits before declaring a push that went quiet dead,
 * which is also panel_ota.c's manifest-watch period and the interval a
 * composed transport publishes this board's health on. 60 s is this fleet's
 * one observation cadence, so it is the unit a wait should be counted in
 * rather than a number picked to feel patient.
 *
 * Doubled, because the two waits are not waiting for the same kind of thing: a
 * stale push is a machine that stopped sending mid-transfer, and one missed
 * interval already proves it. A request waits for a *person* to notice a topic
 * and act, and giving them one look at the fleet before calling it unanswered
 * would report a failure that has not happened. Nothing retries on its own
 * afterwards - a board that re-asked every two minutes would be a board
 * publishing into an empty room forever. */
#define PLUG_REQUEST_WAIT_US (120 * 1000000LL)

typedef enum {
    PLUG_REQUEST_NONE = 0,      /* nothing asked for */
    PLUG_REQUEST_WAITING,       /* published, and nothing has happened yet */
    PLUG_REQUEST_ARRIVING,      /* somebody answered; the bytes are streaming */
    PLUG_REQUEST_INSTALLED,     /* the id is on storage, and not as it was when asked */
    PLUG_REQUEST_UNANSWERED,    /* the wait ran out */
} plug_request_state_t;

/* The state as one lower-case word. This is what crosses the capability seam
 * to a plugin (cap_plugins.c maps it back to its own enum): a string cannot
 * silently come to mean something else the way a bare int shared between two
 * components that cannot include each other's headers can, and an unrecognised
 * one maps to "none" rather than to whichever enumerator happens to sit at
 * that value. The same idiom plug_state_name()/plug_origin() already use. */
const char *plug_request_state_name(plug_request_state_t s);

/* Is this a plugin id a device may write down at all: non-empty, short enough
 * for PluginFS to store, and made only of [A-Za-z0-9._-]?
 *
 * Exported rather than kept private to plug_request_open() because the same
 * question is asked in the other direction: panel_plug_mqtt.c's own begin
 * header decides whether to *store* an id somebody pushed, and since @req
 * PLG-78 that id is rendered into a LumiLang document and into a plugin's state
 * JSON with a bare %s. One rule, one implementation, both directions - rather
 * than a whitelist here and a length check there, which is what the tree had
 * and is how a `"` in a begin header could make a whole screen unparseable. */
bool plug_request_id_ok(const char *id);

typedef struct {
    char     id[PLUG_REQUEST_ID_LEN];
    int64_t  asked_us;
    bool     open;
    bool     held;       /* storage already had `id` when it was asked for */
    char     had_version[PLUG_REQUEST_VERSION_LEN];
    uint32_t had_length;
} plug_request_t;

/* What the board knows at the moment a state is asked for. Supplied by the
 * caller because every field is somebody else's fact: `installed` is PluginFS's
 * manifest (PLG-49), `arriving`/`arriving_id`/`written`/`total` are the
 * receiver's own open write session. Nothing here is estimated - a caller that
 * cannot answer a field passes false/0 and the state degrades to WAITING,
 * which is true, rather than to a progress figure nobody measured. */
typedef struct {
    bool        installed;
    char        version[PLUG_REQUEST_VERSION_LEN];  /* the stored entry's, when installed */
    uint32_t    length;
    bool        arriving;
    const char *arriving_id;
} plug_request_world_t;

/* Format the request itself: one JSON object, the whole payload of one publish
 * on disp/<id>/up/plug/request. Returns what snprintf() would - so a caller
 * checks it against `n` the usual way.
 *
 * Every field is here because a watcher would otherwise have to ask a second
 * time to get it: `id` is what is wanted, `have` the version of that id this
 * board already carries (empty when it carries none, which is the difference
 * between "update me" and "install this"), `set` the composed image it is
 * running and `target` its chip - together, enough to choose which module to
 * push back without a round trip. */
size_t plug_request_line(char *out, size_t n, const char *id, const char *have,
                         const char *set, const char *target);

/* Open a request for `id`. Returns NULL on success, or the sentence to show
 * and publish on refusal, leaving `*r` untouched.
 *
 * `id` is refused unless it is non-empty, short enough for PluginFS to store,
 * and made only of [A-Za-z0-9._-]. The charset is not fussiness: this id is
 * interpolated into the JSON above with a bare %s, and the ids that reach here
 * come from a catalogue or from a screen rather than from this image's own
 * table. Refusing the bytes that could end the string is cheaper, and harder
 * to get wrong later, than escaping them here and hoping the next caller does
 * too.
 *
 * A request already open and still live (WAITING or ARRIVING) refuses a second
 * one: the receiver has exactly one write session, so two outstanding asks
 * could only ever be answered one at a time anyway, and a queue here would be
 * a queue nothing drains. The refusal says what actually ends the wait rather
 * than offering a way out that does not exist - see below. A request that has
 * finished (INSTALLED) or run out (UNANSWERED) is replaced without complaint. */
const char *plug_request_open(plug_request_t *r, const plug_request_world_t *w,
                              const char *id, int64_t now_us);

/* Record what storage holds for the request just opened (`w` answered for
 * r->id), so a push replacing it reads as installed and the copy already there
 * does not. Same version and length count as unchanged: a re-push of identical
 * bytes is not told apart from no push. */
void plug_request_baseline(plug_request_t *r, const plug_request_world_t *w);

/* Where the open request has got to. Pure: it reads `*r` and `*w` and changes
 * neither, so a screen may ask on every redraw and a terminal state stays
 * readable until something opens or clears a request - a state that erased
 * itself on being read would show "installed" to whichever redraw happened to
 * land first and nothing to the rest. */
plug_request_state_t plug_request_state(const plug_request_t *r,
                                        const plug_request_world_t *w,
                                        int64_t now_us);

/* Forget the request. */
void plug_request_clear(plug_request_t *r);
