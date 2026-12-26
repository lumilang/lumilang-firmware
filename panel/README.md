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
rotation (HW-70); `ROTATE` and `MADCTL` change it live over the control channel (`CONTROL.md`). `tswap_xy=`, `tmirror_x=` and
`tmirror_y=` (0 or 1, HW-191) turn over `swap_xy`, `mirror_x` and `mirror_y` for the touch alone, at every rotation, and ask for the
corner taps: a touch that reads rotated, mirrored or transposed against its picture is set right over the console with no touch, or worked out by the panel from the taps of a touch test (the Settings row "Touch test"). `pwr=G:L,...`
(1 to 4 GPIO:level pairs, HW-83) names power enables the panel drives and holds from display start, before display
and touch; any other form, or a pin the line gives another role, is refused, and a stored one that does not parse
drives nothing and is reported as `pwr_refused` in the boot's `{"t":"panel"}` line. A line that carries
a `mac=` for another board is refused (neither MAC is printed) — a pin map belongs to the board it was measured on, and
writing one board's map into another drives sixteen pins according to a
description of different hardware.

The console also says what this board is, at boot, before anything is driven:

    {"t":"panel","chip":"ESP32-S3","cfg":"none",...}

It names no MAC, and neither does a refusal: a MAC is identity, and the device id is the identifier (SEC-24).

**With no stored configuration**, or one that is incomplete or invalid, no board is
known and none is compiled in: the panel drives no board pin, starts no Wi-Fi, shows
nothing and waits on the console for ever, saying why every 5 s as
`{"t":"needcfg","why":"no stored configuration",...}`. A `setup` line stores a board and restarts into it.
A compiled-in pin map is a real board's, and a guess on any other (HW-1).

## What it does

- **Wi-Fi that survives a reboot.** Credentials in NVS. With none stored it
  opens on its own screen, works offline, and brings up an access point and a
  one-page form; the on-glass picker is in Settings. After that it connects on
  its own and never asks again.
- **A clock**, set over SNTP once there is a network, offered to every app as
  the `time` capability. The faces are the clock app's; the firmware draws
  none, and an idle panel shows the home screen of its set.
- **Firmware updates over the air**, pulled from a static URL on GitHub Pages
  when someone presses the button. No server, no broker — a file on a web
  page and a rollback if it does not boot.

## Scope: this is the slim version

The update path is deliberately the smallest thing that proves the idea, and
the parts that are missing are missing on purpose:

| built now | deferred to OTA-2 |
| --- | --- |
| a manifest with a version, fetched hourly, 304 when unchanged | image signatures verified against a key on the device |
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
