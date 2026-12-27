# OTA-8 — An image leaves alpha only after every board type in the release has run it on glass

## need

QEMU cannot see display timing, DMA or the real bootloader, and every
display failure of 2026-09-02/03 was invisible below glass (#105).
Checks and rig: docs/infrastructure/ota-channels.md.

## accepts

- a promotion out of alpha cannot merge without a passing `hil/<board>` check for that image's digest on every board in its manifest's `boards`
- the check fails, with the reason, on each of boot, a camera-compared draw of the test document, a synthetic TAP, broker presence, the board's heap floor, a panic or watchdog reset within a 30-minute soak, a missing confirm, a missed rollback after a UART-only skip-confirm, and a tampered image installing
- a board type with no rig online fails its check rather than skipping it, and leaves only by a visible removal from `boards` in the promotion
