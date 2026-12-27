# PWR-4 — A battery panel samples its cell at rest, reports it every X check-ins and refuses flash writes and redraws below a floor

## need

A battery panel must tell Home Assistant how full its cell is without waking to do only that, and must protect a cell that is nearly empty: a flash write or a refresh at low voltage corrupts storage or leaves a half drawn frame. The reading is taken at rest, before Wi-Fi, and turned into a percent by the cell's chemistry.

## accepts

- the sample enables the divider, waits 10 ms, takes the median of 16 reads, applies the calibration and multiplies by the board's divider (host test of the arithmetic against a fake ADC)
- the percent follows a per-chemistry table, lipo by default, and is monotonic in the voltage (host test)
- the topic `up/power` carries the battery fields every X check-ins, a static screen included, and at once on crossing the low or critical percent with 3 % hysteresis (host test)
- below the floor, 3.40 V, no flash write through the panel's NVS helpers and no refresh is made, and the panel then wakes only on a key and a 24 h timer (host test of the rule; the battery-low frame drawn once on crossing critical is not built yet)
- an update check and a download are refused below 30 % at rest, and one battery reading is repeated mid-transfer; the refusal is reported once in `up/power` (host test)
- a `HOLD` on a battery panel is refused below 30 % at rest and capped at 10 minutes unless forced (host test); a panel with no battery keeps the 30 minute cap
- a board with no charge pin reports no charging field (host test)

## note

2026-10-17: slice 5 builds the sampling, the curve, the report and the floor; the update refusal below 30 % waits for the update path (slice 6).

2026-10-16: slice 5 of the concept. The 3.40 V floor and the curve are assumptions pending a meter.
