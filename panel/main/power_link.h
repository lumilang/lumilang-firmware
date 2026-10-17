#pragma once
/*
 * What a wake does between boot and sleep: the Wi-Fi hint kept across sleeps, when the broker link has said all it will
 * for now, and the hash that tells whether the glass already shows a frame. Pure logic, no IDF: panel/test/test_power_link.c.
 * @req PWR-2
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "power_state.h"

#define POWER_LINK_QUIET_MS 800   /* no message for this long after the last subscription answered: the replay is over */
#define POWER_WIFI_TRIES_MAX 2    /* a join with the hint, then one scan; a third failure is the wake's failure */

typedef enum { POWER_LINK_UP, POWER_LINK_SUBSCRIBED, POWER_LINK_MESSAGE } power_link_event_t;

typedef struct {
    bool up;
    bool subscribed;
    uint32_t last_message_ms;
} power_link_t;

/* FNV-1a over a packed frame: equal frames hash alike, and a one-pixel change does not. */
uint32_t power_frame_hash(const uint8_t *bytes, size_t length);

/* The channel and access point the last wake joined, if any; false when none is kept (a first wake, or forgotten). */
bool power_wifi_hint(const power_record_t *record, uint8_t access_point[6], uint8_t *channel);
void power_wifi_remember(power_record_t *record, const uint8_t access_point[6], uint8_t channel);
/* A join with the hint failed: the next one scans. */
void power_wifi_forget(power_record_t *record);

/* The link said something at `now_ms`. UP clears what an earlier session had said. */
void power_link_note(power_link_t *link, power_link_event_t event, uint32_t now_ms);
/* Up, every subscription answered and the retained messages they bring have stopped coming. */
bool power_link_settled(const power_link_t *link, uint32_t now_ms);
