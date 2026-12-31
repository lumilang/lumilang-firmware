# DEV-13 — The image the fleet follows dials the fleet broker, and CI is what puts the credential in it

## need

The wire DEV-12 built is inert in every shipped image, which suits a bench but
not the board this project owns. A panel installs whatever the manifest names
within a minute of the version string changing, so a hand-built debug image
with the broker compiled in lives until Wi-Fi comes up and is replaced by the
store image. The image a board on a wall keeps is the one CI publishes.

So, for the proof of concept, CI publishes that image with the broker in it:
the shipped set composes mqtt-link, and the workflow hands the log sink and
the transport the same broker and device credential from the Actions secrets.
The credential never enters the tree; a fork without the secrets builds the
inert image with the same set identifier,. The log sink's client identifier
carries a suffix, since two clients on one identity would drop each other.

## accepts

- a paired panel leaves a dial to its server open 15 s and asks again every 1 s for 30 s, then 3, 5, 10 and 20 s, spread by 25 %, so five dials never fit in the server's minute; after a refused login always 20 s (`test_mqtt_link_redial*.c`)
- the paired screen goes 1.3 s after it came up once the server's first design has arrived, else after 4 s (`test_mqtt_link_join.c`)
- the set CI composes and publishes names mqtt-link, and the store's `shipped` row names the same composition, so a panel running the published image sees itself in the store
- with the repository's MQTT secrets present, the published image carries the broker URI and the device credential in both the log sink and mqtt-link; without them the same set identifier is built with both inert
- an empty secret is treated as absent: nothing is compiled in as an empty string that a first-byte check would read as configured
- the log sink and mqtt-link connect with distinct client identifiers, so one device credential holds both sessions at once
- mqtt-link builds without a CA for a plaintext or absent broker URI and still refuses to build for a TLS one
- an emulator image (PANEL_SIM) carries no broker address, whatever the shell that builds it sets, unless PANEL_SIM_BROKER=1 asks for one; plugc refuses an image that does
- no credential appears in the repository; the workflow names the secrets it reads and never echoes their values
- a plugin that needs the network is not dropped for the network being late: started before any interface holds an address, mqtt-link reports started, says it is waiting in the settings sheet and on the console, and connects on its own once an address arrives; only a stack that will not start at all is refused
- the MQTT client's own input and output buffers are sized from what this transport carries - one control line inbound, one CONNECT outbound - rather than left on esp-mqtt's own default, and a build whose credential would not fit the outbound one fails to build rather than failing to connect
- a message too large for the input buffer is refused whole: esp-mqtt delivers it as several events, and mqtt-link answers the first and drops the rest rather than parsing each piece as a command

## note

Decided 2026-09-03, proof-of-concept marker accepted by the maintainer: plaintext
transport and a device password inside the published binary, the broker port
treated as open; the concern is port scans and attacks, not long-term leaks. A
password in a binary on a public Pages site is a password published; what
bounds it is the broker confining that identity (a debug account) to write `disp/<id>/up/#` and
read `dn/#`. The provisional block makes this a decision to take again. Retaken 2026-12-25: no published image carries either (DEV-14). The
store manifest moved to 0.1.0+275d0d86. Same day: `CONFIG_ESP_PHY_DEBUG=y`
added so the PLL-track mitigation takes effect (a link-time claim, not
booted), and `MQTT_LINK_LINE_MAX` cut to 512, saving 21,400 B. Open:
esp-mqtt's buffers and task stack in PSRAM are the largest lever left, but
riskier and need a board boot.
