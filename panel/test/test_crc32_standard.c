/* crc32_standard() against the loops it replaced (panel_config.c, power_state.c; pluginfs.c keeps the same loop for host builds, test_pluginfs covers it) and the standard check
 * value, on host. On a chip the same function is the mask ROM routine; this pins the bits it must agree with. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crc32_standard.h"

static uint32_t old_config(const uint8_t *bytes, size_t size)
{
    uint32_t crc = UINT32_MAX;
    for (size_t at = 0; at < size; at++) {
        crc ^= bytes[at];
        for (int bit = 0; bit < 8; bit++) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0);
    }
    return ~crc;
}

static uint32_t old_power(const uint8_t *bytes, size_t length)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t index = 0; index < length; index++) {
        crc ^= bytes[index];
        for (int bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

int main(void)
{
    int bad = 0;
    if (crc32_standard("123456789", 9) != 0xCBF43926u) { printf("FAIL check value\n"); bad++; }
    if (crc32_standard("", 0) != 0) { printf("FAIL empty\n"); bad++; }
    srand(7);
    for (int round = 0; round < 2000; round++) {
        uint8_t buffer[300];
        size_t length = (size_t) (rand() % (int) sizeof buffer);
        for (size_t index = 0; index < length; index++) buffer[index] = (uint8_t) rand();
        uint32_t value = crc32_standard(buffer, length);
        if (value != old_config(buffer, length) || value != old_power(buffer, length)) { printf("FAIL round %d length=%zu\n", round, length); bad++; }
    }
    printf(bad ? "%d FAILED\n" : "crc32_standard: all passed\n", bad);
    return bad != 0;
}
