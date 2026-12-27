# WEB-24 — The flashing page lists every board on file, and installing one tests its configuration on the probe before the panel starts

## need

A board this tree already describes needs no detection run: the board file is the configuration.
Every install still confirms the chosen settings on the glass before the firmware runs (DEC-136), so the
page writes the probe beside the panel, tests the settings through the probe, and starts the panel after that.

## accepts

- the page lists every board file, active or inert, by name and resolution, with no photos
- choosing an active board the panel image can drive preselects its setup line and that board's manifest; Install on this board writes the first-flash layout (WEB-39), runs the probe with that line, asks about the test pictures, and only after they pass sends `boot panel` and the setup line (test_page_probefirst.js, WEB-105)
- an e-paper board's setup line carries its BUSY pin as the eighth `sig=` value, and the panel reads all eight
- a board the page cannot preselect says why (inert answer key, controller not driven, configuration compiled in) and points to detection
- an unverified board is marked unverified before anything is flashed
- under the list, and in a search that matches nothing, "Can't find your board? Detect it" opens the detect panel (WEB-35); the list itself holds only boards
- the probe's warning says it can drive pins with low current; the safety lines beside it say to power the board from USB only, disconnect external equipment, never flash a board on mains; both show on the detect panel above Start detection
- the board card's Advanced section, closed by default, holds a "Skip board identification" tick box, unticked by default; ticked, the setup line carries `fp=skipped` (and a new install writes NVS `fp/state` `skipped`), so a panel's first boot (HW-51) does not run its electrical fingerprint
- a tooltip on that choice says "While identifying, the board drives its pins with an estimated 0.07 mA for less than 1 ms each. This should have no impact on a display connected only to USB."; it opens on hover, focus and tap, closes on Escape, and describes the box
- no `boot panel` is sent before the test passed: a failed test, a cancelled card or an unplugged board starts no panel and writes nothing more; each drive of pins is asked for first, each erase or write confirmed
- a wrong colour order, inversion or mirrored picture is repaired only by flipping flags of the same setup line, as the fleet API's rule table names them, never a pin; the owner agrees to ask and to test again, then to "We changed {settings}. Keep this?"
- a board the probe cannot test (a bus its hello `draws` lacks, e-paper, no setup line or no probe for its chip; an I/O expander is no reason: test_page_probefirst.js) installs as before, and its card says in English and German that it is checked on the panel after install
- a test that could not run (error, unready or refused map, no driver, no answer in time) says in both languages that nothing is wrong with the board and offers Continue installing, the list or cancel; only a `failed` picture says the test did not pass; the trace records `untestable` or `failed` (test_page_cannot.js)
- that install, in one esptool-js session, erases the chip and writes bootloader, partition table, otadata, app and a page-generated NVS image at the build's `nvs` offset (no setup line follows); it holds what `panel_config_store` writes under `panelcfg`, `wifi/ssid` and `wifi/pass`, byte for byte as nvs_partition_gen.py writes them (`tools/test_page.js`, `tools/testdata/nvs-fixture.bin`)
- "Update the software only" is a button of equal weight to Install, writes no NVS and keeps what the board stored (WEB-4); Install says it replaces everything on the board, settings included; both say so in English and German
- a build whose flasher_args.json marks a part encrypted, or whose partition table has an nvs_keys partition, is offered no new install with settings: the page says why and leaves the update

## note

A probe-first install is one flash and then serial steps; an untestable board's is one flash and nothing after it. A board whose reset line reaches nothing still needs RESET (or a power cycle) to leave the ROM loader.

esp32c3 QEMU (bench build): a generated NVS image passes `nvs_flash_init`, all 64 entries survive the boot, and the log carries no password. No supported build encrypts flash or NVS.

hypothesis: esptool-js 0.6.0 writes the generated NVS part at the `nvs` offset on a real board; seen in the page harness, not on glass.

hypothesis: the probe-first install adds about 20 to 35 s of write time at 115200 baud and the owner's answers; read from the design, not measured, nothing seen on a board.
