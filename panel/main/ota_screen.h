#pragma once
/* The glass while an update writes. @req OTA-14 @req OTA-23 */
#include <stdbool.h>

/* Any task but the UI one, once an update is accepted and before its first write: waits up to 3 s for the
 * UI task to clear the glass; false when it did not (the update goes ahead regardless). */
bool ota_screen_begin(void);
/* Whether a store install of `version` clears the glass: always when a person asked, else once per version, so
 * the watch retrying a failing download every minute leaves the app up. Remembered in RAM: the retries run in
 * one boot, and a reboot redraws the app anyway. */
bool ota_screen_store_clears(const char *version, bool asked);
/* Any task: the percentage written. */
void ota_screen_progress(int percent);
/* Any task: the update stopped without a restart; `why` must outlive it (a literal). Said for 3 s, then
 * what was on the glass comes back. */
void ota_screen_failed(const char *why);
/* The UI task, in a boot that only receives (OTA-23), in place of the first app: the glass says an update is under way
 * from the start, and a failure or two minutes without progress end the boot with a restart into one with every app. */
void ota_screen_receive_only(void);
/* Whether an update has the glass. UI task. */
bool ota_screen_up(void);
/* The UI task, once per loop pass. */
void ota_screen_service(void);
