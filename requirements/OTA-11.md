# OTA-11 — A 4 MB board updates by chain-loading through a loader slot, and no interruption bricks it

## need

A 4 MB board cannot hold two copies of the panel (every 4 MB class image is about 2 MB), so with one factory slot it updates only over USB. PLG-27 measured the way out: one large app slot and a small image that only fetches the next app. The table (`panel/partitions.chain-4mb.csv`) has an `app` slot and a `loader` slot, both OTA subtypes, so otadata alone decides what boots.

The app stores an order in NVS (one string, so a power cut leaves all of it or none), points otadata at the loader and restarts. The order comes from the CHAIN control verb or the store channel. The loader uses the stored Wi-Fi credentials and broker, so one binary per chip serves every board, fetches and verifies the image into the app slot, then points otadata at the app. A failure boots the loader again, which retries.

## accepts

- a panel started by the probe's `boot panel` that stores a `setup` or `wifi` line over the cable confirms its image before the restart, so the restart does not roll back to the probe; a reset before any line still does (`panel/test/qemu_first_flash.py`, esp32 4 MB)
- a 4 MB table with an `app` and a `loader` slot, both OTA subtypes, sums to the part with no overlap
- CHAIN stores the order and restarts into the loader; on a table without a loader slot, or with an empty one, it refuses and stores nothing
- on a chain table the app never writes the loader slot - the MQTT push refuses, and the store install becomes a chain order
- the loader passes the image length to esp_ota_begin, so an oversize image is refused before any erase
- the loader points otadata at the app only after length, sha256 (when ordered), image validation (and signature, in a signed build), project and version all pass
- in QEMU, an app on a chain table hands over to the loader, the loader fetches the ordered image over the network, and the new version boots
- in QEMU, a download cut part-way, and a reset part-way through the write, both end in the loader, which retries and completes
- the loader takes CHAIN on dn/ctrl, so a board stuck in it is repaired remotely
- a board's first move onto the table is a USB flash of bootloader, table, otadata, app and loader; the flashing page writes all five and says the move happens once (test_mksite.py)
- a USB update never writes an app or loader over a board whose own table differs from the build's, in either direction (WEB-4, test_page_update.js)
- on a chain table the store channel installs only from a manifest naming the chain table and a chip; the chip's own manifest is refused before any download (test_store_url.c)
- the classic ESP32 4 MB class (`esp32-4mb`) uses this table, as the C3 and S3 4 MB classes do (HW-101); plugin/targets.json names it
- a board whose table has no loader slot (the classic ESP32's factory-slot table) is never sent the chain-layout image by the store channel or the MQTT push: the manifest names the table and the board refuses before any download; its move is the USB flash of the five parts (test_store_url.c)
- on a chain table an MQTT push is refused and no slot changes (qemu_chainload.py)
- a boot log from a 4 MB board shows the app handing over to the loader and the loader booting the next app

## note

The loader is headless: no LVGL, no display (decided 2026-10-08,
confirmed 2026-10-14). PLG-27's legible progress line (DEV-9) is not met
here. Progress goes to disp/<id>/up/ota.

The split, a 960 KiB loader slot and 312 KiB of storage, was confirmed on
2026-10-14, as was the cost of the move: an installed 4 MB board needs one
USB flash to reach this table. The move keeps NVS (same offset in both
tables); the storage partition starts inside the old one's data, so
PluginFS should find no table and format it (read, not run).

The 4 MB classes publish no OTA manifest yet; a chain board takes a new
app only by a CHAIN order (tools/otaflash.py --chain-url).

A board provisioned with a certificate instead of a password (SEC-10
mTLS) gets no broker session in the loader. It still installs, but cannot report.

The classic ESP32 4 MB class joins it (2026-10-15, HW-101).
