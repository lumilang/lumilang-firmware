# NET-3 — The panel is the network-work trust surface

## need

When the device is used as an entrypoint to work a customer's network,
a person standing at the panel must be able to see it happening — who is
connected and what actions are running — so the operation is visible
rather than covert. The panel itself carries the console: a strip in
the layer `sys_console`, which LumiLang keeps over every view, that the control channel writes to as it answers each
verb that changes something, so what is shown is produced by the device doing the work rather
than by a viewer somebody has to be running.

## accepts

- the panel shows whether an operator is connected, and their address
- the panel shows a live feed of discovery, scan and forward actions
- one console document renders at 320x240 and at 800x480
- the strip is the panel's own LumiLang document in the layer `sys_console`, loaded with the first line and patched with the newest four after, and a press on it reaches the app under it (`panel/test/test_shell_layers.py`)
- the console strip carries what is being done to the network through this panel, and not a transport's own health: where a drive channel has got to - waiting, up, retrying, failed - is read in the settings sheet and is never painted over the app
<<<<<<< ours
- a broker line that only reads (`ALIVE`, `INFO`, `HEALTH`, `MEM`, `TREE`, `PLUGLIST`, `HEAPTASKS`; bare `FOLLOW`, `ROTATE`, `CHAIN`, `EPDVARIANT`, `POWER`, `PPADEV`) or only shows on the glass (`WAKE`, `ROTATE` with an argument), `#tag` and `!` allowed, puts no line on the strip; any other line, a plugin's verb included, puts one there (`panel/test/test_control_lapse.c`, `plugin/plugins/mqtt-link/test_mqtt_link.c`)
=======
- a broker line that only reads (`ALIVE`, `INFO`, `HEALTH`, `MEM`, `TREE`, `PLUGLIST`, `HEAPTASKS`; bare `FOLLOW`, `ROTATE`, `CHAIN`, `EPDVARIANT`, `POWER`, `PPADEV`) or only shows on the glass (`WAKE`, `ROTATE`, `DISPLAY ON`, `DISPLAY OFF`), `#tag` and `!` allowed, puts no line on the strip; any other line, a plugin's verb included, puts one there (`panel/test/test_control_lapse.c`, `plugin/plugins/mqtt-link/test_mqtt_link.c`)
>>>>>>> theirs

## note

2026-09-04. The strip is for what is done to the network through this panel, not for the panel's plumbing: mqtt-link's connection lifecycle (`waiting for a link`, `retrying (3/5)`, `failed`) kept four lines over the app on a board that could not reach its broker. A control line from the broker stays on the strip; where the link has got to is in the settings sheet under `control`, and `ESP_LOGW`/`ESP_LOGE` still reach `disp/<id>/up/log`.

2026-12-06. A line that only reads leaves the strip alone: liveness and health checks sent every few seconds kept a line under every app, a phone's wallpaper included, that never cleared. A plugin's verbs are not classed, so each still writes one.
