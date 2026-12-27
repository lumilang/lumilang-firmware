# PRO-6 — Reconnect without human intervention

## need

Displays are wall-mounted and unattended. A dropped link must recover on
its own, with backoff, and the device must resynchronise rather than
assume its screen is still current.

## accepts

- a dropped link recovers without a reboot
- reconnection re-establishes state, not just the socket
