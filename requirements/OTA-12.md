# OTA-12 — The chain loader fits a 960 KiB slot with at least 64 KiB to spare on every chip

## need

A 4 MB board's loader slot was set at 700-1000 KB (2026-10-08). The loader
carries Wi-Fi, TLS, MQTT, HTTPS, the OTA write and its verification, but no
LVGL and no display. Inside that range the slot is 0xF0000 (960 KiB). A
loader that outgrows its slot means a USB visit to every board, so the
budget is the slot less 64 KiB: 917,504 bytes.

A signed image is padded to a 64 KiB step and gains a 4 KiB signature
sector, so it grows in whole steps: the c3's 794,528-byte image signs to
856,064 bytes, and one byte past 851,968 would sign to 921,600, over the
budget. So the image itself is held 16 KiB below that step, at 835,584
bytes.

The app slot gets the rest of the part: 0x2B0000, 2,818,048 bytes.

## accepts

- tools/chainload.py build refuses a loader larger than 917,504 bytes, for every chip it builds
- tools/chainload.py build refuses a loader image (signature padding excluded) over 835,584 bytes, 16 KiB below the size where signing adds a 64 KiB step
- the loader links no LVGL and no display driver

## note

Measured 2026-10-14 in a lab, IDF as pinned, the c3 and s3 signed with a
throwaway RSA-3072 key (the classic esp32 is not signed, plugc
SIGN_CHIPS). Loader, release flavour: esp32c3 856,064 bytes signed
(image 794,528, 41,056 under the guard), esp32s3 790,528 signed, esp32
751,296. The c3 dev flavour, with the topic path: 856,064 signed (image
796,256). The levers already pulled are -Os, the WARN log level and no
SoftAP.

Class apps (launcher lumilang-remote mqtt-link, dev flavour, signed where
plugc signs): esp32c3-4mb 2,297,856 bytes (520,192 spare in the app
slot), esp32s3-4mb 2,560,000 (258,048 spare). esp32-4mb
chain-loads from 2026-10-15 (HW-101): its 2,136,720-byte app fits the
2,818,048-byte app slot with 681,328 spare; its loader is 748,416 bytes
(750,112 dev), unsigned.
