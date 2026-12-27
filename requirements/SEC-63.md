# SEC-63 — A press that came over the control topic, in whole or in part, cannot confirm a step that deletes a login, changes the server or the network, or grants access

## need

The control topic gives the panel taps, presses, moves and swipes as if a finger made them, and nothing marks them, so a
button cannot tell them apart. Whoever may write to a panel's control topic on its current server can then forget the
server and its login, start joining another server, change the Wi-Fi network, allow an app to use the network or turn on
the panel's own web page (joining and the browser still need the code shown on the glass), without being at the panel. These steps must need someone at the glass.

## accepts

- a host test sends control-topic taps to each step: forgetting the server (both presses), choosing a server, changing the Wi-Fi network, allowing an app network access, turning on the panel's web page, in every published image (the test is built with each published image's options); nothing is deleted, changed or allowed. NOT HELD: no test yet
- a finger or a key on the panel still completes each of these steps (same test). NOT HELD: no test yet
- a press counts as remote when any part of it, its start, a move or its end, came over the control topic (same test). NOT HELD: no test yet
- one rule decides this for every such step, and for the buttons that approve an AI agent's access where they are built in (code review; lumilang-firmware-next#117). NOT HELD
- the emulator tests, which press through the control channel, keep running through a path that is absent from published images (CI). NOT HELD

## note

Recorded 2026-12-27, lumilang-firmware-next#129; read in the code, not tried on a board. The AI access approval of lumilang-firmware-next#117 has its own hand-press check. Open: whether published images keep the control topic's tap verbs at all,
since test capabilities stay out of published artifacts; first to check is whether a product feature uses them. Also
open: the update source, the developer channel and the touch confirmation of a new image or setting, which filters the same pointer samples.
