#pragma once
/*
 * @req PWR-14. A charger's status pin and an external-power pin, as bsense= names them, read into the charging and external facts
 * up/power carries. A window of POWER_CHARGE_SAMPLES reads, POWER_CHARGE_SAMPLE_MS apart, tells a steady pin from one that blinks a
 * fault at 1 Hz. The window logic is pure, so panel/test/test_power_charge.c drives it; power_charge_esp.c reads the pins.
 */
#include <stdbool.h>
#include <stdint.h>

#include "power_report.h"

#define POWER_CHARGE_SAMPLES 12
#define POWER_CHARGE_SAMPLE_MS 125         /* 1.5 s: a 1 Hz blink (BQ25616, BQ25172) changes level at least twice */
#define POWER_CHARGE_WINDOW_EVERY_MS 60000 /* an awake panel looks again this often */

/* What one window saw: each fact's last level (1 the fact holds, 0 not, -1 no pin) and how often the status changed. */
typedef struct {
    uint8_t samples;
    uint8_t changes;
    int8_t charging;
    int8_t external;
} power_charge_window_t;

/* The facts so far, 1, 0 or -1 for unknown. A fault is known only once the status pin blinked one: a pin that never did may
 * belong to a charger that cannot signal it. */
typedef struct {
    int8_t charging, external, fault;
} power_charge_facts_t;

#define POWER_CHARGE_UNKNOWN ((power_charge_facts_t) { -1, -1, -1 })

/* One read of both pins: 1 the fact holds, 0 it does not, -1 the board has no pin for it. */
void power_charge_add(power_charge_window_t *window, int charging, int external);
/* What `window` adds to the facts `before` it: two changes of the status pin are a blink, a fault and not charging. */
power_charge_facts_t power_charge_facts(const power_charge_window_t *window, power_charge_facts_t before);

#if defined(ESP_PLATFORM) && !PANEL_SIM && CONFIG_PANEL_CHARGE_STATUS
/* Reads bsense='s charging and external-power facts that are pins, takes the first read and starts a window; false when
 * neither is a pin. */
bool power_charge_open(const char *battery_sense);
/* Starts another window when none runs and the last began POWER_CHARGE_WINDOW_EVERY_MS ago. */
void power_charge_watch(uint32_t now_ms);
/* The last whole window's facts, the first read's until one is whole; unknown when no pin is read. */
power_charge_facts_t power_charge_now(void);
#else
static inline bool power_charge_open(const char *battery_sense) { (void) battery_sense; return false; }
static inline void power_charge_watch(uint32_t now_ms) { (void) now_ms; }
static inline power_charge_facts_t power_charge_now(void) { return POWER_CHARGE_UNKNOWN; }
#endif
