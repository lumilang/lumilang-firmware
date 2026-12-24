#pragma once
/* @req DEV-67. Sensirion frame maths for the SHT4x, SHT3x and SHTC3 (each datasheet's "conversion of signal output"): two
 * words, each with its CRC, to hundredths. No bus, no float. */
#include <stdbool.h>
#include <stdint.h>

#include "aht20.h"

/* How one family turns its words into hundredths: T = 175 * raw / divisor - 45, RH = span * raw / divisor - offset. */
typedef struct {
    uint32_t divisor;                     /* 65535, or 65536 for the SHTC3 */
    uint16_t humidity_span_hundredths;    /* 12500 for the SHT4x, else 10000 */
    uint16_t humidity_offset_hundredths;  /* 600 for the SHT4x, else 0 */
} sensirion_scale_t;

/* False for a bad CRC (Sensirion's is the AHT20's: polynomial 0x31, start 0xFF); humidity cropped to 0-100 %, rounded. */
static inline bool sensirion_decode(const uint8_t frame[6], const sensirion_scale_t *scale, int16_t *temperature_hundredths,
                                    uint16_t *humidity_hundredths)
{
    if (aht20_crc8(frame, 2) != frame[2] || aht20_crc8(frame + 3, 2) != frame[5]) {
        return false;
    }
    uint32_t temperature = (uint32_t) frame[0] << 8 | frame[1], humidity = (uint32_t) frame[3] << 8 | frame[4];
    uint32_t half = scale->divisor / 2;
    *temperature_hundredths = (int16_t) ((int32_t) ((temperature * 17500 + half) / scale->divisor) - 4500);
    int32_t relative = (int32_t) ((humidity * scale->humidity_span_hundredths + half) / scale->divisor) - scale->humidity_offset_hundredths;
    *humidity_hundredths = (uint16_t) (relative < 0 ? 0 : relative > 10000 ? 10000 : relative);
    return true;
}
