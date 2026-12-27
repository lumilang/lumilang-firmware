# LAB-9 — The emulator must not misrepresent device timing

## need

The QEMU panel driver blocks the guest until the host display refreshes,
which distorts anything depending on the main loop — input sampling most
of all. Real silicon hands the buffer to DMA and returns.

## accepts

- a full-screen redraw costs under 15 ms at 320x240
- presenting a frame does not block the main loop
