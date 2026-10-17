#pragma once
/*
 * Deep sleep on a panel whose glass holds its image: classify the wake, hold the awake window to its leases, then
 * arm the wake sources, latch the rails and sleep. Off by default (the stored config says `off`), so a panel on mains
 * is untouched. Only a hardware build has it; the bench and the host tier get the no-op stubs below.
 * @req PWR-1 @req PWR-2
 */
#include <stdbool.h>
#include <stdint.h>

#include "panel.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
/* Early in app_main, once NVS and the configuration are readable: why the panel woke, its record and its config. */
void power_boot(const panel_config_t *config);
/* Once per pass of the LVGL task. Sleeps (does not return) when the leases allow and the work is done. */
void power_service(bool network_ready);
/* The press that woke the panel from sleep is the first one seen at boot and does nothing (UI-13). */
bool power_wake_key_consumed(void);
/* A key went down: the interaction window renews. */
void power_key_activity(void);
/* A pin the panel drives to power a rail: its hold from the last sleep is released, and it is latched at the next. */
void power_hold_note(int gpio);
#else
static inline void power_boot(const panel_config_t *config) { (void) config; }
static inline void power_service(bool network_ready) { (void) network_ready; }
static inline bool power_wake_key_consumed(void) { return false; }
static inline void power_key_activity(void) {}
static inline void power_hold_note(int gpio) { (void) gpio; }
#endif
