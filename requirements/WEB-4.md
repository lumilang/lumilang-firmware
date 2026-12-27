# WEB-4 — A flash writes what the image contains, and nothing between

## need

Flashing a panel over USB erased its Wi-Fi credentials, so every update meant
provisioning again. The storage was fine (PROV-1); the artefact was not:
`esptool merge_bin` makes one blob from offset 0 with every gap filled 0xFF,
and `nvs` lives at 0x9000 in a gap, where 0xFF is what erased flash reads as.
Writing the published image from offset 0 blanked NVS as arithmetic.

So the USB image is published as its parts, each written at the offset the
build named; the gaps are not written, and a re-flash keeps NVS. Three checks
follow: `otadata` is written on every flash: fresh, it is 0xFF and sends the
bootloader to ota_0, so a board on ota_1 would keep running ota_1 and the
flash would look like it did nothing. And a wipe stays available and
deliberate. Offsets are read from `flasher_args.json` and the partition table,
not copied a third time.

## accepts

- the panel's USB image is published as its own parts at their own offsets, not as one blob from offset 0
- the offsets come from the build's own flasher_args.json, not from a copy of the partition layout kept beside it
- no part of a published flash covers the nvs partition of the table published with it, and a manifest that would is refused rather than served
- every published flash writes otadata, and one that does not is refused
- a blank board still comes up from a first flash, with the flash mode, size and frequency the merged image carried
- Wi-Fi credentials and the probe's handoff survive a re-flash of the application over USB
- erasing the board is still offered, and remains a choice the operator makes rather than a consequence of flashing
- a part named by flasher_args.json but not published beside it is refused rather than served as a manifest that cannot boot
- a new install, the one flash that writes nvs on purpose, is built in the page from a published manifest: it erases the chip first and adds an NVS image generated in that tab at the `nvs` offset of the build's own partition table; no published manifest gains an nvs part (`tools/test_page.js`, `tools/test_mksite.py`)
- an update over USB writes only an application slot and otadata, never a merged image from 0x0 and never a chip erase; a write overlapping NVS, an NVS-key partition, storage or pluginstore of the build's partition table, or a build without one, is refused with a plain reason and writes nothing (`tools/test_page_update.js`, every panel partition table)
- an update first reads the board's own partition table and compares every entry's type, subtype, offset and size with the build's; a different or unreadable table writes nothing and offers one full install, saying it replaces the settings, in English and German (`tools/test_page_update.js`; unverified on a board)
- Install, which erases the chip, and the probe written alone (WEB-39) are the only writes that replace the board's settings, and each says so on its own control in English and German
- the board card carries no paragraph of its own for one chip family; what installing does to the board is stated on the controls above, and the removed P4 text stays removed (`tools/test_page_strings.js`)
- a merged panel image is published only when a board file's install steps name it; every other panel image is its parts, and a re-run of `tools/mksite.py` removes the generated files it no longer writes (`tools/test_mksite.py`)

## note

The cheaper explanation was tested first: in esp-web-tools 10.4.0
`new_install_prompt_erase` has an inverted sense (omitted means an
unconditional chip erase; set, as both manifests do, an unticked checkbox),
and the wipe reproduces with nothing ticked, so the padding is the cause. Both
sequences were run against a real panel build into a flash image seeded by
ESP-IDF's `nvs_partition_gen.py` and read back by `nvs_tool.py`: the merged
blob at offset 0 left the partition empty; the four parts left it
byte-identical with `wifi/ssid`, `wifi/pass` and the probe's `panelcfg` still
parsing. `tools/test_mksite.py` reduces that to something CI can run without
ESP-IDF and asserts the old shape destroys what the new keeps. The probe's
image is deliberately left merged: it is the first thing on a board, nothing
is worth keeping, and bring-up wants a clean start.

