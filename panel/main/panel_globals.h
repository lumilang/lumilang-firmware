#pragma once
/* The globals this firmware feeds a document (lumilang-tools globals.json, UI-89): today g.time.*, from the
 * panel's clock in the zone Home Assistant gave it (HA-40). Fed only while the document on the glass declares
 * a key; no time key declared costs one compare per UI loop and nothing else. UI task only. @req UI-89 @req HA-40 */
#include <stdbool.h>
#include <stdint.h>

/* The wall clock in ms, and whether it is synced; NULL in panel_globals_init(): the panel's own. */
typedef bool (*panel_globals_clock_t)(int64_t *ms);

/* Registers the keys with lumilang and hears the wanted set change. */
void panel_globals_init(panel_globals_clock_t clock);

/* From the UI loop: feeds what is wanted when it is due and patches once if any moved. True: it fed. */
bool panel_globals_service(void);

/* The feed period now: 0 none, 1000 while g.time.second is declared, else to the next minute. */
uint32_t panel_globals_period(void);
