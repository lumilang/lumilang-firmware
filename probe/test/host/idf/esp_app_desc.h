/* Host stand-in for ESP-IDF's esp_app_desc.h: a fixed version and ELF hash. */
#pragma once
#include <stddef.h>
#include <string.h>

typedef struct {
    char version[32];
} esp_app_desc_t;

static inline const esp_app_desc_t *esp_app_get_description(void)
{
    static const esp_app_desc_t DESCRIPTION = {"host"};
    return &DESCRIPTION;
}

static inline int esp_app_get_elf_sha256(char *dst, size_t size)
{
    static const char HASH[] = "0123456789abcdef0123456789abcdef";
    size_t count = size ? (size - 1 < sizeof HASH - 1 ? size - 1 : sizeof HASH - 1) : 0;
    memcpy(dst, HASH, count);
    if (size) {
        dst[count] = '\0';
    }
    return (int) count;
}
