# DEV-59 — An agent saves a development panel's screen as a picture over the broker

## need

An agent that builds or debugs on a board cannot see what the panel draws, so a rendering fault stays unseen until a person looks. It needs two pictures, from a development image only: what the panel handed its display, where a drawing race or a missed redraw shows, and the screen drawn again, which costs no screen's worth of memory. The capture serves this debugging alone, so it is read over the broker and the MCP server offers no tool for it.

## accepts

- one command, `debug/framebench/screenshot.py BOARD OUT.png` of the private framebench module, writes a PNG at the panel's announced size through the broker and names its source; the MCP server has no tool that returns a panel's screen
- only an image linking MEA-17's module in its current version gives a picture; one without it, or with an older module, is refused by name and nothing is written (host test)
- `--source shown` gives what the panel handed its display and `--source redraw` the screen drawn again; without it the frame buffer where the panel keeps one, else a redraw; a byte-swapped or grey panel's colours are the screen's (host test)
- a partial-buffer panel keeps what it showed only from `--record on` until `--record off` or a restart; `shown` outside that, and recording without PSRAM, are refused by name [QEMU]
- a screen with a camera or video picture is refused and nothing is written (host test of the command; MEA-17's refusal [QEMU])
- the command sends `ALIVE` and `BAND` lines only, so it starts no DEV-41 control period, and writes nothing to the board
- the PNG equals the emulated screen above the console strip: esp32s3 with direct and with partial buffers, esp32c3 (no PSRAM) with partial buffers [QEMU]
- hypothesis: on a physical panel either picture arrives whole over the broker, and recording what was shown leaves it usable (glass)

## note

`redraw` shows what the panel should be showing; `shown` shows what drawing really produced, so a difference is a fault. On partial buffers `shown` costs PSRAM of one screen and a copy of each flushed band while recording. Neither sees a fault past the display driver's flush: a lost transfer, a buffer read while it is redrawn, or the controller's own memory.
