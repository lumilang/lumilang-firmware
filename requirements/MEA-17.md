# MEA-17 — A lab board streams a checksum of each band it flushes and hands over one band's pixels on request

## need

Text vanished from a board's screen after rapid scene switches and nobody could see the frame the board
had drawn. A lab board has to say, cheaply and all the time, what it drew band by band, and give up the
pixels asked for, so a host can compare the two without a camera. Both what was handed to the display and
a fresh drawing of it are needed: only their difference tells a drawing fault from a wrong document.

## accepts

- after `BAND ON`, and not before it, a lab image built with the render-check module prints one `@@BAND {"f","x1","y1","x2","y2","crc","last"}` line on up/ctrl per flushed band: `f` counts frames, `last` marks a frame's last band, `crc` is the FNV-1a of its rows as LVGL holds them, before any swap or turn of the port (the frame bench's `px.crc` function)
- the verb `BAND PULL x1 y1 x2 y2 [SHOWN|REDRAW]` answers `@@BANDDATA` run-length coded base64 chunks (768 coded bytes at most) and a `@@BANDEND` with `raw`, `coded`, `chunks`, `crc`, `swapped` and `source`; over 512 KiB raw, or 32 KiB coded (8 KiB without PSRAM), it refuses by name with no data line, and the host tool pulls halves
- `REDRAW` draws the rectangle again in every buffer setup and codes each row as it is drawn, so it holds no screen-sized buffer; unchanged pixels carry the streamed crc, and without PSRAM a whole screen arrives over the broker [QEMU esp32s3 partial and direct, esp32c3 partial]
- `SHOWN` answers what the display was handed: from the frame buffer where there is one (full, direct), else from a PSRAM mirror of one screen that `BAND MIRROR ON` fills by a redraw and each flush keeps until `BAND MIRROR OFF`; without it `SHOWN` is refused by name [QEMU]
- with neither word the module answers from the frame buffer where the display keeps one and redraws where it does not, source `buffer` or `rerender` [QEMU]
- where a changed record's redraw is left out, `SHOWN` holds the old pixels, as the emulated screen does, and `REDRAW` the new ones [QEMU]
- `BAND PULL` answers once the panel is at rest and refuses, in every kind, a screen holding a `live:` source; a frame with one frees the mirror before any pull can answer; the module's mark number 3 says it knows both kinds [QEMU]
- without a mirror the module holds under 512 B of internal heap while idle; a pull holds its coded answer, in PSRAM or without it in at most 10 KiB of heap, for that request alone; nothing is written to flash, NVS or a retained topic
- the module is linked only by the PANEL_FRAMEBENCH switch of MEA-12 and carries its mark `framebench-module`; an image built with the switch unset equals the image built before this change in text, data, bss and md5 [chip]

## note

Module: private-devtools/debug/framebench/rendercheck.c in lumilang/private-devtools. The stream shares the control
channel's reply topic; no new topic is composed into any image.
