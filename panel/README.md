# panel — the application the probe hands a board to

The probe works out what a board is. This is what you run on it afterwards.

It is a separate project on purpose. The probe drives pins it knows nothing
about and asks questions; this drives one known board and asks nothing. Mixing
them would mean shipping the pin-guessing machinery to every panel in the
field, and would mean every change to the demo risked the tool people use to
identify hardware.

## Where the configuration comes from

This app reads the `panelcfg` NVS namespace at boot. What has to be explained
is how anything gets in there, because the obvious answer is wrong.

The obvious answer is that the probe writes it and flashing this app leaves it
alone: NVS is at 0x9000 in both partition tables and an app update does not
touch data partitions. It does not survive. CI publishes **merged** images —
`esptool merge_bin` produces one blob running from offset 0 to the end of the
app with every gap filled `0xFF` — and 0x9000 is in the gap between the
partition table and the app. Writing that blob blanks the store. The installer
offers a full erase on top of it. Three things would all have to hold for the
device to carry its own configuration, and depending on all three is how a
bring-up quietly stops working.

So the browser carries it. The flashing page keeps what the probe emitted,
against the board's own MAC address, flashes this app, and then sends the
configuration back over the console:

    setup mac=C0:4E:.. id=dlc35010r ctrl=ILI9488 bus=i80 w=480 h=320 dw=16 \
          sig=18,48,45,-1,-1,46,-1 data=47,21,.. bgr=1 swap_xy=1 tsda=38 tscl=39

`panel_setup.c` parses that, writes it whole, and restarts into it. `rot=`/`rotm=` (0, 90, 180, 270: shown,
mounted), `rotby=` (auto, controller, cpu, ppa) and `madctl=` (-1, or a byte written to 0x36 at boot) are the
rotation (HW-70); `ROTATE` and `MADCTL` change it live over the control channel (`CONTROL.md`). `pwr=G:L,...`
(1 to 4 GPIO:level pairs, HW-83) names power enables the panel drives and holds from display start, before display
and touch; any other form, or a pin the line gives another role, is refused, and a stored one that does not parse
drives nothing and is reported as `pwr_refused` in the boot's `{"t":"panel"}` line. The line
carries the MAC it was measured on and this board refuses one addressed
somewhere else — a pin map belongs to the board it was measured on, and
writing one board's map into another drives sixteen pins according to a
description of different hardware.

The console also says who this board is, at boot, before anything is driven:

    {"t":"panel","mac":"C0:4E:30:00:8B:00","chip":"ESP32-S3","cfg":"fallback",...}

so the page matches rather than assuming that the device on the port is the one
it just flashed.

**With no stored configuration** the boot stops and says so, and waits 30
seconds for one to arrive before starting the compiled-in board description.
The fallback still exists — a panel on a wall whose store was erased has nobody
to answer and is better off showing something — but it is a real board's pin
map and is a guess on any other board, so it is not reached silently while
somebody is standing by with the right one.

## What it does

- **Wi-Fi that survives a reboot.** Credentials in NVS. With none stored it
  opens on its own screen, works offline, and brings up an access point and a
  one-page form; the on-glass picker is in Settings. After that it connects on
  its own and never asks again.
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
