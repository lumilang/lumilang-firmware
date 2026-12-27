# PLG-93 — mqtt-link lends its one broker connection as capability `mqtt`, whole messages of any size inside a subscriber's bound

## need

A second plugin wants the broker (#889's remote LumiLang screen), and
mqtt-link's manifest said the second consumer is when its client
becomes a capability. One connection, one credential, and topics
confined to the device's own `dn/` and `up/` leaves - the only part
of the namespace mosquitto's ACL lets it touch. A LumiLang document is
3-16 KB against a 640-byte client buffer that lives in internal RAM,
so the buffer does not grow: esp-mqtt already splits a large PUBLISH
into pieces whose first names the whole length, and the capability
reassembles those into one allocation, preferring PSRAM.

## accepts

- a plugin subscribes a leaf with a byte bound and receives each message whole, reassembled from esp-mqtt's pieces, NUL-terminated, in a buffer it then owns
- a message over the bound, or with no memory for it, is refused on its first piece with its announced size and nothing allocated; its later pieces are dropped
- control lines keep their one-piece-or-refused rule, and a subscription's message is never fed to the control parser
- a publish is refused while offline; subscriptions are renewed on every connect and dropped by unsubscribe
- a publish, subscribe or unsubscribe made off esp-mqtt's task never waits on its API lock: esp-mqtt's task or the runtime's worker enqueues it (host: lock held 10 s, the publishing UI pass takes 33 ms; QEMU `qemu_mqtt_ui_stall.py`: 10 s reads leave no UI pass longer than boot's)
- handed-off messages leave in the order they were made, at the QoS and retain they were given
- a publish the hand-off cannot hold (64 KB waiting, or no memory) or the client refuses is counted in up/health's `mqtt_drop`, never dropped silently
- the client's input and output buffers are unchanged (640 and 512 bytes)

## note

Seen on the host double (`fake_esp_mqtt.c`) and on QEMU against the fleet
broker, where lumilang-remote's documents arrive in several pieces (PLG-94).

2026-10-24 (display-fleet#2618): `esp_mqtt_client_enqueue()` takes a lock esp-mqtt's task holds through each network wait, up to the 10 s network timeout, and mqtt-link published health, input, env, replies and lumilang-remote's emit, report and theme from the UI task. `esp_mqtt_dispatch_custom_event()` is no way in on esp-mqtt v1.1.0: with the default one-slot event queue, a wake still queued when the task dispatches its own event blocks that task forever; a longer queue runs its DATA events one late, over a receive buffer already refilled. hypothesis: the Tab5's 21.9 s UI pass (2026-10-24, 2e775e1) was spent in that wait; not seen on glass.
