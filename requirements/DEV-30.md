# DEV-30 — mqtt-link reaches its broker over a WebSocket as readily as over TCP, and says which it is on

## need

A panel whose Home Assistant has no MQTT broker cannot be driven, and a person installing a panel should not
have to stand one up. Home Assistant can listen for a WebSocket on its own port, and esp-mqtt already speaks
MQTT inside one, so the panel keeps its one proven client - will, retained replay, QoS 1, keepalive, pieces -
and only the URI scheme changes. A second, hand-written link protocol on the constrained side would copy all
of that and prove none of it on glass.

## accepts

- a `uri` of `ws://host:port/path` reaches esp-mqtt whole, with no CA handed over, and a `wss://` one is verified like `mqtts://` (CA or bundle, and `cn`); a scheme other than mqtt, mqtts, ws, wss is refused with what and why (host test with `fake_esp_mqtt.c`)
- no topic, payload, retained or will semantic differs between the schemes; `test_lumilang_remote.c` and the mqtt-link tests pass unchanged on a `ws://` fake (host test)
- the link reports its transport as `t` (`tcp`, `tls`, `ws`, `wss`) in `up/health`, the `@@MQTT` console line and the settings sheet, and a transport failure names its stage in words - no route, no answer on the port, upgrade refused with the HTTP status, credentials refused - on the glass and on the console line (host test; QEMU)
- a published (non-dev) image's WebSocket path links none of `panel_mqtt_log.c`, `panel_ota_mqtt.c`, `panel_plug_mqtt.c` (`plugin/test/test_boundaries.py`)
- the esp32s3 flash and DRAM of a set with the scheme, and the heap free while connected over `ws://` against `tcp`, are stated in the PR (MEA-1); a connected `ws://` link leaves no less than 4 KB more internal RAM taken than `mqtt://` unless the PR names the trade

## note

The 4 KB bar is a placeholder until measured; the first slice's job is to replace it with the real figure.
Debug, OTA-push and plugin-push channels stay MQTT-over-TCP on the private broker (DEV-14): none is
carried over this link.
