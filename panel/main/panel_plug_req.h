#pragma once
/*
 * @req PLG-77
 *
 * The panel side of "this board asks for a plugin": the glue between
 * plug_request.c's portable decision, panel_plug_mqtt.c's receiver and storage,
 * and the `plugins` capability a plugin reaches all of it through.
 *
 * Nothing here decides anything. The decision - may this id be asked for, is a
 * request still live, has the wait run out - is plug_request.c, tested by a
 * host `cc` (panel/test/test_plug_request.py). What this file adds is the
 * three facts that file cannot have: the real clock, the real PluginFS
 * manifest, and one publish on this device's own up/ topic.
 */
#include <stdbool.h>
#include <stddef.h>

/* The topic a request goes out on, and how to publish one line there.
 *
 * Same injected-sink shape panel_plug_mqtt_bind() uses, and for the same
 * reason: this file owns the protocol, panel_mqtt_log.c owns the one broker
 * session, and neither includes the other's client. Called once, from
 * panel_mqtt_log_start(), after the receiver is bound. `say` may be NULL on a
 * board with no broker compiled in - a request is then refused by name rather
 * than published into nothing. `say` returns whether the line went out; a
 * request it could not send is refused and cleared, not left waiting.
 */
typedef bool (*panel_plug_req_say_t)(void *ctx, const char *line);
void panel_plug_req_bind(panel_plug_req_say_t say, void *ctx);

/* Hand this board's plugin storage to the `plugins` capability if the image has one: list and drop always, ask only
 * beside a receiver. Called from main.c after panel_mqtt_log_start() binds the sink and before plug_start_all(). */
void panel_plug_req_publish(void);
