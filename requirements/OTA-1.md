# OTA-1 — Firmware update over the air

## need

The firmware is the part that cannot be changed remotely, which makes it
the part most in need of a remote escape hatch. Two app partitions; the
partition table must be planned before any device ships, because changing
it later is a physical reflash.

Built in panel/. The table is ota_0 and ota_1 with an otadata slot, 3 MB
each on the S3 and 6 MB each on the P4 (`panel/partitions.esp32p4.csv`),
images are pulled from a static manifest over TLS, and the bootloader rolls
back an image that does not confirm itself. What is not built is image
authenticity - see OTA-2 - which is why this is a gap and not done.

## accepts

- a device recovers from a bad firmware without physical access
- the partition table carries two app slots and otadata, fixed before any device ships
- the P4's table holds two 6 MB app slots and a 1 MiB storage partition inside its 16 MB flash window, 64 KiB aligned, with nvs, otadata and phy_init where the S3's are, so a move to it keeps settings; targets.json holds the slot its table has (`tools/test_mksite.py`)
- the P4's manifests (`firmware.json`, a set's channel) name its table, `esp32p4`: a P4 on the S3's table refuses them before any download (OTA-11), one on its own table refuses a manifest naming none, and an S3's name no table (`test_store_url.c`, `tools/test_mksite.py`)
- the P4's first flash is offered for 16 MB only, the probe in ota_1 at 0x620000, and an 8 MB composition is refused (`tools/test_mksite.py`)
- a USB update never writes a P4 over a board whose own table is the S3's, nor the reverse (`tools/test_page_update.js`)

## note

2026-11-05: the maintainer decided to raise the P4 image's room, which a 3 MB slot no longer gave (its image was 3,021,280 bytes
of 3,145,728 in a lab build). The P4 board on the S3's table keeps 3 MB slots and cannot change its table over the air: one
USB first flash writes the table, otadata, panel and probe. nvs keeps its offset and size, so settings survive; storage
moves from 0x620000 to 0xC20000, so PluginFS formats it. Until then it refuses the P4 manifest (OTA-11).
