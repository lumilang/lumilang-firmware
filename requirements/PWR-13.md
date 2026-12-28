# PWR-13 — A board whose battery sits behind an SY6970 charger reports the cell's voltage, the charge current, whether it charges and whether power is on the input, in an image that carries the charger only when a board of its class declares one

## need

Some battery boards have neither a divider nor a fuel gauge: their only view of the cell is the switching charger's ADC.
The LilyGO T4-S3 is one: an SY6970 at 0x6A on the touch pair. Without a driver it reports no battery, and the user
cannot tell whether the panel charges from USB or runs from its cell. The SY6970 shares TI's BQ2589x register layout
for status and ADC, so the BQ25896 (PN 000, 0x6B) can join the same file rather than get a second driver.

## accepts

- the charger is a `part=` entry `sy6970:touch:0x6A:<interrupt>` (or its board file's peripheral `driver: sy6970`), with no values; it serves the power monitor's purpose, so a line names one chip that reads the pack (host test)
- the panel names the chip before it reads it: REG14's PN (bits 5:3) must be 001; another answer starts no reading and writes nothing (AN_SY6970 REG14; host test over a fake charger)
- the only write is REG02's CONV_START (bit 7), read, modified and written back with REG02's other bits kept, and not at all while a conversion runs or CONV_RATE converts every second (AN_SY6970 REG02, "Battery Monitor"; host test of the bus log)
- the start waits for its first conversion at most Tconv, 1 s by the clock, asking every 10 ms; a conversion still running when the wait ends gives no reading yet (host test over a fake clock)
- the block REG0B-REG12 is read in one transfer only once a conversion has ended (CONV_START clear) or while CONV_RATE converts; then the next one-shot conversion is asked, at most once a Tconv (host test over a fake clock)
- `mv` is 2,304 mV + 20 mV x BATV (REG0E bits 6:0), the charge current 50 mA x ICHGR (REG12 bits 6:0); status bits in the same bytes change no figure (host test)
- charging is CHRG_STAT (REG0B bits 4:3) pre-charge or fast charge, the input is BUS_GD (REG11 bit 7); one failed read keeps the last reading, two in a row drop it (host test)
- `up/power`'s `batt` carries `mv`, `pct` on the cell curve (an estimate, as a divider's: the board has no gauge), `chg`, `ext` (a source on the input), and `ma` (charging positive) only while a source is on the input, as the charger measures no discharge (host test of the payload)
- `fault` is REG0C's charge or battery fault (input, thermal, safety timer, battery overvoltage), not its watchdog, boost or thermistor bits (AN_SY6970 REG0C; host test)
- a reading no cell can give is no battery (PWR-10), and `batt` then says only what the charger does; an awake panel reports at once when `ext` changes, within PWR-8's spacing (host test over a fake clock)
- the driver and the part's name are in an image only with `CONFIG_PANEL_POWER_SY6970`, off in `panel/sdkconfig.defaults` and on only in a class that carries a board whose file declares the charger (tools/test_boards.py); images of other classes keep their size (CI's size report)
- on glass, `mv` is within 40 mV of a meter at the cell (two BATV steps; a hypothesis), `ext` follows plugging and unplugging USB, and `chg` turns false at termination (tester test)

## note

2026-12-21: the T4-S3's RM690B0 display has no driver yet, so the panel does not run on that board; the charger driver
waits for it, and no board file declares the part. The interrupt pin (GPIO5 on the T4-S3) is parsed and not used: the
charger is read on the power report's cadence.
