# PLG-41 — A board says when it is running code its image does not contain

## need

PLG-12 opens the gap where a plugin's module arrives at runtime (a push over
MQTT, to start), and nothing in the register covers what a board reports while
that is true. OTA-5 is about the image; PLG-37 is a plugin's start/stop state.
Neither says what a board's identity should carry when the code under one of
its ids is not the code its version names, OTA-5's complaint ("a report about
an image nobody had chosen") one layer down.

A development board handed plugin bytes at runtime reports that fact wherever
it reports its identity, and stops following the store while it is true. The
version string keeps naming the composed baseline, since the set id is a build
fact; the override is reported beside it, as PLG-37 already put stopped or
running beside it without making the version dishonest.

## accepts

- plug_origin() answers \"pushed\" for an entry whose bytes were replaced at runtime and \"image\" for every other, and PLUGLIST shows it per row
- ctrl_health() carries the overridden plugin ids and a short digest of the bytes each is running, in a plug_override field appended to the line rather than interpolated into it, so a caller whose buffer was sized to yesterday's payload still gets yesterday's complete line instead of nothing
- the OTA watch holds while any override is live, through panel_ota_hold() and not a second mechanism, and @@FOLLOW reports that hold the same way it reports one asked for over the console
- nothing is persisted: a reboot drops every override and the hold together, and the board goes back to being exactly the image its version names

## note

Extends PLG-37: a third runtime fact about a composed plugin (origin, beside
state), keyed on the manifest id, an index into `g_plug_set`, no allocation,
nothing written to flash, so a reboot restores it. Consistent with OTA-5: a CI
image never holds unless told at runtime, and this is that telling via
`panel_ota_hold()`; this entry adds no hold logic and only records the
override (`plug_mark_pushed()`, the one seam `plug.c` adds). Landed in parts:
`plug_origin()`, `ctrl_health()`, PLUGLIST and `plug_override_summary()`,
proved on real esp32c3/esp32s3 links and under QEMU with a direct call
standing in for the receiver; the receiver (`panel_plug_mqtt.c`, PLG-46) has
since landed and calls both. Status stays `gap`: no board has run the path,
and a real MQTT push through PLG-46's receiver is unexercised. 2026-09-10:
LAB-15 gave QEMU a real `storage` partition (display-fleet#412), removing the
reason this was unprovable below glass. Stays `gap` until that push runs, on
QEMU or glass.
