#pragma once
/* @req HW-73. panel_config.c's NVS calls (screen_confirm.h) as one flat table of "space/key", for a host test. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NVS_ENTRIES 64
static struct { char key[40]; char text[2048]; long number; bool is_text, used; } s_nvs[NVS_ENTRIES];

static int nvs_entry(const char *space, const char *key, bool make)
{
    char name[40];
    snprintf(name, sizeof(name), "%s/%s", space, key);
    for (int at = 0; at < NVS_ENTRIES; at++) {
        if (s_nvs[at].used && !strcmp(s_nvs[at].key, name)) {
            return at;
        }
    }
    for (int at = 0; make && at < NVS_ENTRIES; at++) {
        if (!s_nvs[at].used) {
            s_nvs[at].used = true;
            snprintf(s_nvs[at].key, sizeof(s_nvs[at].key), "%s", name);
            return at;
        }
    }
    return -1;
}

bool panel_nvs_text_get(const char *space, const char *key, char *out, size_t size)
{
    int at = nvs_entry(space, key, false);
    if (at < 0 || !s_nvs[at].is_text || strlen(s_nvs[at].text) >= size) {
        return false;
    }
    strcpy(out, s_nvs[at].text);
    return true;
}
void panel_nvs_text_set(const char *space, const char *key, const char *value)
{
    int at = nvs_entry(space, key, true);
    snprintf(s_nvs[at].text, sizeof(s_nvs[at].text), "%s", value);
    s_nvs[at].is_text = true;
}
int panel_nvs_byte_get(const char *space, const char *key, int fallback)
{
    int at = nvs_entry(space, key, false);
    return at < 0 ? fallback : (int) s_nvs[at].number;
}
void panel_nvs_byte_set(const char *space, const char *key, int value)
{
    int at = nvs_entry(space, key, true);
    s_nvs[at].number = (uint8_t) value;
    s_nvs[at].is_text = false;
}
uint32_t panel_nvs_count_get(const char *space, const char *key)
{
    int at = nvs_entry(space, key, false);
    return at < 0 ? 0 : (uint32_t) s_nvs[at].number;
}
void panel_nvs_count_set(const char *space, const char *key, uint32_t value)
{
    int at = nvs_entry(space, key, true);
    s_nvs[at].number = value;
    s_nvs[at].is_text = false;
}
void panel_nvs_erase(const char *space, const char *key)
{
    int at = nvs_entry(space, key, false);
    if (at >= 0) {
        memset(&s_nvs[at], 0, sizeof(s_nvs[at]));
    }
}

void fake_nvs_reset(void)
{
    memset(s_nvs, 0, sizeof(s_nvs));
}
