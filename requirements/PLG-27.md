# PLG-27 — One large app slot and a small staging image, on the 4 MB board

## need

A 4 MB board spends half its flash on a slot empty except during an update,
and what is left does not hold a product: linked on 2026-09-01, the
application is 1.58 MB against a 2.03 MB slot, leaving a 449 KB plugin budget,
two thirds of it taken by the WASM runtime (PLG-12). Such a board has only
PLG-1's composed fallback.

So the table becomes one large slot carrying the product and one small slot
carrying a staging image that only brings the board up, says what it is doing,
fetches an image over TLS and writes the other slot. The large slot is 3.2 MB,
with a 1.6 MB plugin budget. Neither is a factory partition (the OTA API
refuses to write one); both are OTA subtypes, so each can write the other and
a panel is never bricked. Rollback and delta OTA are given up.

## accepts

- panel builds for a 4 MB part with one large app slot and one small one
- the composer's budget for that target matches the table that ships
- the staging image fits the small slot with headroom, and draws a legible progress line the whole time it works
- the slot an image is written to is chosen by size and by not being the running one, never by esp_ota_get_next_update_partition
- a corrupt or half-written image in either slot boots the other without a site visit
- an image too large for the slot it is offered is refused before any of that slot is erased

## note

Now the enabler of PLG-1's path for small boards (issue #25 holds the
factory-partition and two-stage flasher work). The staging image is 665,920 B
with TLS kept and is not built on LVGL: a direct blit costs 22 KB, a trimmed
LVGL 166 KB. The network floor is about 511 KB without TLS. Checked against
ESP-IDF 5.5 source: the next-update lookup never reads slot size, so the
length must be passed to `esp_ota_begin`, which otherwise erases the recovery
image before it discovers an overrun; and the bootloader tries slots backwards
then forwards, so no factory slot is needed. The page writes the table and
staging image; the staging image pulls the product. Reopen if the OTA API
accepts a factory slot.

2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
