# PWR-10 — A reading no cell can give is no battery, whatever pin or gauge it came from

## need

A sense line is declared by a board file whether or not a cell is fitted. An ADC pin with nothing behind it
reads near 0 V or drifts, and a gauge with no pack reads its bus at 0 V; both became a present battery at 0 %,
and below the floor, which also held the board's outputs off. The panel decides from what the hardware says.

## accepts

- a pin whose median, through the divider, is under 2.5 V or over 4.5 V is no cell (a floating pin near 0 V, a pin at the rail) (`panel/test/test_power_battery.c`)
- a pin whose middle half of 16 reads spans more than 100 mV is no cell (`panel/test/test_power_battery.c`)
- a gauge's bus voltage per cell outside the same 2.5 to 4.5 V is no pack, and reports no battery and no current (`panel/test/test_power_monitor.c`)
- a real cell at 3.8 V reads as before (same tests); a no-cell reading makes `g.batt.present` 0 and a cell makes it 1 (`panel/test/test_panel_globals.c`)
- sources: a single lithium cell holds 3.0 to 4.2 V at rest and its protection cuts at about 2.4 to 2.8 V (cell and protection-IC datasheets, not re-read here); the INA226 bus register reads 0 V with nothing on the bus (INA226 datasheet, not re-read here); neither measured on this fleet's boards

## note

2026-11-24: the range is read from datasheet figures. A charger that holds the pin at 4.2 V with no cell fitted looks like
a full cell; only bsense's fitted-cell fact (HW-183, not yet read by the firmware) tells those apart.
