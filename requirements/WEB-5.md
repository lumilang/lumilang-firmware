# WEB-5 — The flashing page survives losing the port, without a reload

## need

A board bring-up is an hour of questions, answers and a transcript, and the port dropping used to end the session: the page latched "the probe is gone" and only a reload recovered, discarding the transcript. Three ways it goes: the cable coming out revokes the port and raises `disconnect`; a board resetting on the chip's own USB peripheral re-enumerates with nothing revoked and no event; download mode with BOOT held does the first with the chip still on the desk. Only one raises an event, so a failing read is the signal.

Coming back needs no new user gesture, since a granted port stays granted (`getPorts()`), and must not depend on the port being the same object: after re-enumeration the board arrives as a different SerialPort with the same `getInfo()`. What the page shows comes from the probe.

## accepts

- a disconnect and reconnect leaves the page usable with no reload, and with the transcript above it intact
- a read that fails with no `disconnect` event is treated as a disconnect
- the board returning as a different port object with the same `getInfo()` is reattached to
- reattaching needs no new port permission prompt for a port already granted
- the resumed state is whatever the probe's reply to `!sync` says, not the question the page last drew
- no state that means "this board is unreachable" survives the board speaking again
- the connection is reported continuously as connected, reconnecting, lost-and-retrying or gone
