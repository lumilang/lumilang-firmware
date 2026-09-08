#pragma once
/* @req PLG-44
 *
 * A boot-time debug self-test, not a production entry point: mounts
 * PluginFS against the real backend (pluginfs_esp.h) and the real
 * `storage` partition, exercises install/read/verify, checks the
 * out-of-bounds falsifier directly against the backend, then leaves a
 * deliberately torn (never-finalized) write session on real flash and
 * reboots (esp_restart()) to prove the next real pluginfs_mount() reclaims
 * it - genuinely partially-written NOR bytes across a real reboot, not the
 * host mock's software fail-switch. See
 * ~/research/pluginfs-esp-partition-backend.md.
 *
 * Compiles to an empty stub in every build that does not define both
 * ESP_PLATFORM and PLUGINFS_ESP_SELFTEST (i.e. every build except the one
 * this repo's tools use to run it) - the same one-call-site-not-an-#ifdef
 * shape panel_ota_mqtt.c uses.
 */

void pluginfs_esp_selftest_run(void);
