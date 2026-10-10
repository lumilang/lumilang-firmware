#pragma once
/* @req DEV-29
 *
 * PROD-BLOCKER - the setup line over the debug broker, for development
 * boards only: disp/<id>/dn/setup/line and dn/setup/restore in, up/setup out.
 * Compiled only with PANEL_MQTT_OTA, and gated on its per-board approval;
 * every other image links the stubs. panel_setup_mqtt.c says what it
 * refuses and how a configuration it wrote is reverted.
 */
#include <stdbool.h>

typedef void (*panel_setup_mqtt_say_t)(const char *line);

/* Early in app_main, after NVS: counts a boot of a configuration on trial
 * and starts its revert timer, or reverts it now after too many boots. */
void panel_setup_mqtt_boot(void);

/* The broker accepted the session: a configuration on trial is confirmed,
 * and a revert the last boot made is said. On up/setup. */
void panel_setup_mqtt_connected(void);

bool panel_setup_mqtt_available(void);
/* disp/<id>/dn/setup/+ once bound; "" in an image without the receiver. */
const char *panel_setup_mqtt_filter(void);
void panel_setup_mqtt_bind(const char *device_id, panel_setup_mqtt_say_t say);

/* One MQTT_EVENT_DATA; true when it was this receiver's. A retained one is refused. */
bool panel_setup_mqtt_data(const char *topic, int topic_len, const char *data, int data_len, int offset, int total,
                           bool retained);
