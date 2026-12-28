# PWR-15 — A board with a MAX17048 fuel gauge its user wired to free pins reports the cell's voltage and the gauge's charge

## need

Some battery boards have a charger and a cell but no way to measure the cell: the Seeed XIAO 7.5" e-paper panel with an
ESP32-C3 has no divider from the battery to any ADC pin. Users of such a board wire a MAX17048 breakout (Adafruit 5580 and
others) to two free pins to see the battery level. Without a driver the panel reports no battery at all.

## accepts

- the gauge is a `part=` entry `max17048:<sda>.<scl>:0x36:-`, with no values, on the touch pair or a pair of its own pins (HW-172); it serves the power monitor's purpose, so a line names one chip that reads the pack (host test)
- the panel names the chip by VERSION (0x08) reading 0x001_ and reads VCELL (0x02, 78.125 uV a step) and SOC (0x04, its high byte whole percent) as big-endian words; another answer at 0x36 starts no reading (Maxim 19-6171 table 2; host test over a fake gauge)
- nothing is written to the gauge: no quick-start, no model, no alert setting (host test of the bus log)
- a SOC above 100 % reads as 100, so a full cell is not reported as none; one failed read keeps the last, two in a row drop it, as PWR-11 (host test)
- a gauge that does not answer leaves the board as it was without one: no battery reported (host test of the start; code review of `power_monitor_esp.c`)
- `up/power`'s `batt` carries `mv` from VCELL and `pct` from SOC; a reading no cell can give is no battery (PWR-10) (code review)
- the driver and the name are in an image only with `CONFIG_PANEL_POWER_MAX17048`; images that do not set it keep their size (CI's size report)
- on glass, `mv` is within 50 mV of a meter at the cell and `pct` follows a charge and a discharge (tester test; the tolerance is a hypothesis)

## note

2026-12-21: no board file declares this part, since no vendor fits it; a user adds it. Until a class that such a board runs
sets `CONFIG_PANEL_POWER_MAX17048` and the setup-line composer accepts the name, only an image built with the switch reads it.
A MAX17049 answers the same VERSION and reports VCELL per cell, so it reads as one cell of its pair.
