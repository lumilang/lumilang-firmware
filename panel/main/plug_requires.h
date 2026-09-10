#pragma once
/* @req PLG-47
 *
 * The pure decision behind an install's "requires" check: given a plugin
 * id a `begin` header names as a dependency, is it satisfied? Deliberately
 * its own file, separate from panel_plug_mqtt.c's MQTT wire glue (JSON
 * parsing, the real per-board broker approval gate, the real
 * esp_partition-backed PluginFS mount) and carrying no ESP_PLATFORM guard
 * of its own, so a host-tier test can call it directly - the same reason
 * pluginfs.c's own allocator is tested against a mock block device
 * (panel/test/pluginfs_mock.c) rather than only through a simulated wire
 * session. Coordinator guidance, 2026-09-10: the plugin manager's
 * higher-level logic (this decision, and PluginFS's own admission/defrag
 * logic it calls into) must stay testable on host/QEMU/Android, not just
 * glass - only the real MQTT wire protocol and real esp_partition I/O are
 * inherently glass-only.
 *
 * This file knows about pluginfs_t (a real mount or panel/test/'s mock -
 * pluginfs.h is already portable) but nothing about plug.h's g_plug_set:
 * "present in the running image's linked set" is asked through
 * `plug_requires_in_image_fn`, an injected predicate, rather than a direct
 * plug_find() call - so a host test can supply a small fake image set
 * without composing a real one, and panel_plug_mqtt.c (the one real
 * caller) wires plug_find() != NULL in as that predicate.
 */
#include <stdbool.h>

#include "pluginfs.h"

typedef bool (*plug_requires_in_image_fn)(const char *plugin_id);

/* Whether `dep` is satisfied: named as `primary_id` itself, named as one of
 * `set_ids[0..n_set)` (siblings being installed alongside `primary_id` in
 * this same push), reported present by `in_image()` (this image's own
 * linked set), or already installed (occupied, not merely reserved) in
 * `fs`. `fs` may be NULL (checked before a target has PluginFS mounted at
 * all - see panel_plug_mqtt.c's lumis_ready) and is then simply never the
 * reason something is satisfied. */
bool plug_requires_satisfied(const pluginfs_t *fs, plug_requires_in_image_fn in_image,
                              const char *dep, const char *primary_id,
                              const char set_ids[][PLUGINFS_PLUGIN_ID_LEN], int n_set);

/* Checks every entry in `reqs[0..n_req)` via plug_requires_satisfied(), in
 * order, and returns the index of the first unsatisfied one (0..n_req-1),
 * or -1 if every entry is satisfied - including the trivial n_req==0 case,
 * which a begin with no "requires" field always is. The caller is expected
 * to refuse on a non-negative return and name reqs[index] as why. */
int plug_requires_first_unsatisfied(const pluginfs_t *fs, plug_requires_in_image_fn in_image,
                                     const char reqs[][PLUGINFS_PLUGIN_ID_LEN], int n_req,
                                     const char *primary_id,
                                     const char set_ids[][PLUGINFS_PLUGIN_ID_LEN], int n_set);
