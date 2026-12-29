# SEC-63 — A press that came over the control topic, in whole or in part, cannot confirm a step that deletes a login, changes the server or the network, or grants access

## need

The control topic gives the panel taps, presses, moves and swipes as if a finger made them, and nothing marks them, so a
button cannot tell them apart. Whoever may write to a panel's control topic on its current server can then forget the
server and its login, start joining another server, change the Wi-Fi network, allow an app to use the network or turn on
the panel's own web page (joining and the browser still need the code shown on the glass), without being at the panel. These steps must need someone at the glass.

## accepts

- every step that deletes a login, changes the server or the network, changes where updates come from or grants access takes only a press by hand; the list is `NEEDS_HAND` in `panel/main/control_hand.c`, and a press that came over the control topic in whole or in part is refused, counted and said (`@@VERBHAND`), in every published image (`panel/test/test_control_hand.c` with `-DPANEL_SIM=0`: each listed step, one remote tap each, nothing taken)
- a finger or a key on the panel still completes each of these steps (the same test, a finger and a key after a remote tap)
- a press counts as remote when any part of it, its start, a move or its end, came over the control topic (the same test: a finger that a stroke takes over, a read of the hardware inside a stroke)
- one rule decides this for every such step: the verbs of the panel's own screens and their plugins are each either in the list or open with a reason, and one nobody decided fails (`panel/test/test_hand_verbs.py`)
- the emulator build counts its own taps as a hand until `HANDGATE 1`, a verb of that build only, so the emulator tests keep running; with it on, a tap over the control channel on the update-source row of the Settings sheet is refused on the booted panel and with it off the same tap changes the row (`panel/test/qemu_hand_press.py`, QEMU esp32c3; the scheduled run). Not held: the buttons that approve an AI agent's access, which the build does not carry yet; a test on a published image's own build options on QEMU
- a step the list leaves open is decided in `test_hand_verbs.py` with its reason: the touch confirmation of a setting stays open to the control channel, since the bench answers it and a wrong answer reverts after 30 s

## note

Recorded 2026-12-27, lumilang-firmware-next#129; read in the code, not tried on a board. The AI access approval of lumilang-firmware-next#117 has its own hand-press check. Decided 2026-12-29 (private-devtools#99): the update source and the developer channel are in the list; the touch confirmation of a setting is not. Open: whether published images keep the control topic's tap verbs at all, since test capabilities stay out of published artifacts; first to check is whether a product feature uses them.
