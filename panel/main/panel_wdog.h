#pragma once
#include <stdbool.h>
#include <stdint.h>

/* @req DEV-27 @req DEV-41 @req OTA-4 - the display loop must keep passing (DEV-27); an agent that took control must keep controlling (DEV-41). */

/* From the display's start to the loop's first pass: a start that takes five minutes, ten times the slowest, restarts. */
void panel_boot_guard_start(void);
void panel_boot_guard_stop(void);

/* Once, from the display task, before its first screen: 30 s task watchdog with panic, this task subscribed. */
void panel_wdog_start(void);

/* @req HW-196. A trial asking the glass: until a verdict stops it, a timer restarts the panel 30 s after the asked
 * time (those are the display's start) and a task watchdog user the timer feeds resets it should the timer stop, so a
 * display that never starts still ends the trial. */
void panel_trial_guard_start(int asked_seconds);
void panel_trial_guard_stop(void);

/* From the display task's loop, every pass: feeds the task watchdog and restarts the panel when control has lapsed. */
void panel_wdog_tick(void);

/* From the control channel, for every line it takes, on any task: a control verb takes or keeps an agent's control. */
void panel_agent_control_note(const char *line);

#if PANEL_UPDATE_CHANNEL
/* @req OTA-18 - true while an agent holds control of the panel (DEV-41); the switch to Development is refused then. */
bool panel_agent_control_taken(void);
#endif

/* The longest gap between two passes of the display loop: since boot, and over the last full minute and this one. */
void display_pass_longest_ms(uint32_t *since_boot, uint32_t *recent);

/* The panic handler's cause text when the display task is the one that stalled, else NULL. */
const char *panel_wdog_cause(void);
