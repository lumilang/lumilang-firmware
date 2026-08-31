# panel — the application the probe hands a board to

The probe works out what a board is. This is what you run on it afterwards.

It is a separate project on purpose. The probe drives pins it knows nothing
about and asks questions; this drives one known board and asks nothing. Mixing
them would mean shipping the pin-guessing machinery to every panel in the
field, and would mean every change to the demo risked the tool people use to
identify hardware.

## Where the configuration comes from

The probe writes what it established into NVS under the `panelcfg` namespace.
This app reads it at boot. Flashing an app does not erase NVS, so the sequence
is: flash the probe, run it once, flash this, and the panel comes up already
knowing its own pin map, colour order, rotation and touch bus.

If NVS holds nothing — a fresh board, or one erased with `erase_flash` — it
falls back to a board compiled in by id, and says so on the console.

## What it does

- **Wi-Fi that survives a reboot.** Credentials in NVS. With none stored it
  brings up an access point and serves a one-page form; after that it connects
  on its own and never asks again.
- **A clock**, set over SNTP once there is a network.
- **A lock screen**, which is what the panel shows when idle.
- **Firmware updates over the air**, pulled from a static URL on GitHub Pages
  when someone presses the button. No server, no broker — a file on a web
  page and a rollback if it does not boot.
