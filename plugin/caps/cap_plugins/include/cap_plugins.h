#pragma once
/*
 * Capability `plugins` - the plugin modules this board's storage holds (not the composed set: that is `store`).
 * list and drop exist wherever storage does; install fetches a store app over HTTPS (PLG-107) and blocks;
 * ask publishes "push me this" and only exists beside a broker receiver (cap_plugins_available()). With no
 * provider every accessor answers empty or refuses with a sentence. @req PLG-77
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

/* Whether `ask` has a provider behind it. False on a build whose panel carries
 * no plugin-push receiver (PANEL_MQTT_PLUG unset), which is every build but a
 * bench one - so a screen can leave the asking out rather than draw controls
 * that would all refuse. list, drop and install are not behind this. */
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

/* Fetch the one file at `url` over HTTPS, check `bytes` and `sha256` (64 hex), write it to storage.
 * Blocks: call it from a plug_job(). `version` and `caps` (comma-separated capability names) may be NULL.
 * ESP_OK, or a sentence in `why`: nothing is left on storage after a refusal. @req PLG-107 */
esp_err_t cap_plugins_install(const char *id, const char *kind, const char *url, uint32_t bytes,
                              const char *sha256, const char *version, const char *caps,
                              char *why, size_t why_size);

/* Store a local upload as `id` (PLG-186): `kind` "document" or "python", `bytes` long, pulled from `pull` (bytes
 * read into `out`, 0 at the end, below 0 failed), under the installer's checks and session; no sha256 to match.
 * Blocks; any task. ESP_OK, or a sentence in `why`: nothing is left on storage after a refusal. */
typedef int (*cap_plugins_pull_t)(void *context, void *out, size_t room);
esp_err_t cap_plugins_put(const char *id, const char *kind, uint32_t bytes, cap_plugins_pull_t pull, void *context,
                          char *why, size_t why_size);
/* `id`'s stored bytes from `at` on into `out`, at most `room`; how many, 0 at the end, -1 when absent or busy. Any task. */
long cap_plugins_read(const char *id, uint32_t at, void *out, size_t room);
/* Moves with every change of what is stored, whoever makes it: pieces read while it stood still are of one moment. Any task. */
uint32_t cap_plugins_stamp(void);

/* --- what the application calls, once, at boot -------------------------- */

/* Whether install could succeed here for an app needing `caps` (comma-separated capability names, NULL for none):
 * an installer is registered and this panel announces every name. False on an image that runs no installable app. */
bool cap_plugins_can_install(const char *caps);

/* The board's installer, apart from cap_plugins_provide() so its other provider (Android) needs no change.
 * `can_install` answers cap_plugins_can_install(). */
void cap_plugins_provide_install(
    bool (*install)(const char *id, const char *kind, const char *url, uint32_t bytes, const char *sha256,
                    const char *version, const char *caps, char *why, size_t why_size),
    bool (*can_install)(const char *caps));

/* Hand this capability the board's plugin storage: pointers and scalars only (the application declares this weak).
 *   list   every entry in one crossing, into three caller-owned parallel arrays with their strides.
 *   ask    publish the request; NULL on success, else the sentence why not. The pointer is NULL without a receiver.
 *   drop   remove the id; same contract.
 *   asked  the outstanding request or install: id, state word, byte counters; false when none. */
void cap_plugins_provide(
    size_t (*list)(char *ids, size_t idn, char *versions, size_t vern,
                   uint32_t *lengths, size_t max),
    const char *(*ask)(const char *id),
    const char *(*drop)(const char *id),
    bool (*asked)(char *id, size_t idn, char *state, size_t staten,
                  uint32_t *written, uint32_t *total));

/* The board's local writer, reader and stamp for cap_plugins_put(), cap_plugins_read() and cap_plugins_stamp(). */
void cap_plugins_provide_local(
    bool (*put)(const char *id, const char *kind, uint32_t bytes, cap_plugins_pull_t pull, void *context,
                char *why, size_t why_size),
    long (*read)(const char *id, uint32_t at, void *out, size_t room), uint32_t (*stamp)(void));
