# PWR-12 — A board with an X-Powers AXP192, AXP202 or AXP2101 reports its battery, charge and USB power, the chip told apart by its identity register

## need

On the M5Stack Core2 (v1.0), Tough and Station the AXP192, and on the LilyGO T-Watch 2019 and 2020 the AXP202, is the
board's charger and power path: it measures the cell, the current in and out, and whether USB is plugged in. On the
Waveshare PhotoPainter (an AXP2101 on V1 boards, the pin-compatible TG28 on V2) and the Core2 v1.1 and CoreS3 the AXP2101
does the same, without a current measurement: a photo frame on a battery is useless if its owner cannot see the charge. Without a
reader such a board reports no battery, and a watch user cannot see the charge or whether it is charging. One Core2 board
id carries an AXP192 (v1.0) or an AXP2101 (v1.1), so the chip must be named by what it answers, not by the board data.

## accepts

- the PMIC is a `part=` entry `axp192:<bus>:<address>:<interrupt>`, `axp202:...` or `axp2101:...` (or its board file's peripheral `driver:` of that name), with no values; each serves the power monitor's purpose, so a line names one meter of the pack (host test)
- each name opens the one reader, which reads the IC type at 0x03: 0x03 is an AXP192, 0x41 an AXP202, 0x4A an AXP2101 or a TG28 (unconfirmed for the TG28); another answer starts no reading, writes nothing and is logged (XPowersLib and M5Unified, MIT: the datasheets omit it; host test over a fake chip)
- battery voltage is 78H/79H (12 bits, 1.1 mV a count); charge current 7AH/7BH (13 bits on the AXP192, 12 on the AXP202) and discharge current 7CH/7DH (13 bits), 0.5 mA a count, `ma` their difference, charging positive (AXP192 datasheet, Chinese edition, and AXP202 datasheet Rev 1.0, 9.7; host test with counts worked out by hand)
- 00H bit 5 is USB (VBUS) present; 01H bit 5 a battery present, bit 6 charging (both datasheets, 9.4; host test)
- `pct` is the AXP202's gauge, B9H bits 6:0, and none at 0x7F or over 100; the AXP192 has no gauge, so its `pct` is the existing curve at its voltage, as PWR-8's monitor (host test)
- the only write is 82H, its bits 7 and 6 (battery voltage and current ADC) set and the others kept, when they are not already set, followed by one 25 Hz sample's wait (40 ms) before the first read; no output, rail or charge setting is written (host test of the bus log)
- AXP2101 and TG28 (datasheets V1.0, 6.13.2): 00H bit 5 is VBUS good, bit 3 a battery; 01H bits 6:5 at 01 charging; voltage 34H bits 5:0 and 35H, 1 mV a count; `pct` A4H, none over 100 or with the gauge off (18H bit 3); no `ma` (host test)
- the AXP2101's only write is 30H bit 0 (battery voltage ADC) set, others kept, when off; no wait, as its datasheet gives no rate (host test)
- one failed read keeps the last reading, two in a row drop it (host test)
- `up/power`'s `batt` carries `mv`, `pct`, `ma`, `chg` for a cell the chip sees at a cell's voltage (PWR-10), and `ext` (USB power, true or false) with any reading, also with no cell (the Tough) (host test of the payload)
- while awake, USB plugged or pulled is news at once, as any charger fact (PWR-14; host test over a fake clock)
- the probe names a part at 0x34 or 0x35 by the same IC type values, 0x4A, 0x03 and 0x41 (probe host case per chip)
- the reader and its three part names are in an image only with `CONFIG_PANEL_POWER_PMIC`, off in `panel/sdkconfig.defaults` and on only in a class that carries a board whose file declares one (tools/test_boards.py); images of other classes keep their size (CI's size report)
- on glass, `mv` is within 50 mV of a meter at the cell, `ma` changes sign when USB is plugged in, `ext` follows the cable, the AXP202 answers at 0x35, and a V2 PhotoPainter's TG28 answers 0x4A (tester test; the tolerance is a hypothesis)

## note

2026-12-21: the AXP2101 (Core2 v1.1, CoreS3, PhotoPainter) is its own row, the TG28 under its identity until a V2 board
shows otherwise. The reader switches no rail; the PhotoPainter's vendor code sets DCDC1 and ALDO1-4 to 3.3 V where they
differ, a 2 A input limit, 500 mA charging and, through XPowersLib, the TS measurement off: its board file decides those. None of these boards has a board file
yet, and on the Core2 and Tough the AXP192 also powers the display and backlight, which this reader does not switch: a board
file for them needs that rail work first. The AXP202 datasheet gives 0x34 as its address; the T-Watch vendor sources use
0x35, which the catalogue keeps.
