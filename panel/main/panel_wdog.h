#pragma once
/* @req DEV-27 - the liveness watchdog: the task watchdog's hardware timer resets a panel that stops feeding it. */

/* Once, from app_main: 5 min timeout, panic (and so reset) on expiry. */
void panel_wdog_start(void);

/* From the main loop, every pass: feeds every 30 s until an MQTT event has been seen. */
void panel_wdog_tick(void);

/* From an MQTT client's event handler: switches to MQTT-fed mode and feeds. */
void panel_wdog_mqtt_event(void);

/* The panic handler's cause text when this watchdog is the one that fired, else NULL. */
const char *panel_wdog_cause(void);
