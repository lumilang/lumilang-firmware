#pragma once
/*
 * The power config kept in NVS, and the POWER verb that reads and changes it. Pure over the panel_nvs_* calls, so
 * panel/test/test_power_store.c runs it on a host. A change applies at the next wake.
 * @req PWR-3
 */
#include <stdbool.h>
#include <stddef.h>

#include "power_config.h"

#define POWER_VERB_REPLY_MAX (POWER_CONFIG_JSON_MAX + 64)

/* Defaults, then what NVS holds; a stored text that does not parse leaves the defaults. */
void power_store_load(power_config_t *config);
/* False when the config does not fit its text; nothing is written then. */
bool power_store_save(const power_config_t *config);
/* A change made at the panel: stamped `p`, stored, and the clock and revision follow. False when the key is not a single value
 * or the config does not fit its storage. */
bool power_store_set_local(power_key_t key, uint32_t value);
/* The retained dn/config/power text: parsed, admitted by its stamps and stored. True when it was applied or already held. */
bool power_store_accept(const char *json, size_t length);
/* `POWER` shows the stored config; `POWER <json>` applies a dn/config/power message to it and stores the result.
 * Writes the console reply, `@@POWER ...` or `@@ERR POWER ...`, newline ended. */
void power_store_verb(const char *arguments, char *out, size_t size);
