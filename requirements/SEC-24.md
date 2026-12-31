# SEC-24 — No line a firmware prints, no log it sends and no test fixture holds a MAC, an IP address or a Wi-Fi password

## need

A MAC is identity, and the maintainer decided on 2026-10-14 that the fingerprint never
tracks: the device id is the identifier. A line a firmware prints is captured by the
page, uploaded for support and kept, and a log line reaches the broker, so a MAC, an
IP address or a Wi-Fi password in one is a leak by design. The probe's `board`
line and the panel's `panel`, `setup` and `needcfg` lines printed the MAC.

## accepts

- the probe's `board`, `identify`, `hello`, `efuse` and `fingerprint` lines, run on the host build, match no MAC (six hex pairs joined by `:` or `-`), and the backtest fails when the board line prints one (`probe/test/host/Makefile`, `backtest`, where a restored MAC print makes it fail)
- every line the panel's serial door prints or sends over MQTT, the `panel` announce and the answers of `setup` (a stored line, a refusal of a `mac=` addressed to another board, a partial change), `id`, `ident` and `help`, matches no MAC (`panel/test/test_setup_door.c`, where a restored MAC print makes it fail)
- the recorded probe consoles and the host captures under `probe/test` (`runs`, `fp_runs`, `lumip_host/captures`) hold no MAC (`probe/test/test_fp_console.py`)
- the install page reads no MAC off a line a firmware prints and addresses its setup line only with the MAC the loader read (WEB-115); the panel accepts one without; `tools/panelsim.js` prints no MAC on the announce, `needcfg` or a stored `setup` answer
- the panel compares `mac=` with its factory address, the one the ROM loader reads, on every chip: also on the ESP32-P4, which has no Wi-Fi address of its own; a board that cannot read its address refuses an addressed line (`panel/test/test_setup_door.c`, `test_addressed`)
- no log line holds an IP address (not yet met: `panel_wifi.c` logs the joined address, and no test reads the logs); passwords are SEC-60's, and a network's name may be printed (owner decision 2026-12-26)

## note

`setup mac=` stays an accepted input and is compared against the board's own MAC, but a
refusal prints neither MAC. The `needcfg` lines and the ESP_LOG lines are checked by
reading the source (`git grep` for MACSTR, esp_read_mac and hex pairs), not by a test.
Readers of the old lines (the page's loop and `setup mac=` lines, `tools/test_page_fp.js`,
the fleet API) move to the device id in their own changes. Supersedes HW-105.
