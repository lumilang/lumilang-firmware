#pragma once
/*
 * Deep sleep on a panel whose glass holds its image: classify the wake, hold the awake window to its leases, then
 * arm the wake sources, latch the rails and sleep. Off by default (the stored config says `off`), so a panel on mains
 * is untouched. Only a hardware build has it; the bench and the host tier get the no-op stubs below.
 * @req PWR-1 @req PWR-2 @req PWR-7
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "panel.h"
#include "power_state.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
/* Early in app_main, once NVS and the configuration are readable: why the panel woke, its record and its config. */
void power_boot(const panel_config_t *config);
/* How power_boot() classed this start: a timer or key wake from deep sleep, or anything else (POWER_WAKE_FIRST). */
power_wake_t power_boot_wake(void);
/* Once per pass of the LVGL task. Sleeps (does not return) when the leases allow and the work is done. */
void power_service(bool network_ready);
/* The press that woke the panel from sleep is the first one seen at boot and does nothing (UI-13). */
bool power_wake_key_consumed(void);
/* A key is down: the interaction window renews. */
void power_key_activity(void);
/* A key went down: unless it is the press that woke the panel, the first-paint gate opens so its answer is drawn. */
void power_key_answer(bool wake_key);
/* A pin the panel drives to power a rail: its hold from the last sleep is released, and it is latched at the next. */
void power_hold_note(int gpio);
/* The transport's link event (ctrl_channel.c's core_link_event passes it on). */
void power_link_event(int event);
/* The channel and access point the last wake joined, from the record; false on a first wake or once a join with it failed. */
bool power_join_hint(uint8_t access_point[6], uint8_t *channel);
/* Joined: keep them for the next wake. A join with the hint failed: the next one scans. */
void power_joined(const uint8_t access_point[6], uint8_t channel);
void power_join_failed(void);
/* The packed frame LVGL is about to send: false when the glass already shows it or the wake is still gathering its screen
 * (`gathering`: the caller answers LVGL at once and sends nothing until panel_display_release()). */
bool power_frame_wanted(const uint8_t *frame, size_t bytes, uint32_t *hash, bool *gathering);
/* The frame with this hash finished refreshing. */
void power_frame_drawn(uint32_t hash);
/* The cell is below the floor: panel_config.c writes nothing to flash and no frame is drawn. */
bool power_flash_blocked(void);
/* PWR-5. The panel sleeps: panel_ota.c draws no percent frames, polls no manifest on a minute and leaves the confirming to
 * the core, which confirms after a wake that also reached the update source. */
bool power_sleeper(void);
/* A tool's HOLD: stay awake for `seconds` (at most 30 minutes), 0 lets go. Taken on the next pass of the LVGL task. */
void power_hold_for(uint32_t seconds);
/* What a HOLD of `requested` is granted on this panel's cell (0: refused); `percent` says the cell when it is refused. @req PWR-4 */
uint32_t power_hold_granted(uint32_t requested, bool forced, unsigned *percent);
/* The stored power config changed (the settings sheet): apply it now, as a retained one would be. */
void power_config_changed(void);
bool power_confirm_deferred(void);
bool power_updates_follow_wakes(void);
/* The watch task's word on the check the core asked for: it reached the update source or it did not. */
void power_update_finished(bool reached);
/* False when the cell is below the rest floor (the refusal is reported once in the next power report). */
bool power_update_install_allowed(void);
/* Half way through a transfer the cell is read again: false when it has sagged below the floor. */
bool power_update_midway_ok(void);
/* What cap_control's weak hooks ask the core (cap_control.c), answered here. */
int core_sleep_kind(void);
bool core_power_config(const char *json, size_t length);
bool core_rev_known(uint64_t *document, uint64_t *state);
void core_rev_note(uint32_t revision, uint64_t document, uint64_t state);
void core_rev_skip(void);
#else
static inline void power_boot(const panel_config_t *config) { (void) config; }
static inline power_wake_t power_boot_wake(void) { return POWER_WAKE_FIRST; }
static inline void power_service(bool network_ready) { (void) network_ready; }
static inline bool power_wake_key_consumed(void) { return false; }
static inline void power_link_event(int event) { (void) event; }
static inline void power_key_activity(void) {}
static inline void power_key_answer(bool wake_key) { (void) wake_key; }
static inline void power_hold_note(int gpio) { (void) gpio; }
static inline bool power_join_hint(uint8_t access_point[6], uint8_t *channel) { (void) access_point; (void) channel; return false; }
static inline void power_joined(const uint8_t access_point[6], uint8_t channel) { (void) access_point; (void) channel; }
static inline void power_join_failed(void) {}
static inline bool power_frame_wanted(const uint8_t *frame, size_t bytes, uint32_t *hash, bool *gathering) { (void) frame; (void) bytes; (void) hash; (void) gathering; return true; }
static inline void power_frame_drawn(uint32_t hash) { (void) hash; }
static inline bool power_flash_blocked(void) { return false; }
static inline bool power_sleeper(void) { return false; }
static inline void power_hold_for(uint32_t seconds) { (void) seconds; }
static inline uint32_t power_hold_granted(uint32_t requested, bool forced, unsigned *percent) { (void) forced; *percent = 100; return requested; }
static inline void power_config_changed(void) {}
static inline bool power_confirm_deferred(void) { return false; }
static inline bool power_updates_follow_wakes(void) { return false; }
static inline void power_update_finished(bool reached) { (void) reached; }
static inline bool power_update_install_allowed(void) { return true; }
static inline bool power_update_midway_ok(void) { return true; }
#endif
