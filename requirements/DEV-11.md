# DEV-11 — MQTT link for real hardware

## need

The emulator has no network, so the shipping transport can only be
compile-verified until boards arrive. It must drop in behind DEV-10's
port without changing anything above it.

## accepts

- the MQTT link satisfies DEV-10's port with no change to the protocol client written above it
- the protocol behaves identically over serial and over MQTT

## note

`link.h`, the header this used to name, lived in `ui-client/` and was
deleted with that tree on 2026-09-04. The `accepts` line names the port
rather than a file now, because DEV-10 is itself `next`: panel has no
device-to-server link behind a port for an MQTT implementation to drop
into yet. What panel does carry over a broker is the *control* channel
(PLG-37, DEV-13), which is a different thing and is already `done`.

The same link also runs over a WebSocket (DEV-30); `ws://` and `wss://` are URI schemes of this link, not a second one.
