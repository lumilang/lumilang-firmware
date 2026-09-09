#pragma once
/* @req PLG-44
 *
 * A PSA-backed pluginfs_digest_ops_t (pluginfs.h) for a caller against real
 * flash. pluginfs_esp_selftest.c and panel_plug_mqtt.c (PLG-46) both need
 * exactly this; it lives once, here, rather than twice - copycheck (CI-10)
 * is the concrete enforcement, the underlying reason is the one CLAUDE.md
 * already gives for any duplicate. See the .c file for why the state buffer
 * stores a heap pointer rather than a psa_hash_operation_t in place.
 */
#include "pluginfs.h"

const pluginfs_digest_ops_t *pluginfs_esp_psa_digest_ops(void);
