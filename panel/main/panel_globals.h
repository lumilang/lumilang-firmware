#pragma once
/* The globals this firmware feeds a document (lumilang-tools globals.json, UI-89): g.time.*, from the panel's clock in the
 * zone Home Assistant gave it (HA-40), g.batt.*, from the cell power_sleep reads (UI-125), and g.sys.*, the panel's own
 * heap, chip temperature and load (UI-164). Fed only while the document on the glass declares a key; none declared
 * costs one compare per UI loop and nothing else. UI task only.
 * @req UI-89 @req HA-40 @req UI-125 @req UI-164 @req DEV-56 */
#include <stdbool.h>
#include <stdint.h>

/* The wall clock in ms, and whether it is synced; NULL in panel_globals_init(): the panel's own. */
typedef bool (*panel_globals_clock_t)(int64_t *ms);

/* Registers the keys with lumilang and hears the wanted set change. */
void panel_globals_init(panel_globals_clock_t clock);

/* From the UI loop: feeds what is wanted when it is due and patches once if any moved. True: it fed. */
bool panel_globals_service(void);

/* The next service feeds now, if a key is declared: the zone changed, which moves the local time but not the clock. */
void panel_globals_due_now(void);

/* The feed period now: 0 none, 1000 while g.time.second or a system key is declared, else to the next minute. */
uint32_t panel_globals_period(void);

/* @req DEV-56. The health line's load, PSRAM and chip temperature; `have` names the fields this board read. */
#define PANEL_HEALTH_CPU 1u     /* cpu: percent since the same reader's previous line, apart from g.sys.cpu's */
#define PANEL_HEALTH_PSRAM 2u   /* psram, psram_min: bytes, where PSRAM booted */
#define PANEL_HEALTH_TEMPERATURE 4u   /* temp: whole degrees C, in an image that links the chip's sensor */
typedef struct {
    unsigned have;
    int32_t  cpu, psram, psram_min, temperature;
} panel_health_figures_t;

/* Reads them now; `published`: up/health's CPU baseline, else the console's (HEALTH, the health log). A sensor no
 * document holds is started for the reading (300 us) and stopped after it; one that does not answer is never asked again. */
void panel_globals_health(panel_health_figures_t *figures, bool published);

/* @req UI-125. A reading of the cell, as power_sleep takes it: what g.batt.* is fed from. */
#define PANEL_BATTERY_NONE 0xFF     /* no level shown */
#define PANEL_BATTERY_UNREAD 0xFE   /* the RTC record's: the glass's document declared no battery key */
typedef struct {
    bool    present;   /* a cell was measured; false feeds g.batt.present 0 and clears the other four */
    uint8_t percent;   /* 0..100 */
    uint8_t state;     /* g.batt.state */
    uint8_t alert;     /* g.batt.alert, its hysteresis already applied (power_battery_band) */
    uint8_t estimate;  /* g.batt.est */
    uint8_t shown;     /* the level the glass last showed, from the RTC record; PANEL_BATTERY_NONE for none */
} panel_battery_t;

/* Takes a reading, before panel_globals_init() or after it; after it, a declared key that moved is patched once. */
void panel_globals_battery(const panel_battery_t *battery);

/* What the glass shows of the battery for the reading last taken, as the RTC record keeps it: the level in the low byte
 * (PANEL_BATTERY_NONE: no cell), state, alert and est in bits 8-14. Settled once a reading, whoever asks first. */
uint16_t panel_globals_battery_glass(void);

/* Whether the document on the glass declares a battery key: a glass that reads none needs no rebuild for a step. */
bool panel_globals_battery_read(void);

/* The reading a glass value stands for, with the level as its percent: what a wake whose read failed keeps showing. */
panel_battery_t panel_globals_battery_of_glass(uint16_t glass);

/* The level for `percent` given the one shown: steps of 1 while the estimate is 0, else 5, and 10 on e-paper; the shown step
 * holds until the reading passes its boundary by 2 points, 3 on e-paper. */
uint8_t panel_battery_level(uint8_t shown, uint8_t percent, uint8_t estimate, bool paper);
