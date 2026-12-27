# PLG-11 — The emulator must have a network as well as a display

## need

A capability that cannot be exercised is a capability nobody has tested.
QEMU does not emulate WiFi, but Espressif's build offers the OpenCores
Ethernet MAC on the esp32c3 machine and ESP-IDF has a driver for it, so
user-mode networking gives a real stack with DNS, TCP and genuine TLS
handshakes in the same image that drives the display.

## accepts

- an image brings up an IP address in the emulator
- a plugin completes a request against an endpoint on the host
- the display still works in the same image
- the emulated card drops no frame while a body streams to the host beside the broker link

## note

QEMU's card drops what finds no free receive buffer, and esp-mqtt leaves the
broker when the rest of a message stays away for a second.
`panel/test/qemu_dev_python.py` checks the last line.

The first three are met by the same boot: cap_tcp brings up the
OpenCores MAC and waits for a lease when a set is composed with
PLUG_LINK=openeth, the dlna-renderer set discovers a responder and
fetches the device description that responder named, and the panel is
still rendering while it does. The one thing the emulator cannot give a
plugin is a multicast search, so cap_ssdp's destination is a build-time
choice and LAB-11 records what that does and does not cover.
