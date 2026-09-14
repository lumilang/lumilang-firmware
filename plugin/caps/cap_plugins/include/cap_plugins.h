#pragma once
/*
 * Capability `plugins` - what this board actually holds, asking for one, and
 * dropping one.
 *
 * `store` (cap_store.h) is the other half of the same subject and they are not
 * the same question. That capability is about *sets*: which composed image
 * this panel follows, changed by writing one URL for OTA-3's watch to find.
 * This one is about the individual plugin modules a board can hold beside its
 * composed image - received over the broker into PluginFS (PLG-46), loaded
 * (PLG-50), enumerated (PLG-49) and removed (PLG-48). A screen that showed one
 * and called it the other would be telling somebody a comfortable thing it
 * does not know, which is why both exist.
 *
 * Three things a plugin can do here, and exactly one of them is a round trip:
 *
 *   list    what persistent storage holds right now, whatever this image was
 *           built with. Local, immediate.
 *   drop    take one off. Local, immediate - it is `pluginfs_remove()` under
 *           the same lock the broker's own remove verb takes, not a message
 *           the board sends to itself.
 *   ask     publish "please push me this" on disp/<id>/up/plug/request, and
 *           watch. This one is not local and does not complete on its own:
 *           the answer is an ordinary dn/plug/ push, which a person or a tool
 *           watching that topic sends. There is no service in this project
 *           that watches up/ and answers, and this capability does not pretend
 *           there is - cap_plugins_status() reports `waiting` for as long as
 *           that is true and `unanswered` when the wait runs out, rather than
 *           a progress bar for a transfer nobody started.
 *
 * @req PLG-77
 *
 * The application supplies the implementation at boot, the same direction and
 * for the same linking reason cap_store.h explains: a component cannot reach
 * into `main`. A plugin never sees the difference, and an image composed with
 * this capability but no provider behind it answers empty rather than
 * crashing - cap_plugins_available() is how a screen asks which it is before
 * offering a control that could not work.
 */
/* @req PLG-46 */
/* @req PLG-48 */
/* @req PLG-49 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/* PLUGINFS_PLUGIN_ID_LEN / PLUGINFS_VERSION_LEN / PLUGINFS_MAX_ENTRIES as a
 * plugin sees them. Restated rather than included: pluginfs.h is a panel
 * component and a plugin reaches no core header (plugin/test/test_boundaries.py).
 *
 * Nothing checks the three against their originals, and nothing can: the one
 * file that sees both vocabularies (panel_plug_req.c) must not include this
 * header, because it ships with the capability and is absent from an image
 * composed without it. What makes that survivable rather than a silent
 * truncation waiting to happen is the shape of the seam below - every buffer
 * crosses it with its own length beside it, so a smaller value here shortens
 * what a plugin is shown and can never overrun what the provider writes into.
 * PLUGINFS_PLUGIN_ID_LEN growing would be the drift to notice, and the thing
 * that notices it is a plugin id displayed with its tail missing. */
#define CAP_PLUGINS_ID_LEN      16u
#define CAP_PLUGINS_VERSION_LEN 16u
#define CAP_PLUGINS_MAX          8u

/* --- what a plugin calls ------------------------------------------------ */

/* Whether this image has a provider behind this capability at all. False on a
 * build whose panel carries no plugin-push receiver (PANEL_MQTT_PLUG unset),
 * which is every build but a bench one - so a screen can leave the whole
 * subject out rather than draw controls that would all refuse. */
bool cap_plugins_available(void);

typedef struct {
    char     id[CAP_PLUGINS_ID_LEN];
    char     version[CAP_PLUGINS_VERSION_LEN];
    uint32_t length;            /* bytes on persistent storage */
} cap_plugins_entry_t;

/* Copies what persistent storage holds into `out` (room for `max`) and returns
 * how many entries the board has - which may exceed `max`, the same contract
 * panel_plug_mqtt_list() and snprintf() use, so a caller sized to
 * CAP_PLUGINS_MAX can never silently see a partial answer.
 *
 * This is every id on storage, including ones this image also links. A caller
 * that wants "on storage and NOT in this image's own set" - PLG-49's question,
 * and the one a plugin manager's list is really asking - filters against
 * plug_find() itself; this capability does not, because the two facts are
 * genuinely different and a screen needs both. */
size_t cap_plugins_installed(cap_plugins_entry_t *out, size_t max);

