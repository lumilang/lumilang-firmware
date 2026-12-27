# OTA-22 — A panel an update rolled back boots and runs, and reports the image it left behind

## need

A rollback leaves otadata naming a slot invalid, and from then on every boot looks that slot up to report it. The lookup verifies the whole image,
signature blocks included, which needs far more stack than the system event task has, and the panel made it from the Wi-Fi handler that runs on
that task: the board crashed about four seconds after it joined, on every boot, and neither a power cycle nor a reinstall that kept NVS cleared it.
A rollback is the safety net of an update; it may not be what makes a board unbootable. An event handler is for taking a note and handing the work on.

## accepts

- no function reachable from an esp_event handler or the Wi-Fi callback calls `esp_ota_get_last_invalid_partition` or another image verify; the lookup runs in the `ota_watch` task (`python3 tools/test_event_handlers.py`, which fails on a planted call)
- QEMU esp32s3, signed bench: an update installed over the air, killed unconfirmed and aborted by the bootloader, its connection delivered through the default event loop as on a board; every boot after runs 10 minutes with no panic, and `up/health` carries `rolled_back` with the left-behind version (`panel/test/qemu_rollback_event.py`)
- the same bench on code that looks the slot up in the handler panics on every boot, the `sys_evt` stack canary among them (`qemu_rollback_event.py`)
- the system event task's stack is not grown to make it fit

## note

A bench connection that calls
`on_wifi` from the display task never saw it, because that task's stack is deep enough.
