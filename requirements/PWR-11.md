# PWR-11 — A board with a BQ27220 or BQ27427 fuel gauge reports its pack's voltage and the gauge's own charge, in an image that carries the gauge only when a board of its class declares one

## need

Some battery boards measure the cell with a fuel gauge instead of a divider on an ADC pin: the reTerminal Sticky, the
reTerminal D1001 from hardware V2.0 and the LilyGO T5 S3 Pro (BQ27220), and the TRMNL X (BQ27427). Without a driver such a board reports no battery at all. A gauge counts the charge
in and out, so its state of charge is better than a voltage curve, and the user sees a true level.

## accepts

- the gauge is a `part=` entry `bq27220:touch:0x55:-` or `bq27427:touch:0x55:-` (or its board file's peripheral `driver:`), with no values; it serves the power monitor's purpose, so a line names one chip that reads the pack (host test)
- one code path serves both chips; a table row holds what differs: where the device type answers, Voltage() and StateOfCharge() (host test runs every check on each row)
- the panel names the chip before it reads it: subcommand 0x0001 written to Control() as two one-byte packets, then 0x0220 on MACData() 0x40 (SLUUBD4A 2.2.2) or 0x0427 on Control() 0x00 (SLUUCD5B 5.1.2); another answer starts no reading (host test over a fake gauge of each chip)
- it reads Voltage() (BQ27220 0x08, BQ27427 0x04; mV, 0-6000) and StateOfCharge() (0x2C, 0x1C; percent, 0-100) as little-endian words; a value outside its range counts as a failed read; one failed read keeps the last, two in a row drop it (SLUUBD4A 2.6, 2.21; SLUUCD5B 5.3, 5.11; host test)
- every chip that reads the pack fills one reading, which one place keeps, drops and writes into `up/power`; a chip's file holds only its registers (code review, `panel/main/power_monitor.c`; `panel/test/test_power_chips.c`)
- every packet is followed by 66 us without traffic, and the gauge is spoken to at most twice a second, or its watchdog may reset it (SLUUBD4A 5.3, SLUUCD5B 3.3; host test over a fake clock)
- the only write is that subcommand: no configuration, no data flash, no seal or unseal (host test of the bus log)
- `up/power`'s `batt` carries `mv` from Voltage() and `pct` from StateOfCharge(), and a reading no cell can give is no battery (PWR-10); the floor, the update refusal and the HOLD cap stay with the divider, as PWR-8's monitor (code review)
- the driver and the part's name are in an image only with `CONFIG_PANEL_POWER_TI_GAUGE`, off in `panel/sdkconfig.defaults` and on only in a class that carries a board whose file declares the gauge (tools/test_boards.py); images of other classes keep their size (CI's size report)
- on glass, `mv` is within 50 mV of a meter at the cell and `pct` follows a charge and a discharge (tester test; the tolerance is a hypothesis)

## note

2026-12-21: the reTerminal Sticky's gauge sits on a sensor bus of its own (GPIO 1 and 0) and the D1001 V2.0's on its shared main
bus (GPIO 20 and 21, per Seeed's wiki, https://wiki.seeedstudio.com/getting_started_with_reterminal_d1001/); a `part=` entry
names such a bus by its pins (HW-172). No board file declares a gauge yet.

2026-12-21: the T5 S3 Pro's BQ27220 and the TRMNL X's BQ27427 sit on the bus their touch controller uses (GPIO 39 and 40,
board data), so `part=` reaches both once each board has a board file. Other battery chips stay board data until a feature
reads them: the chargers BQ25896, SY6974B and IP5306, and the CellWise CW2017 gauge, which needs a battery profile written.
