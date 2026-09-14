#pragma once
/*
 * @req PLG-46
 *
 * A plugin module arriving over the debug broker, into PluginFS.
 *
 * panel_ota_mqtt.c's shape, applied to one plugin's bytes instead of a whole
 * firmware image: disp/<id>/dn/plug/{begin,data,end}, chunked, offset-
 * checked (panel_ota_mqtt_hex32()'s header decode and the same four-byte
 * offset prefix, reused rather than reinvented), gated behind its own build
 * flag (PANEL_MQTT_PLUG) and the same per-board NVS approval
 * panel_ota_mqtt.c already reads (panel_ota_mqtt_approval()) - a board that
 * accepts unsigned firmware over this broker is the same board that accepts
 * an unsigned plugin module over it, and a second enrollment step for the
 * same trust decision buys nothing. Where an image goes to the OTA update
 * partition, a plugin module goes to PluginFS's real esp_partition_*
 * backend instead (PLG-44) - contiguous, addressable bytes, not a
 * whole-file object.
 *
 * This is the receiver only, and PLG-46's own accepted-when stops at bytes
 * verified and on flash. It does not load what it writes: no call here
 * reaches cap_wasm or wasm_host_module(). What it does on success is
 * PLG-41's own seam - plug_mark_pushed() when the pushed id is already part
 * of this image's linked set, and panel_ota_hold(true) to keep the OTA
 * watch from replacing a board that is now running pushed bytes - because
 * that is the fact PLG-41 asked a real receiver to establish, not because
 * this file knows how a plugin gets loaded. A future loader reaches what
 * this file wrote through pluginfs_find()/pluginfs_read() (or a real
 * esp_partition_mmap(), once one exists) and, for an id in the linked set,
 * plug_find(); none of those signatures changed to build this.
 *
 * @req PLG-47 closes the gap this file's own note used to name explicitly:
 * "this receiver writes bytes into PluginFS with no dependency check of any
 * kind". A begin header may now carry "requires" (plugin ids that must
 * already be present - in this image's linked set, already installed on
 * this device, or part of the very same push) and "set" (sibling members
 * resolving one of those requires must install alongside this one) -
 * refused, or admitted as one atomic unit via
 * pluginfs_write_begin_set()/pluginfs_write_resume(), before a single
 * `data` byte of any member is accepted. See panel_plug_mqtt.c's do_begin()
 * for the exact checks and pluginfs.h for what the allocator-side calls
 * guarantee.
 *
 * A sibling reserved by a "set" but not yet streamed relies on PluginFS's
 * own boot-time reclaim scan if its own begin never arrives - it is an
 * ordinary dirty entry, not tracked by this file's stale-session timeout
 * (PANEL_MQTT_STALE_US), because no session is open for it until its own
 * begin starts one. A device that reboots with one stranded reclaims it
 * exactly like any other interrupted write; one that stays up with a
 * never-followed-up reservation keeps that space held until it does. Worth
 * knowing, not a defect this file fixes - the resolution side deciding
 * *what* set to push already has to publish every member's begin promptly,
 * the same way a normal single-file push does.
 *
 * @req PLG-48 adds a fourth verb beside begin/data/end, on the same
 * disp/<id>/dn/plug/ subtree rather than through the control channel
 * (dn/ctrl, issue #437's own reachable-everywhere path): dn/ctrl is fed by
 * whichever composed transport plugin carries it, which is not necessarily
 * this file's own task, and PluginFS's `pluginfs_t` here has no lock - a
 * second task calling into it while a push is mid-write would race on
 * `fs->entries`/`fs->occ`. Every dn/plug/ verb, remove included, arrives
 * through the same panel_mqtt_log.c callback begin/data/end already do, so
 * the four verbs need no synchronization against each other.
 *
 * @req PLG-49's cross-task case is real, though: PLUGLIST (ctrl_channel.c,
 * reachable over dn/ctrl on a different task) needs to read this file's
 * manifest to show what is on persistent storage beyond this image's own
 * composed set. panel_plug_mqtt_list() below is that seam, and a lock only
 * the reader takes serializes nothing against the writer on the other task
 * - panel_plug_mqtt_data() takes the same lock around every dn/plug/
 * dispatch that touches `fs`, so this file has exactly one lock and both
 * sides of the one real cross-task race take it.
 *
 * @req PLG-50 is the loader this file's own comment used to say did not
 * exist: on a successful end for an id `plug_find()` resolves to a plugin
 * whose `plug_api_t.reload` is non-NULL (plug.h), do_end() reads the bytes
 * back out of PluginFS and hands them to that callback. This file still
 * never calls a plugin-specific function or names a plugin id in code; it
 * only ever calls through the generic seam plug.h already publishes.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pluginfs.h"

/* How the receiver answers. One line of text, already formatted, to be
 * published on this device's disp/<id>/up/plug. */
typedef void (*panel_plug_mqtt_say_t)(void *ctx, const char *line);

/* Whether this image carries the plugin-push receiver at all. False on
 * every build that did not ask for it, which is every build but a bench
 * one. */
bool panel_plug_mqtt_available(void);

