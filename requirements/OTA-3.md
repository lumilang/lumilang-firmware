# OTA-3 — A panel keeps itself current, unattended

## need

A wall-mounted panel is not somewhere anyone goes to press a button, so
it has to know what firmware it is running, notice when a newer one is
published, and install it without being asked. Checking is a manifest
fetch about once an hour, at a moment each panel draws for itself so a
fleet never asks at once, and an unchanged manifest costs a reply with no
body; the version in it is compared against the running image's own, and
a difference is acted on rather than reported. The
panel says on screen what it is doing, because a display that reboots
by itself mid-afternoon otherwise looks broken.

## accepts

- the running firmware version is readable on the device and on screen, and Settings says how the last check ended: up to
  date, no firmware for this chip, a USB flash needed, no answer, held, or refused with its reason, and whether it is
  tried again (`panel/test/test_ota_receive.c`, `settings-source.yml`)
- an always-awake panel checks the manifest a minute after the network first comes up, again at a point in the following hour drawn fresh each boot, then hourly (host test with a fake clock: the boot check, the interval, the spread of 1,000 boots over the hour)
- an unattended check sends the ETag of the last manifest it found nothing to install from and takes a 304 as that same verdict; it sends none after a hold is released or after the panel follows another channel (host test with a fake HTTP; QEMU against a local static server)
- a check that does not reach the update page waits 2 minutes before the next, doubling with each failure in a row up to 8 hours, but every minute while the running image is on probation (OTA-4 keeps it only once the origin answers); one that reaches it returns to the hourly rhythm (host test)
- a person's check and a server's `dn/ota` trigger fetch at once and unconditionally, and following another channel checks it at once
- a due check after the first one that reached the page waits a minute at a time, 5 at most, while Settings is up (a
  TLS session beside it left the sheet no memory to redraw); it never waits on probation, after a person switched what is
  followed, or for low memory, and a person's check never waits (`test_ota_rhythm.c`)
- a manifest naming a different version installs it with no interaction
- a panel its server says it manages (OTA-24) makes no store check, unattended or by a person, until the server clears
  that word or a boot's broker session has not delivered it; OTA-23's receive-only boot keeps the word of the boot
  before it (`panel/test/test_ota_receive.c`, `plugin/plugins/mqtt-link/test_mqtt_link_update.c`, QEMU `panel/test/qemu_ota_offer.py`)
- updates come from one source, chosen in Settings' Updates from row or a setup line's `updates=` (NVS `ota/src`):
  lumilang (the firmware site, the default), server (OTA-24's signed offer) or off (`test_setup_door.c`)
- only the firmware site is asked unattended; off refuses a server's offer; a person's check asks the site unless
  updates come from the server (`test_ota_rhythm.c`, `settings-source.yml`)
- off still asks the site to finish a person's own install: an unconfirmed image (OTA-4) or a boot that only receives it
  (OTA-23), and then installs no other version (`test_ota_rhythm.c`)
- while updates come from the server a channel switch is refused, and off or server refuse a plugin set, with the reason
- returning to the firmware site follows the channel chosen before (OTA-18); while OTA-24's word holds the row says "server decides"
- an unreachable update page is logged on entering and leaving that state, not at every check: a failed check sends one
  request and logs no other line of its own, and a week with no route sends at most 30 (host test)
- a check costs only the manifest - no image is fetched to compare
- a manifest naming a set built for a different chip than the one running is refused before anything is downloaded, and the refusal is logged - not installed, and not silently reverted after a reboot nobody watched
- a sleeping battery panel checks the manifest when the last check is an hour old (configurable), each failed check doubling the wait up to a day; an always-awake panel keeps its hourly rhythm (host test of the due rule)

## note

2026-10-21: hourly, at a phase drawn per boot, with a conditional request, instead of once a minute: for a fleet
the minute would soon meet GitHub Pages' 100 GB soft limit; Pages answers
`If-None-Match` with 304 (checked 2026-10-21). A failed download is retried at the next hourly check.

2026-12-24: the maintainer decided that a panel its server manages takes updates only from that server (OTA-24); a panel no
server manages checks the store.

2026-12-25: the maintainer decided that a panel has one configured update source: lumilang.ai (the default for now), its
server (the Home Assistant integration will ship firmware in step with its own version) or off, in Settings and on the
setup line; the release or development channel stays a separate choice that applies to lumilang.ai only.
