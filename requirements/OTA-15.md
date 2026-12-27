# OTA-15 — A chain-load board replaces the probe in its loader slot with the loader over the network, and no interruption costs it the app

## need

A board flashed with the probe in its loader slot (ota_1) cannot chain-load: CHAIN would boot
the probe with an order pending. The panel installs the loader into that slot itself, from a url,
ordered by the LOADER verb. The probe stays the rescue until the loader replaces it; the slot
counts as written only after a full write and verify; the running slot is never written; otadata
is never touched, so a power cut mid-write leaves the slot empty and the app booting from ota_0.
Decided 2026-10-14. The loader and the panel share one fetch (panel/components/chainload).

## accepts

- LOADER takes the CHAIN grammar with size and sha256 required and src=url only; an order without them, or naming another board, is refused and nothing is written (test_chainload.c)
- the panel writes the loader slot only when it is not the running slot and the running app is not on probation (test_chainload.c)
- an image whose descriptor is not `chainload`, not for this chip, or not the ordered version is refused before anything is erased; the loader refuses a `chainload` image for the app slot the same way (test_chainload.c)
- the image head is written last, after the length and sha256 pass, and the slot is validated (signature included in a signed build) before the panel says it is installed
- CHAIN and the store install refuse while the loader slot holds anything but `chainload`, naming what it holds
- up/device on a chain table says what the loader slot holds, `loader` (chainload, board-probe, empty or the project found) and `loader_version` (test_device_info.py)
- tools/otaflash.py --chain-url sends LOADER first when up/device says board-probe and --loader-url names the loader, and refuses before ordering anything without it
- the same holds on a classic ESP32 4 MB board, whose combined first flash puts the probe in its loader slot (HW-101); in QEMU esp32 LOADER replaces it and a CHAIN update runs through the new loader
- in QEMU, LOADER replaces the probe in ota_1 with otadata unchanged, and a CHAIN update then runs through the new loader
- in QEMU, a power cut mid-LOADER leaves ota_1 without an image, up/device says empty, and the app boots from ota_0
- a boot log from a 4 MB board shows LOADER replacing the probe and a chain update through it

## note

While the write runs the board has no rescue: the probe is erased first and the loader is
valid only at the end. The board-side trigger for a combined first flash (probe in ota_1, app in
ota_0) is up/device's `loader`; tools/otaflash.py reads it.
