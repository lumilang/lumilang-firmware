# DEV-51 — A panel whose setup line attaches a VEML7700 reads the room's light and reports it as lux on up/env

## need

A wall panel knows how bright its room is only if a light sensor is fitted, and such a sensor is usually attached by the person who
hangs the panel, on the board's touch bus connector, rather than carried by the board. A plugin that drives it itself publishes its
own topics, which Home Assistant only sees through that plugin's discovery; the reading belongs to the panel, beside the climate
sensor's (DEV-32), so a server, a document and any plugin read one value. It is the first measure of display-fleet#3803's
sensor registry.

## accepts

- `part=veml7700:touch:<address>:<interrupt>` attaches one light sensor, with no values, beside the power monitor and the clock; a second one, a value or a shared bus address is refused whole (board_io_part.c, lumilang-tools' twins, host tests)
- at boot the panel starts the chip only once it answers its identity (0x81) on the touch pair, at gain x1/4 and 100 ms, and samples it every two seconds; no part starts nothing (host test with a fake chip)
- a count becomes lux by its gain's resolution (x2 0.0336, x1 0.0672, x1/4 0.2688, x1/8 0.5376 lx), corrected above 1000 lx and held at 120 klx (host test, counts from Vishay 84286 and 84323)
- the gain steps one coarser above 10000 counts or where x2 and x1 pass 100 lx, one finer below 100 counts; the count integrated across a step is dropped
- one failed read keeps the reading, two in a row drop it
- `up/env` carries `"lux"` with two decimals beside `temp_c` and `rh`, or alone; a panel with neither publishes no `up/env` (host test)

## note

The reading is the chip's, through whatever cover the panel puts in front of it: a factor for a light path belongs to the server.
The Home Assistant half (an illuminance sensor from `lux`) is display-fleet#3803's second slice. Not seen on glass yet.
