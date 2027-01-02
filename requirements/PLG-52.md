# PLG-52 — The Samsung TV remote's actions are control-channel verbs, not only touches

## need

The Samsung TV remote's actions should be reachable without opening the
plugin's own screen, so another UI (MQTT, a console, another plugin) can drive
a paired TV. Until now the only way to send a key, launch an app or ask
whether the TV is paired was to tap the plugin's document. PLG-13 proved the
verb mechanism.

A verb's handler does not run on the UI task, and the job system is
UI-task-only, so a handler cannot submit a job itself without landing it under
whatever other app is on screen or racing the UI task's queue. A verb
therefore leaves one command in a mailbox that the plugin's tick drains, which
runs only while this app is on screen (PLG-31); a verb arriving otherwise is
refused by name, not queued. Power and source keys skip the two-tap arm, since
a composed line is not an accidental touch.

## accepts

- init() claims a "TV" prefix via cap_control_register(), reachable identically from the console UART, a composed transport's cap_control_feed() (MQTT's dn/ctrl among them, per issue
- TV STATUS answers open/phase/pairing/name/ip/volume/muted from what samsung_tv.c already tracks, with no new state added to carry it
- TV KEY <name> and TV LAUNCH <id> reach the same post()/handle() the view's own keys and app tiles use, by handing tick() each command through a small bounded mailbox rather than calling post()/plug_submit() from the feeding task
- a KEY or LAUNCH that arrives before this plugin has ever been opened, before it is paired (KEY only), or while the TV is not answering is refused with a stated reason on the protocol reply, never silently dropped and never touching s_tv/s_pend[] from the wrong task
- KEY_POWER and KEY_SOURCE reach the TV on the first control-channel request, with no two-tap arm - a documented decision, not an oversight
- a single document lists every verb prefix claimed via cap_control_register() across the plugin tree and the core's own control-channel verbs, one line each naming the owning file

## note

Verified on the host tier (`harness.py test samsung-tv`) and a real esp32s3
build; not verified against a live TV, matching PLG-19's gap. 2026-09-11: the
single-slot mailbox became a 4-deep bounded FIFO, since two `TV KEY` or `TV
LAUNCH` lines in a scripted burst over MQTT (display-fleet#437) silently lost
the first; a fifth is refused loudly, as `post()` does. The drain window is
also wider than first said: once `plug_every()` is armed the tick runs at most
every `POLL_MS` (3 s), not every frame, so a queued command can wait that
long. Host test `a_burst_of_control_commands_is_not_lost` passes; no other
single-slot mailbox is fed from another task. `build.yml` runs `harness.py
test samsung-tv --with sonos-remote` as its own step, because the default
sweep composes samsung-tv alone and the stop() test skips itself. Making an
app-kind plugin's jobs run while off screen is a change to the PLG-31 split
and out of scope.

Obsolete since 2027-01-02: the remote left the tree, and its verbs with it. The list of verbs in `panel/CONTROL.md` is LAB-16's.
