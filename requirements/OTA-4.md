# OTA-4 — No update failure may require hands on the device

## need

A panel is on a wall. The cost of a bad update is whether somebody must take it down, paid by whoever owns the wall, not whoever shipped the image. OTA-2 covers a genuine image and a crashing one undone; this asks whether the update path can reach any state needing physical access to recover.

A crash is the easy case: the bootloader keeps an image on probation. The real brick boots: an image that draws a screen, marks itself valid and cannot reach the network is permanent, since no update can arrive. So probation must test not "did it start" but "can it still be updated": an image that got an address but cannot reach its update origin is that brick.

The bootloader and partition table have no second copy; an interrupted write leaves a device that does not boot. They are not updated over the air.

## accepts

- an image is confirmed only once the UI loop has run a minute and either the update origin it follows has answered or a broker session was accepted (OTA-20), not when the network gives it an address
- an image that cannot demonstrate it is not confirmed, and on any panel an image unconfirmed after 10 minutes is rolled back on purpose
- a board with nothing to connect to is not refused by a check it cannot pass
- a panel whose display does not start stays reachable: it tries the display over three starts, then joins the network, takes updates and answers its console without it, and tries again at the next restart; an update whose display does not start is not kept after its first minute, whatever else answers, and the image before it boots, while one installed at a cable stays, so a corrected setup line can follow (`panel/test/qemu_install_final.py --only dark darkhand`, QEMU esp32s3; `panel/test/test_board_unset.c`, `panel/test/test_ota_probation.c`, `qemu_watchdog.py --only display`)
- how long a healthy start takes never counts against an image: only a try that failed in the display's own start or first screen counts, and a start may take five minutes (same tests)
- no over-the-air path writes the bootloader or the partition table; a host check of every flash-write call site fails otherwise
- an interrupted or truncated download leaves the running image untouched, by construction rather than by cleanup
- the state after any single failure is reachable without physical access to the device
- how far the rollback reaches is stated, including that it is one image deep
- a version that failed three tries (rollback or failed install) is not fetched again while a manifest names it, and one rollback refuses nothing; tries and refusal live in NVS, and up/health carries the last rolled-back version as `rolled_back` (host model with a power cut at each step, QEMU esp32s3 run)
- on a sleeping panel the new image confirms only after one complete wake cycle that also reached the update source
- the release signing key has an offline copy before any board outside the bench trusts it
- the dev `firmware.json` names the chip its image is built for (`target`), so a board of another chip declines it at the manifest, downloads nothing and refuses nothing (`tools/test_mksite.py`)

## note

The health check is the update origin answering, a broker session accepted (OTA-20), or no credentials to
answer with (DEC-187, 2026-10-21): a router outage longer than the 10
minutes rolls a good image back and costs one of its three tries. One
image is all the rollback reaches: a second bad image on top of a first
has nowhere to go. The bootloader and the partition table stay single
copies because nothing updates them; tools/test_ota_writes.py fails on a
raw flash write, a partition looked up by any type but app or data or
built by hand, an OTA final-partition redirect, or an sdkconfig allowing writes there.
