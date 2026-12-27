# OTA-17 — The dev update manifest offers each chip its own image

## need

The dev channel is one static file, and it named the S3 image only, so a board of another chip declined
it and could not update over the air. Each chip a build publishes gets its own image under the one
address, and a board of a chip with none is told so plainly. Boards already flashed keep reading the
same top-level fields.

## accepts

- firmware.json keeps the top-level version, url, target and images of one chip (the S3 when published), and lists every other published chip as chips.<chip> with its own version, url and key images (`tools/test_mksite.py`)
- the written manifest stays under the panel's 1023-byte read (`tools/test_mksite.py`)
- a panel takes chips.<its chip> when present, else the top-level image when that names no target or its own, else logs "no image published for '<chip>'" and downloads nothing (`panel/test/test_ota_manifest.c`, a two-chip manifest and a manifest of today's shape)
- each chip's image is version-checked against that chip's own running version, so equal version strings across chips conflict with nothing
- the bootloader's chip check still guards a wrong image (signing is OTA-2's), and the flashing page offers each chip its own parts as before (WEB-4)
- a site whose firmware.json has no entry for a published target with two app slots (targets.json) is not published, by
  name: esp32s3, esp32p4 and esp32p4-rev3 today (`tools/test_sitecheck.py`, `tools/test_mksite.py`)

Not held: a panel of each chip installs a newer release from lumilang.ai; the words a 4 MB image shows, which has no
entry of its own.
