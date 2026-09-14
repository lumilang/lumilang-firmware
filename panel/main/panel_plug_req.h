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

/* Hand this board's plugin storage to the `plugins` capability, if this image
 * was composed with one and actually carries a receiver.
 *
 * Called from main.c beside cap_store_provide(), and not from wherever the
 * broker session happens to start: main.c is where this application states
 * which capabilities it fills and in what order relative to plug_start_all(),
 * and an invariant that reads "the capability is live before any plugin's
 * init()" should be visible in the file that owns the ordering rather than be
 * a consequence of two unrelated lines' positions. Skipped through the same
 * weak symbol cap_store uses on an image that composed no such capability.
 *
 * The ordering it needs, stated here so the call site can be one line: after
 * panel_mqtt_log_start(), which binds the publish sink above, and before
 * plug_start_all(), so a plugin asking what is installed in its own init() is
 * asking a capability that already has a board behind it. */
void panel_plug_req_publish(void);
