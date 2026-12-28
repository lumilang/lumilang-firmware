# OTA-19 — A person's confirmation at the glass ends the probe's handover, so every later reset boots the panel

## need

The probe hands the panel over on probation and the bootloader aborts a pending image at any reset, so a reset before
the panel's own check (60 s of display loop and the update origin answering) boots the probe, whose screen is black.
A person who has confirmed the glass has shown that the image works.

## accepts

- a kept verdict from the corners, a key, a button press or the digits calls `panel_ota_confirm()` (`esp_ota_mark_app_valid_cancel_rollback`) before anything restarts; a bench, a skipped or a reverted verdict does not (host scenario)
- QEMU esp32s3: the probe hands over, the corner taps keep the trial, a restart within 60 s boots the panel; without the taps the same restart boots the probe (`panel/test/qemu_first_flash.py`)

## note

Decided 2026-11-24 by the maintainer. A skipped check (`screen skip`) is nobody's witness and leaves probation as it was. A confirmation that needs no person is OTA-20's.
