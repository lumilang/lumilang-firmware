# OTA-13 — A release image chain-loads only from an https url; a broker-topic source exists only in a PANEL_MQTT_OTA build

## need

Decided 2026-10-08: a release image chain-loads only from a url; a dev
image may also take the image from a broker topic.

The topic source is DEV-14's push by another route: an image waiting
as retained chunks on disp/<id>/dn/fw/<n>, its sha256 and size named
in the order. So it gets DEV-14's two gates. First, the build: the
parser, the fetch and the chunk topics compile only with
PANEL_MQTT_OTA, and a release image has no code path to it. Second,
the board: the app and the loader both refuse a topic order on a board
not approved with dn/ota/approve.

A url must be https, unless the bench's compiled-in store origin is
itself http. It must also be under the store's origin or the firmware
site's (store_fw_url_ok). Anyone on the broker can name a url, so the
url is checked, the image is validated, and in a signed build the
signature decides.

## accepts

- a release build refuses src=topic in CHAIN and in the loader, saying why (test_chainload.c, release flavour)
- a release loader image contains no chunk-topic or topic-fetch symbol (tools/chainload.py build checks with nm)
- store_fw_url_ok refuses plaintext, "..", and any origin but the store's and the firmware site's (test_store_url.c)
- a topic order on an unapproved board is refused by the app and by the loader

## note

Debug capabilities stay private: moving the topic source, with DEV-14's
receiver, to the private debug repository is display-fleet#2158. Until then a release image
has neither (the nm check above).
