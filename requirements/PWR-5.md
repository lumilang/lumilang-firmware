# PWR-5 — A battery panel updates itself, checks hourly at a wake and never ends on an unconfirmed image

## need

OTA-4 confirms a new image after 60 s of running UI, OTA-3 polls a manifest every minute and a restart ends the lean path, so a panel that sleeps would roll back unconfirmed, re-fetch a refused image at every wake or drain its cell waiting. A battery panel on a 16 MB two-slot table must still update itself, cheaply, without a person.

## accepts

- the update check runs at a wake when the last check is more than an hour old (configurable, independent of the check-in interval) and not at a wake that comes sooner; it compares the retained `dn/lumilang/rev` or manifest hash before any download (host test)
- a transfer holds a lease of 5 minutes with a 2 minute progress watchdog, draws no glass frame and is not resumable; a cut transfer leaves the running image untouched (a real build; the lease rule has no host test)
- a new image stays awake and confirms after one complete cycle that reached the update source; unconfirmed after 10 minutes it rolls back on purpose (a real build only: QEMU never compiles the sleep code and a rollback needs a board)
- the refused version and a try count are kept in NVS, not RTC; a version that failed three tries (rollback or failed install) is not fetched again, and a failing check backs off (host test of the back-off and the tries; the NVS memory is a real build only)
- a rest reading below 30 % skips the check and refuses the download, and one more reading half way through a transfer stops it below the floor (host test of the check rule; the reading itself needs a board)
- the RTC record carries a version, so a changed layout means a first wake with a full refresh (host test)
- a panel on a chain table does not sleep or update on battery, and the app refuses the chain order below the battery floor (OTA-11)

## note

2026-10-16: the maintainer decided that battery boards update themselves, hourly and by their own check, and that rollback after 10 minutes is intentional. The study is reports/epaper-battery/ota-compat.md; the changes it lists are the accepts added to OTA-3, OTA-4, OTA-6, OTA-9, OTA-14, DEV-27, HW-106, UI-13 and UI-97. DEV-14 stays dev only. Slice 6.

2026-10-17: slice 6 builds the check, the lease, the confirm and the rollback in `power_sleep.c` and `panel_ota.c`; the sleeper has no separate lean path, so the ordinary loop feeds the watchdog. Not built: the `hold` request, the setup-screen lease (HW-106), a queued restart (OTA-6), and the loader's bounded retries (OTA-11). Nothing has run on a board.
