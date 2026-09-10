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
 */
#include <stdbool.h>
#include <stddef.h>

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
