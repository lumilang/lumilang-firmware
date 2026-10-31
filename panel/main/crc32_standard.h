/* The standard CRC32 (zlib, poly 0xEDB88320, init and final xor 0xFFFFFFFF) of `size` bytes: the one checksum the
 * config blob and the power record share. On a chip it is the mask ROM routine (no flash); on a host build, the
 * same bits by hand, so a test sees the identical value. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#if defined(ESP_PLATFORM) && defined(__has_include) && __has_include("esp_rom_crc.h")
#include "esp_rom_crc.h"
static inline uint32_t crc32_standard(const void *bytes, size_t size)
{
    return esp_rom_crc32_le(0, (const uint8_t *) bytes, (uint32_t) size);
}
#else
static inline uint32_t crc32_standard(const void *bytes, size_t size)
{
    uint32_t crc = UINT32_MAX;
    for (size_t at = 0; at < size; at++) {
        crc ^= ((const uint8_t *) bytes)[at];
        for (int bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}
#endif
