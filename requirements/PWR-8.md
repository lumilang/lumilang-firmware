# PWR-8 — A board with an INA226 power monitor reports its pack's voltage, current and charge direction on up/power while awake and before a sleep, and powers the monitor down for a deep sleep

## need

A cell read through a divider gives a voltage and no more. A board with a power monitor on the cell can say
whether it charges or drains and how fast, which a divider cannot. The Tab5 carries an INA226; it never sleeps,
so a report sent only before a sleep never leaves it. The INA226 draws its quiescent current from the pack
while the panel sleeps unless it is told to power down.

## accepts

- voltage is the bus register times its 1.25 mV step and current is the shunt voltage register times its 2.5 uV step over the shunt resistance, as the INA226 datasheet states; tests use raw values and clamps computed apart from the driver (host test)
- the panel writes only the configuration register's MODE bits and keeps the others: power-down before a deep sleep, and continuous shunt and bus at start when it finds another mode (TI SBOS547C 7.1.1; host test)
- after it sets continuous mode the first read waits one averaged conversion, so a part left powered down never reports its values from before the sleep (SBOS547C 6.3.1; host test over a fake part that holds them)
- the part answers TI's manufacturer id before it is read; another answer starts no reading (host test)
- `up/power`'s `batt` gains `ma`, signed with charging positive, only when a reading and the shunt's orientation are both sourced; `mv` is the pack's and `pct` and the floor read the existing curve at the pack's voltage over its cells in series (host test of the payload, DEV-38)
- the shunt resistance, the address, the orientation and the cells are board file fields, each with its source; an entry with no shunt value is refused, so no driver starts (host test)
- two failed reads in a row drop the reading, one keeps the last (host test)
- a board with a monitor and no divider reports a battery; one with neither reports none (host test)
- a panel that stays awake publishes `up/power` (mode `off`, `interval_s` 0) retained at QoS 1 on `disp/<device id>/up/power`, never on the login's name, on the first one-second pass its transport accepts, so within 60 s of boot when the link is up by then (host test; mqtt-link host test)
- after that, never twice within 10 s: at once when the reading appears or is lost, the band changes (PWR-4's 3 points of hysteresis), or the sign of `ma` has held a new value for 10 s (host test over a fake clock)
- otherwise at most every 60 s, and only when `ma` moved by 20 % and at least 10 mA, or `pct` by 3 points; both current figures are assumptions (host test over a fake clock)
- the power-down is written after the report that reads the part and after the wake sources are armed, so a sleep that cannot be armed leaves the part converting; a failed write is logged and the panel still sleeps (code review)
- on glass, plugging and unplugging the charger changes the sign of `ma`, and `mv` is within 50 mV of a meter (tester test; the tolerance is a hypothesis)
- hypothesis: the Tab5's INA226 stays powered and keeps its mode through the chip's deep sleep, so the write takes its share of the sleep current from 330 uA typical (420 maximum) to 0.5 uA typical (2 maximum) at 3.3 V (SBOS547C 5.5); measured with and without the write (tester test)

## note

2026-10-20: AXP2101 fuel gauge and charge state follow the PMIC work (display-fleet#2140) into the same fields;
they are not in this entry. Decision DEC-183. 2026-10-22: amended from "writes no register of the part" to the
MODE writes, and from a report sent only before a sleep to one sent while awake, after the battery concept of
that day (its sections 5 and 6). The Tab5 reaches deep sleep only once the critical-charge safety sleep exists;
until then e-paper sleepers with a monitor are the only callers of the write. 2026-12-22: the Tab5's shunt reads
charging as negative (schematic page 5; M5Unified at fb20bf98), so its board file says so; it said positive before, after the
vendor demo's charge arrows. A stored setup line keeps the old direction until it is written again. Not seen on glass.
