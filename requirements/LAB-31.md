# LAB-31 — The emulator's console log holds a boot from its first line

## need

`espsim start` ran the guest before anything read its console. The emulated UART drops what is printed while no client is
connected, so on a loaded machine a panel that had started and ran was reported as never started: its `@@READY` line, printed
0.4 s after power-on, was gone and `espsim wait-boot` waited for it until its timeout.

## accepts

- `espsim start` holds the guest until the process that reads its console is connected, and the log begins with the ROM banner: `python3 panel/test/test_espsim_console.py`, whose stand-in guest prints `@@READY` as its first act
- a reader that never connects fails `espsim start` with a message that names it, and leaves no emulator running (same test)
