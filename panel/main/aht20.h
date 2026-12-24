#pragma once
/* AHT20 and AHT30 frame maths: the 7-byte reading (status, 20-bit RH, 20-bit T, CRC-8) to centi-units; both chips send the same
 * frame. No bus, no float. @req DEV-32 @req DEV-67 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AHT20_BUSY       0x80   /* status bit 7: conversion running, the frame is not a reading */
#define AHT20_READY      0x18   /* status bits 4 and 3: both set once the chip is ready to measure (AHT20 V1.0.03 section 7.4) */

/* CRC-8, polynomial 0x31, start 0xFF, no reflection or final xor. */
static inline uint8_t aht20_crc8(const uint8_t *p, size_t n)
{
    uint8_t c = 0xFF;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++) {
            c = (uint8_t) ((c & 0x80) ? (c << 1) ^ 0x31 : c << 1);
        }
    }
    return c;
}

/* False for a frame still converting or with a bad CRC. RH = raw/2^20*100, T = raw/2^20*200 - 50, rounded. */
static inline bool aht20_decode(const uint8_t f[7], int16_t *t_c100, uint16_t *rh_c100)
{
    if ((f[0] & AHT20_BUSY) || aht20_crc8(f, 6) != f[6]) {
        return false;
    }
    uint32_t rh = ((uint32_t) f[1] << 12) | ((uint32_t) f[2] << 4) | (f[3] >> 4);
    uint32_t t = ((uint32_t) (f[3] & 0x0F) << 16) | ((uint32_t) f[4] << 8) | f[5];
    *rh_c100 = (uint16_t) (((uint64_t) rh * 10000 + (1u << 19)) >> 20);
    *t_c100 = (int16_t) ((int32_t) (((uint64_t) t * 20000 + (1u << 19)) >> 20) - 5000);
    return true;
}
