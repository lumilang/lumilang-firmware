# DEV-43 — A panel whose setup line declares an RTC chip sets its clock from it at boot and writes network time back to it

## need

A panel that loses power, or boots where Wi-Fi is down, shows no time until a server answers. Several boards carry a battery-backed clock chip and nothing reads it. Network time must stay the authority: a chip that lost its power must never put a wrong date on the glass.

## accepts

- a board file's clock chip reaches the setup line as a `part` entry only where a source states its chip and address: the Tab5's RX8130 at 0x32 and the Smart 86 Box's PCF85063 at 0x51 (host test, tools/test_boards.py)
- an experimental board's PCF85063A or PCF8563 reaches its line where the catalogue puts it on the touch pair: that bus lists it, or the entry states that one I2C bus alone (host test, tools/test_experimental_boards.py)
- the driver is in an image only through its build switch (`CONFIG_PANEL_CLOCK_CHIP`), on in exactly the image classes with a board file that names a clock chip (tools/test_boards.py), so the others keep their size
- at boot a chip whose valid flag is set sets the system clock before Wi-Fi starts; a chip whose low-voltage or lost-time flag is set sets nothing (host test with a fake chip for each family)
- when network time answers the clock steps to it and the chip is written only if they differ by more than 2 s, at most once an hour (host test)
- a clock set from the chip reads as a time but not as synced; the three-state answer of the `time` capability and its import surface do not change (host test, PLG-35's tests)
- each register map is tested with bytes computed apart from the driver, covering a leap day, a century rollover and a 24 hour wrap: PCF8563 and BM8563 share one map, the PCF85063A is the same layout two registers later without the century bit, RX8130 has its own (host test, `components/board_io/test/test_board_io_clock.c`)
- the chip holds UTC and the zone stays the panel's (host test)
- on glass, after ten minutes with power and Wi-Fi off, the boot shows the right time within two seconds per day of drift (tester test; the figure is a hypothesis)

## note

2026-10-20: RX8130 is last; it is on one hand-written board. Decision DEC-183.
2026-12-21: PCF8563 and PCF85063A built (`panel/main/clock_chip.c`); RX8130 still open. Not seen on glass: a boot from the chip, the
write-back, the drift.
