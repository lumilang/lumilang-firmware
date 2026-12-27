# HW-1 — Boards are data, not code

## need

One file per physical board under boards/. CI's build matrix, the
flashing page and the manifest all derive from them, so correcting a
board is an edit in one place rather than three that can drift apart.
Fields inferred rather than confirmed are marked unverified, because a
guess that looks like a fact is worse than a stated unknown.

## accepts

- adding a board requires no change outside boards/
- every unconfirmed field is visibly marked as such
- no image carries a default board: a panel with no stored configuration, or one that is incomplete or invalid, is no board, on every chip and in the P4 image too
- such a panel drives no board pin (no display bus or backlight, touch, I2C, io expander, coprocessor reset or GPIO output), starts no Wi-Fi, and takes a setup line on the console for as long as it waits, with no timeout that starts a board
- it prints a `needcfg` line at boot and every 5 s after, saying in words what is missing (no stored configuration, no id, no size, no first signal pin, no pixel clock), so the flashing page and a terminal both see it
- a host test watching each start step shows none runs with no board known and all run, with the stored configuration, for a spi, rgb, dsi, qspi, i80 and e-paper board

## note

Owner decision 2026-10-17: the panel firmware has no compiled-in board configuration. Until then the P4 image started the Waveshare 7B after 30 s with nothing stored, and drove that board's pins on a board that was not that board. Wi-Fi stays off in the unconfigured state: the P4 has no radio of its own, and on the other chips a radio without stored credentials has nothing to join. Not seen on glass; the host spies and the QEMU setup-door runs are the evidence.
