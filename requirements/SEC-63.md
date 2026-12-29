# SEC-63 — A press that came over the control topic, in whole or in part, cannot confirm a step that deletes a login, changes the server or the network, or grants access

## need

The control topic gives the panel taps, presses, moves and swipes as if a finger made them, and nothing marks them, so a
button cannot tell them apart. Whoever may write to a panel's control topic on its current server can then forget the
server and its login, start joining another server, change the Wi-Fi network, allow an app to use the network or turn on
the panel's own web page (joining and the browser still need the code shown on the glass), without being at the panel. These steps must need someone at the glass.

## accepts

- a step that deletes a login, changes the server or the network or where updates come from, or grants access takes only a press by hand (`NEEDS_HAND`, `panel/main/control_hand.c`); one that came over the control topic is refused and said as `@@VERBHAND` (`panel/test/test_control_hand.c`, built as an image is: each listed step, one remote tap each)
- a finger or a key on the panel still completes each of these steps (the same test)
- a press counts as remote when any part of it came over the control topic: its start, a move or its end (the same test)
- an event nothing pressed, such as a script's emit, finds no press by hand: one counts while it is down and for 1.5 s after it (the same test)
- a control on a document that is not the panel's own (an installed app's, the server's, a stored one on loan) never completes such a step, by finger either: `sys.` steps need a local document, the Python host's question, the local-edit page and the plugin manager need their own view (`plug_api_t.own_view`; the same test and each plugin's test)
- an event a script emitted is never taken for one of these steps, whatever was pressed a moment before (the same test, `from` is `script`)
- every verb of the panel's own screens and their plugins is in the list or open with a reason; a new one nobody decided fails (`panel/test/test_hand_verbs.py`)
- the emulator build counts its own taps as a hand until `HANDGATE 1`, so its tests run; with it on, a tap over the control channel on the update-source row is refused on the booted panel, with it off the row changes (`panel/test/qemu_hand_press.py`, QEMU, run in a lab)
- not held: the buttons that approve an AI agent's access, which this build does not carry

## note

Recorded 2026-12-27; read in the code, not tried on a board. Decided 2026-12-29: the update source and the developer channel are in the list, the touch confirmation of a setting is not (a wrong answer reverts after 30 s, and the bench answers it). Open: whether published images keep the control topic's tap verbs at all, since test capabilities stay out of published artifacts; first to check is whether a product feature uses them.
