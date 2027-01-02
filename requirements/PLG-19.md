# PLG-19 — A sleeping device is woken by broadcast

## need

A TV or computer in standby has no IP stack awake, so nothing that needs a
connection can switch it on. Its network card still listens for one frame, the
Wake-on-LAN magic packet, sent to everybody on the segment because a sleeping
device answers no ARP. That is a capability of its own (`wol`), so an app
names it in its manifest and a reader sees what it does.

## accepts

- the `wol` capability's manifest names broadcast as what it does, and an app requires it by name
- the packet is six bytes of 0xFF and the MAC sixteen times, 102 bytes, for any MAC (`plugin/test/test_wol_frame.c`)
- it is sent to the broadcast address and, when the device's last address is known, to that address too

## note

The TV remote written in C that this entry also described left the tree on
2027-01-02, after being in no set since 2026-12-25; the capability stays for
apps written in Python. What a host cannot show: whether an access point
passes the broadcast, and whether the device listens in standby.