/* The topic filter to subscribe, or "" when the path is not compiled in.
 * Valid only after panel_plug_mqtt_bind(). One filter, disp/<id>/dn/plug/+,
 * the same shape panel_ota_mqtt_filter() already uses for its own subtree. */
const char *panel_plug_mqtt_filter(void);

/* Name the device, say how to answer, and mount PluginFS against the real
 * `storage` partition if this target has one - formatting it on a first
 * boot with no valid table (pluginfs_mount() itself refuses to do that
 * silently; this is the one caller-side policy decision that answers it).
 * A target with no such partition still subscribes and still answers -
 * every begin is refused, and says why, rather than the receiver crashing
 * or staying silent. True of every espsim QEMU boot before LAB-15 (issue
 * #412); QEMU has had a real `storage` partition of its own since. Safe to
 * call more than once; the second call is ignored. */
void panel_plug_mqtt_bind(const char *device_id, panel_plug_mqtt_say_t say, void *ctx);

/* One MQTT_EVENT_DATA, fragments and all - see panel_ota_mqtt_data()'s own
 * comment for the fragmentation contract this mirrors exactly. Returns true
 * when the event belonged to this receiver. */
bool panel_plug_mqtt_data(const char *topic, int topic_len,
                          const char *data, int data_len,
                          int offset, int total);

/* Throw away a transfer in flight. Called when the broker session drops: a
 * PluginFS write session left open holds fs->busy (and the update it was
 * writing dirty) until the next reboot's reclaim scan otherwise. */
void panel_plug_mqtt_reset(const char *why);

/* One PluginFS entry, copied out rather than pointed to - see
 * panel_plug_mqtt_list()'s own comment on why a copy, not a pointer, is
 * what crosses the task boundary this call exists for. @req PLG-49 */
typedef struct {
    char     id[PLUGINFS_PLUGIN_ID_LEN];
    char     version[PLUGINFS_VERSION_LEN];
    uint32_t length;
} panel_plug_mqtt_entry_t;

/* PLUGINFS_MAX_ENTRIES restated: a caller sizing an array for
 * panel_plug_mqtt_list() has no other reason to include pluginfs.h at all,
 * and every existing entry point of this file already takes that
 * dependency on its behalf. @req PLG-49 */
#define PANEL_PLUG_MQTT_LIST_MAX PLUGINFS_MAX_ENTRIES

/* Copies every occupied PluginFS entry into `out` (room for `max`) and
 * returns how many entries this board actually has - which may exceed
 * `max`, the same "compare the return against what you gave it" contract
 * `snprintf()` uses, so a caller sized to PANEL_PLUG_MQTT_LIST_MAX can never
 * see a partial answer silently. Zero on a board with no persistent plugin
 * storage mounted. The one call in this file a task other than the MQTT
 * client's own makes - see this header's own note on the lock that makes
 * that, and every dn/plug/ verb it can race, safe together. @req PLG-49 */
size_t panel_plug_mqtt_list(panel_plug_mqtt_entry_t *out, size_t max);

/* One entry by id, without copying the other seven. `out` may be NULL when the
 * question is only whether this board holds the id at all.
 *
 * Beside panel_plug_mqtt_list() rather than left to its callers, because
 * PluginFS already answers this directly (pluginfs_find()) and every caller
 * that open-coded it - the version a request reports as `have`, the "is it
 * installed yet" a request's own state turns on - was paying eight entries and
 * a 288-byte copy to read one. @req PLG-77 */
bool panel_plug_mqtt_find(const char *id, panel_plug_mqtt_entry_t *out);

/* Whether a push is streaming right now, and if so which id and how far it
 * has got: `written` of `total` bytes, both straight off the open PluginFS
 * write session. False, and the outputs untouched, when nothing is in flight.
 *
 * The only interim progress this receiver has, and therefore the only interim
 * progress anything above it may show. There is no per-chunk callback, no
 * estimate and no rate here, because there is none in the protocol: a `data`
 * message carries an offset and bytes, and what this call reports is where
 * those bytes got to. A screen that drew a bar from anything else would be
 * drawing a measurement nobody took. Takes the same lock
 * panel_plug_mqtt_list() does, for the same cross-task reason. @req PLG-77 */
bool panel_plug_mqtt_arriving(char *id, size_t idn, uint32_t *written,
                              uint32_t *total);

/* Remove `id` from persistent storage, asked for on the board itself rather
 * than over the broker - the panel's own screen calling PLG-48's removal
 * directly instead of publishing a dn/plug/remove to itself, which is a board
 * talking to a broker it may not even be connected to in order to reach a
 * function it is already linked against.
 *
 * Same code, same lock and the same reload(NULL, 0) handback as the verb.
 * One gate differs, deliberately: this does not ask whether the board is an
 * approved deployment target. That approval answers "will this board take
 * instructions from the broker" (panel_ota_mqtt.h), and a finger on the glass
 * is not the broker - while what it can reach is in any case only what an
 * approved push once put there. True when the id is gone; on false, `why`
 * carries the sentence to show. @req PLG-77 @req PLG-48 */
bool panel_plug_mqtt_remove(const char *id, char *why, size_t whyn);
