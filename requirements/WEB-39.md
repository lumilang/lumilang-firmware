# WEB-39 — One USB flash from the install page writes the probe and the panel, laid out by the flash size the page measures

## need

A board needed two USB flashes, the probe then the panel. The ROM loader reads the flash chip's own ID before anything is written, so one flash writes both, laid out for the measured flash.

## accepts

- before writing, the page reads the flash ID through the ROM loader and, with an eFuse flash capacity, uses the smaller of the two when they disagree and says so (test_page.js)
- a 4 MB flash gets the chain table (OTA-11) with the panel in `app` (ota_0) and the probe in `loader` (ota_1); 8 MB and up get the A/B table with the probe in ota_1, its bootloader header set to the measured size when that is below the build's (test_mksite.py)
- the first flash writes bootloader, table, otadata selecting ota_1, the panel and the probe, `nvs` only for the ticked boxes (WEB-57), never `storage`; a chip or flash with no combined build gets the probe alone, and the page says which it wrote, in English and German
- the probe alone replaces everything on the board, settings included, and the detect panel and the line the page prints say so in English and German
- the probe's `boot panel` points otadata at ota_0 and restarts; with no valid panel in ota_0 it refuses and keeps running
- after a flash the page opens the port now listed, never the old object, and sends no reset to a native-USB Espressif chip the flasher just reset; a silent board or absent port gets a card offering "Unplug the cable and plug it back in" and "Choose another port"; no port call holds the page (test_page_handover.js)
- after a flash that wrote the panel beside the probe the button says Apply the settings (English and German), and the press sends `boot panel` and a setup line without Wi-Fi (WEB-57); after a probe-only flash it says Install and writes the panel in a second write; a board picked needing another image is told it is written again (test_page_fp.js)
- a board picked from the list is installed by the same first flash, then tested before `boot panel` (WEB-24); on an ESP32-S3 the page also reads the eFuse PSRAM capacity (8 MB: octal, 2 MB: quad)
- the panel image is the largest of the board's chip whose flash header fits the measured flash and whose PSRAM modes include the measured one (HW-94), else the board file's `mcu.image_class`; the board file's flash and the 4 MB assumption decide only when nothing could be measured (test_page.js)
- before any erase or write the page says the chip, the flash and whether the board's saved settings are kept, erased or replaced, and starts nothing until Use this board is pressed; Not this board writes nothing; a retry in the same confirmed run does not ask again (test_page_gate.js)
- a board picked from the list needs no such question when its chip matches and its flash holds the image class: Install states the settings' fate and, for a probe-alone chip, the two writes; a smaller flash asks with Use it anyway (DEC-145, test_page_gate.js)
- firmware downloads in the background once a board is chosen or detected; Use this board is asked at once, the install waits for missing parts; a part is size-checked before any erase, a failed one retried with backoff (Retry-After wins), then told with Try again (test_page_prefetch.js)
- a part whose sha256 differs from its manifest's is refused before writing (test_page_prefetch.js); lumilang.ai's page holds release images and probes alone, no dev build, broker or debug credential (`releasecheck.py served`); main publishes it as release `install-<run>` with every published class (`--every-image`)
- an install erases no whole chip: every data partition of the build's table that no part covers is written blank in the same write, no app slot is; a build with no table, or a part covering a data partition in part, erases the chip (test_page_gate.js)
- a failed write leaves the stub running and the retry writes with its commands (test_page.js); in QEMU (tools/firstflash.py), the image boots the probe, `boot panel` boots the panel, and a reset before the panel confirms itself boots the probe again (panel/test/qemu_first_flash.py)
- a boot log from a 4 MB and an 8 MB board shows that sequence after a flash from the page

## note

The probe alone, in two writes on one confirmation (DEC-145), remains where no combined build exists.

Over 32 MB a run is refused.

hypothesis: an ESP32-S3's eFuse PSRAM capacity reads 1 on an 8 MB octal part and 2 on a 2 MB quad one; from esptool's source, not seen on a board.

hypothesis: a board whose reset lines do not reach the chip keeps the stub after a failed write; from esptool-js 0.6.0, not seen on a board.

hypothesis: a native-USB chip's old port can die after a reset with no event, leaving a call pending; seen on no board.
