# OTA-21 — An update that crashes in a loop is rolled back, and an install from the page never is

## need

The bootloader rolls an image back only while it is on probation. An update that confirmed, or was kept some other way, and
then resets by panic or watchdog on every boot loops until somebody reflashes it at the cable. An update nobody sits beside
needs its own way out; an install from the page has a person at the board and no earlier image worth returning to.

## accepts

- an update that resets by panic or by the task, interrupt or other watchdog 3 times in a row, with no run of 10 minutes between, is marked invalid and refused, and the image before it boots (`panel/test/qemu_install_final.py` loop; on main it loops)
- a brownout, a power cycle or a restart the panel makes leaves the count as it was, so a weak supply never refuses a good release; the rule is `reset_was_fault()`, which the crash record and the document guard use too (`test_ota_probation.c`, `redcheck_ota_probation.py`)
- a failed LVGL check ends in a panic, so it is recorded, reported and counted as one (`qemu_watchdog.py --only first`)
- the next health says `rolled_back` and `rolled_back_why` (`crash loop`, or `not confirmed in time` for the deadline) (`panel/test/qemu_install_final.py` loop)
- an image the probe handed over stays through the loop and says `crash_loop` in health; it is never sent back to the probe (`qemu_install_final.py` handover loop)
- a deadline rollback on an update whose manifest checks keep failing boots the image before it, and further power cycles do the same (`qemu_install_final.py` failing)
- the count and the stable run are `ota_crashes_after`, `ota_crash_loop` and OTA_STABLE_MS (`panel/test/test_ota_probation.c`)

## note

Decided 2026-11-24 by the maintainer. The count lives in NVS (`ota/crashes`), so it survives the resets it counts; a handover is
marked `ota/hand` at its first frame (OTA-20). A handover that crashes before its first frame is not yet marked and rolls back
to the probe. No recovery screen is drawn; the page's flash is the way out.
