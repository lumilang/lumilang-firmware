# PROV-1 — Network provisioning on the device

## need

Runs before any network exists, so it is local and compiled in; the device can
never be a pure renderer.

Two routes, and which one is the fallback is the point. A board with a working
touchscreen already has an input device attached to it, so the panel asks on
its own glass: the networks it can see, and a keyboard for the password. The
access point with its one page is what remains for a board whose touch does
not work — it asks somebody to leave their own network, join one named after
half a MAC address and type an IP address, and every part of that is somewhere
to get stuck.

Both write the same two keys and restart into them, so neither is a special
case of the other, and a board that has been provisioned once is never asked
again unless somebody says to forget.

## accepts

- a device with no stored credentials can be brought onto a network from the panel
- the networks on offer are the ones the radio can currently see, not a field to type into
- credentials survive a reboot and an application update
- credentials survive the application being re-flashed over USB, unless the operator asks for the board to be erased
- a network with no password does not ask for one
- the setup page's form stores exactly the name (1 to 32 bytes) and password (0 to 64 bytes) it was sent, or nothing: a longer one, a broken or NUL escape or a body longer than the form can be is refused on the page (`panel/test/test_wifi_portal.c`)
- a network that could not be stored is said where it was entered (screen, setup page, console), and the panel neither restarts nor calls it saved (`test_wifi_portal.c`, `test_wifi_picker.c`, `test_setup_door.c`)
- a stored name of 32 bytes and a stored 64-digit key reach the radio whole, from either route (`panel/test/test_wifi_portal.c`)
- the setup page's optional server line (`scheme://login:password@address[:port][/path]`, mqtt or ws), or an install link its script turns into one with the claim after a `#`, goes unread to the composed network plugin, which keeps address, login, secret password and secret claim; one it cannot keep stores nothing, Wi-Fi included (`panel/test/test_wifi_portal.c`, `test_wifi_portal_link.js`)
- scanning never blocks the screen
- a provisioned board can be pointed at a different network without being reflashed
- a board that cannot be provisioned now still reaches its own screens
- a panel with a stored configuration and no Wi-Fi credentials boots to its own configured screen and works offline; the picker opens only when asked (Settings), never first (`panel/test/test_boot_screen.c`)
- the picker's networks, Scan, Not now and password field are key stops and the back key leaves it, so a keys-only panel can join a network or decline
- connection failures are reproducible in the emulator without hardware
- a panel with a key but no certificate shows the code screen (SEC-11) as part of the same setup screen family (`test_lumilang_remote.c`)
- BLE never carries Wi-Fi credentials or `keep` data; the BLE window is SEC-14 and needs a network already (endpoint-list test)

## note

The first accept was untrue: `main.c` drew the picker and `plug_home()` in one breath, and `lumilang_render()` deletes the screen it replaces, so the picker lasted zero frames; the set now gets the screen once credentials exist. A configured panel without credentials used to open on the picker, a dead end on a board with keys only; it now opens on its own screen. The `harness.py os` doubled radio answers most of the emulator accept; QEMU models no radio. USB re-flash survival was added after a hit (WEB-4). An unclaimed panel on Wi-Fi can be claimed over the LAN (PROV-2, SEC-15); Improv Serial is optional.
