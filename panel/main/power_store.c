/* @req PWR-3 */
#include "power_store.h"

#include <stdio.h>
#include <string.h>

#include "screen_confirm.h"

#define SPACE "power"
#define KEY "cfg"

void power_store_load(power_config_t *config)
{
    char json[POWER_CONFIG_JSON_MAX];
    power_config_defaults(config);
    if (!panel_nvs_text_get(SPACE, KEY, json, sizeof json)) return;
    power_config_t stored = *config;
    if (power_config_parse(&stored, json, strlen(json)) != POWER_CONFIG_MALFORMED) *config = stored;
}

bool power_store_save(const power_config_t *config)
{
    char json[POWER_CONFIG_JSON_MAX];
    if (!power_config_json(config, true, json, sizeof json)) return false;
    panel_nvs_text_set(SPACE, KEY, json);
    return true;
}

bool power_store_set_local(power_key_t key, uint32_t value)
{
    power_config_t config;
    power_store_load(&config);
    return power_config_set_local(&config, key, value) && power_store_save(&config);
}

bool power_store_accept(const char *json, size_t length)
{
    power_config_t config;
    power_store_load(&config);
    power_config_result_t result = power_config_parse(&config, json, length);
    if (result == POWER_CONFIG_APPLIED) return power_store_save(&config);
    return result == POWER_CONFIG_STALE;
}

/* The reply is built in place: the config's text goes straight after the prefix. */
static void say_config(const char *result, const power_config_t *config, char *out, size_t size)
{
    int used = snprintf(out, size, "@@POWER {\"result\":\"%s\",\"config\":", result);
    if (used < 0 || (size_t) used >= size || !power_config_json(config, false, out + used, size - (size_t) used)) {
        snprintf(out, size, "@@ERR POWER the reply does not fit\n");
        return;
    }
    size_t length = strlen(out);
    if (length + 3 > size) {
        snprintf(out, size, "@@ERR POWER the reply does not fit\n");
        return;
    }
    memcpy(out + length, "}\n", 3);
}

void power_store_verb(const char *arguments, char *out, size_t size)
{
    while (*arguments == ' ') arguments++;
    power_config_t config;
    power_store_load(&config);
    if (!*arguments) return say_config("current", &config, out, size);
    switch (power_config_parse(&config, arguments, strlen(arguments))) {
    case POWER_CONFIG_APPLIED:
        if (power_store_save(&config)) say_config("stored, applies at the next wake", &config, out, size);
        else snprintf(out, size, "@@ERR POWER the config does not fit its storage\n");
        break;
    case POWER_CONFIG_STALE: say_config("unchanged", &config, out, size); break;
    case POWER_CONFIG_DROPPED: snprintf(out, size, "@@ERR POWER a key names an older stamp than the one held\n"); break;
    case POWER_CONFIG_MALFORMED: snprintf(out, size, "@@ERR POWER takes nothing or a JSON object\n"); break;
    }
}
