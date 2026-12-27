# PLG-77 — A board asks for a plugin on up/plug/request, and the existing dn/plug push answers it

## need

Every half of a live plugin install exists except one: bytes arrive on
`disp/<id>/dn/plug/{begin,data,end}`, are admitted against what they declare
they need, land in PluginFS, are loaded and can be removed. But all of it is
external-initiated, so the board is a receiver and cannot say which plugin it
is missing, that it is waiting for one, or that the one it asked for never
came. That is the difference between a plugin that can be installed on a board
and a board that can install one, and the reason plugin-manager (PLG-51) has
no path to any of it. The board must publish a structured request, show honest
state while it waits, and be answered by the existing push.

## accepts

- a board publishes one JSON object on `disp/<id>/up/plug/request` naming the plugin id it wants, the version of that id it already has (empty when it has none), the composed set it is running and its chip target — everything a watcher needs to choose which module to push back, without a second round trip to ask
- the push that answers is ordinary `dn/plug/begin|data|end`: no new verb, no new receiver, no change to `panel_plug_mqtt.c`'s protocol
- publishing a request grants nothing. The answering push is refused exactly as before unless this board is an approved deployment target (`panel_ota_mqtt_approval()`), so a board that asks is not thereby a board that accepts
- exactly one request is outstanding at a time; a second while one waits is refused by name rather than queued — the receiver has one write session anyway
- the request's state is readable while it is live, and each state is a fact something already knows: `waiting`, `arriving` with the receiver's real `written` and `total` byte counts, `installed` (the id is in PluginFS's manifest at a different version or length), `unanswered` (the wait ran out); nothing interpolates, estimates or animates a figure the receiver does not have
- a request that could not be published (no broker session) is refused, not left `waiting`; removing the requested plugin on the board ends the request
- a request nobody answers within 120 s (two of `PANEL_MQTT_STALE_US`, since what it waits for is a person noticing a topic) is dropped and says so, and nothing retries on its own
- a board that cannot receive a push does not offer asking for one: the capability registers only on an image that carries the receiver, so such a board reports the subject unavailable; asking writes no flash, so it earns no second build-time switch (`PANEL_MQTT_PLUG` stays where the flash write is)
- a plugin reaches all of it through one declared capability and no core header — `plugin/test/test_boundaries.py`'s rule is not bent for this
- the same capability exposes PLG-49's PluginFS enumeration and PLG-48's removal to a plugin; removal runs locally under the one existing lock, through the function `do_remove()` already calls, not by publishing to the board's own `dn/plug/remove`

## note

Decided and built 2026-09-13: the board publishes a request on `disp/<id>/up/plug/request` and the existing `dn/plug/` push answers it. Nothing answers automatically; the server half is a person with the `server` credential (DEV-14). Host-tested (`test_plug_request.py`, 12 cases); an esp32c3 build costs 248 B of `.bss` and about 2 KB of code (MEA-1); under QEMU with a real broker a tap published the request and a pushed module ran 4.4 s later. The request is QoS 0 and not retained.

For Python apps a store app installs by HTTPS on a tap instead (PLG-107). No auto-responder is built.
