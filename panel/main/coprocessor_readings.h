#pragma once
/* @req DEV-70. The sensor values a co-processor sends over its COBS UART link (HW-215; the SenseCAP Indicator's RP2040: CO2,
 * VOC index, temperature, humidity) into the reading list. A source's reading is claimed with its first value, so a model
 * without the sensors reports none; a value not renewed within READING_STALE_MS leaves up/env. IDF-free, so plain cc tests it. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define READING_STALE_MS 60000u   /* the stock co-processor firmware sends every 5 s */

/* One packet as the link delivers it, at `now_ms`: true when it was a reading in its sensor's range and is stored. */
bool coprocessor_readings_take(const uint8_t *packet, size_t length, uint32_t now_ms);
/* Clears each value not renewed within READING_STALE_MS of `now_ms`; its reading and source name stay. */
void coprocessor_readings_expire(uint32_t now_ms);

/* ESP only: opens the link on `colink=`'s tx and rx and feeds what it reads above; nothing when either is -1. */
void coprocessor_readings_start(const int uart_pins[2]);
