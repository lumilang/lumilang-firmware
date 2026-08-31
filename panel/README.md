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

## Scope: this is the slim version

The update path is deliberately the smallest thing that proves the idea, and
the parts that are missing are missing on purpose:

| built now | deferred to OTA-2 |
| --- | --- |
| a manifest with a version, fetched once a minute | image signatures verified against a key on the device |
| TLS against the certificate bundle | refusing an image older than the running one |
| two app slots and automatic rollback | a health check that tests the device is doing its job, not just that it booted |
| a version the device knows and displays | a documented path for a vendor to use their own key and manifest |

The two columns are not the same size by accident. What is built establishes
that a panel can update itself unattended; what is deferred is what makes that
safe to do to somebody else's wall. `requirements.yml` says so in OTA-2, in
those words, so shipping this as-is is a decision rather than an oversight.

Concretely, today a panel trusts that a valid TLS connection to the right host
means the binary is ours. That is true right up until a publishing account is
compromised, at which point every panel installs whatever is there, within a
minute, without asking. Fine for a proof of concept on a desk. Not fine for a
fleet, and the fix is signing, not more TLS.
