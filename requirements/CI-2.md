# CI-2 — Flash from a browser, with no toolchain

## need

Trying a board should not require installing esptool, a serial driver or
an IDE. Chrome and Edge can drive the board over Web Serial; the page
detects which chip is attached and sends the matching image.

## accepts

- a board can be flashed from a browser with nothing installed
- the probe's output is readable in the same page
- one button serves every board, whatever its silicon