typedef enum {
    CAP_PLUGINS_NONE = 0,       /* nothing asked for */
    CAP_PLUGINS_WAITING,        /* published; nobody has answered yet */
    CAP_PLUGINS_ARRIVING,       /* somebody answered; bytes are streaming in */
    CAP_PLUGINS_INSTALLED,      /* it is on storage */
    CAP_PLUGINS_UNANSWERED,     /* the wait ran out; nothing is retrying */
} cap_plugins_req_t;

typedef struct {
    cap_plugins_req_t state;
    char              id[CAP_PLUGINS_ID_LEN];
    /* Only meaningful in ARRIVING, and then they are the receiver's own
     * counters rather than anybody's estimate: how many bytes of the module
     * are on flash, and how many the push declared. Zero in every other
     * state - there is nothing to measure while a request is merely waiting,
     * and a caller that drew a bar from them anyway would be inventing the
     * one number this whole path refuses to invent. */
    uint32_t          written;
    uint32_t          total;
} cap_plugins_status_t;

/* Ask for `id` to be pushed to this board. Publishes one JSON object on
 * disp/<id>/up/plug/request naming what is wanted, what version of it this
 * board already has, which composed set it is running and its chip - enough
 * for whoever is watching to choose a module without asking back.
 *
 * Returns ESP_OK when the ask went out, or an error with a sentence in `why`:
 * no provider in this image, no broker session to publish on, a request
 * already outstanding, or an id this board could not ask for. Refused is not
 * "will be retried": nothing here retries, ever. */
esp_err_t cap_plugins_request(const char *id, char *why, size_t whyn);

/* Where the outstanding request has got to. Safe on an image with no provider
 * (answers NONE). A terminal state (INSTALLED, UNANSWERED) stays readable
 * until the next cap_plugins_request() replaces it, so a screen that redraws
 * twice shows the same answer twice. */
void cap_plugins_status(cap_plugins_status_t *out);

/* Take `id` off this board's persistent storage. Local and immediate - the
 * same removal PLG-48's dn/plug/remove verb performs, through the same code
 * and the same lock, not a message this board publishes to itself.
 *
 * Refused, with a sentence in `why`, when there is no provider, when a push is
 * in flight (finish or abort it first - PluginFS has one writer), or when no
 * such id is on storage. Unlike the broker's verb it does not ask whether this
 * board is an approved deployment target: approval answers "will this board
 * take instructions from the broker", and a finger on the panel is not the
 * broker. What can be removed this way is in any case only what an approved
 * push once put there. */
esp_err_t cap_plugins_remove(const char *id, char *why, size_t whyn);

/* --- what the application calls, once, at boot -------------------------- */

/* Hand this capability the board's plugin storage. Four function pointers and
 * not a struct, for the reason cap_store_provide() states: the application
 * declares this prototype `weak` and skips the call in an image composed
 * without the capability, which it cannot do if it must name a type that is
 * not there. That is also why nothing below passes a cap_plugins_entry_t or a
 * cap_plugins_req_t across - the seam is char buffers and scalars only, and
 * the state crosses as one lower-case word ("waiting", "arriving",
 * "installed", "unanswered") that this component maps back to its own enum. A
 * word cannot quietly come to mean a different enumerator the way a bare int
 * shared by two components that cannot include each other's headers can.
 *
 *   list    every entry of persistent storage, in one crossing, into three
 *           caller-owned parallel arrays - `ids` and `versions` written at the
 *           strides the caller also passes, so neither side has to agree with
 *           the other about a layout. One call and not one per entry: the
 *           provider holds a lock a flash write also holds, and asking it
 *           eight times is eight chances to block the caller behind one.
 *   ask     publish the request; NULL from it means it went out, otherwise the
 *           sentence saying why not.
 *   drop    remove the id; same NULL/sentence contract.
 *   asked   the outstanding request, if any: its id, its state as a word, and
 *           the receiver's byte counters. False when nothing is outstanding.
 */
void cap_plugins_provide(
    size_t (*list)(char *ids, size_t idn, char *versions, size_t vern,
                   uint32_t *lengths, size_t max),
    const char *(*ask)(const char *id),
    const char *(*drop)(const char *id),
    bool (*asked)(char *id, size_t idn, char *state, size_t staten,
                  uint32_t *written, uint32_t *total));
