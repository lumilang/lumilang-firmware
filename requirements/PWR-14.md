# PWR-14 — A board whose charger reports on a status pin tells the server whether it charges, is idle or has a fault, in an image that reads the pin only when a board of its class states one

## need

Many battery panels charge through a standalone charger with no bus: a status output that is low while it charges, high
when it is done or has no input, and that blinks when it stops on a fault (BQ25616, BQ25172), or that only says charging
(LGS4056H). A user with such a board wants to see that the panel charges, that it stopped, and that something is wrong,
without opening it. HW-183 lets a board state that pin; nothing read it.

## accepts

- a catalogue entry states `battery.charging` and `battery.external` as `{pin, level}`, the level at which the fact holds, each cited by a `provenance:` block; the harvest validator refuses one uncited or with another level (host test)
- an experimental board file carries them as its battery facts with the citing document on each line, so its setup line carries `bsense=`; an entry stating none carries none (host test)
- the reTerminal Sticky (BQ25616 STAT on GPIO40), the OpenPaper 7 and L (BQ25172 STAT on GPIO23) and the PaperS3 (LGS4056H /CHRG on GPIO4) state their status pin, active low, from the vendor's schematic (catalogue entries)
- the panel reads a `G:L` charging or external fact of `bsense=` as an input, with the chip's pull-up where the fact holds low, in windows of 12 reads 125 ms apart: at boot and every 60 s while awake, on one esp_timer chain and no task (code review)
- a window gives charging, full (not charging, external power in), battery (no external power), idle (not charging, no external pin), external (external power, no status pin) or fault (the status pin changed twice or more); host test over traces from the datasheets' STAT tables
- `up/power`'s `batt` carries `chg` (charging), `ext` (external power) and `fault`, true or false, each only where a pin or a chip (PWR-12, PWR-13) can tell and absent otherwise, beside `mv` and `pct` when a cell was read and alone when none was (host test of the payload, DEV-38)
- a status pin says `fault` only from the first blink on: a pin that never blinked may belong to a charger that cannot signal one (LGS4056H), so nothing is claimed of it (host test)
- a panel that stays awake reports at once when the state changes, never within 10 s of the last report (PWR-8's spacing; host test over a fake clock)
- `g.batt.state` is 2 charging, 3 full, 1 on battery, 4 external or a fault, 0 idle; a board without the pins keeps 1 for a divider and 0 for a monitor (host test)
- the reader is in an image only with `CONFIG_PANEL_CHARGE_STATUS`, off in `panel/sdkconfig.defaults` and on only in a class that carries a board file stating a charger pin (tools/test_boards.py); images of other classes keep their size (CI's size report)
- on glass, the state follows plugging and unplugging a charger, ends at full, and a removed cell reads fault on the BQ25616 (tester test)

## note

2026-12-21: no board file states a charger pin yet; the four boards are catalogue entries whose displays no shipped image
drives, so no shipped image carries the reader. Neither PaperS3's USB_DET (a 5.1 k / 5.1 k divider from USB 5 V gives
about 2.5 V, at the ESP32-S3's 0.75 x VDD input-high threshold) nor the Sticky's PWR_IN_VOLT (its divider not read) is
stated as an external-power pin, so those boards report idle, not full or battery, when they do not charge.
