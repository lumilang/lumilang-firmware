# DEV-70 — A co-processor's air readings (CO2, VOC index, temperature, humidity) reach the server through the reading table

## need

A user with a SenseCAP Indicator D1S or D1Pro wants its CO2, VOC index, temperature and humidity on the server, like any
other board sensor. The sensors sit on the board's RP2040, which sends each value as a packet over the UART link of HW-215;
the panel read none of them. The D1 and D1L have the same link and no sensors, and must report nothing.

## accepts

- reading packets map to the reading table (DEV-67): 0xB2 to `co2_ppm`, 0xB5 to `voc_index`, whole; 0xB0 and 0xB3 to
  `temp_c`, 0xB1 and 0xB4 to `rh`, in hundredths; each packet type is its own source, so a second temperature or humidity
  sensor reports as `<key>_2` (`panel/test/test_coprocessor_readings.c`)
- each source is claimed with its first value, so a model without the sensors reports none of these keys
- a value outside its sensor's range (CO2 1-40,000 ppm, VOC index 1-500, -40 to 85 °C, 0-100 %) or not a number is
  dropped: the CO2 sensor's 0 before its first measurement and the VOC index's 0 while it learns are no value
- a value not renewed within 60 s leaves up/env and returns under the same name; the age counts across the clock's wrap
- a source is claimed by compare-and-swap, so the link's reader task, the part drivers and plugins may claim at once
- `colink=tx,rx` names the link's GPIOs (a free key in lumilang-tools' schema); its pins are never probed by the
  fingerprint nor refused as reserved (`components/board_io/test/test_board_io.py`, `panel/test/test_setup_door.c`)
- boardgen, the page's composer and the experimental files write it from `coprocessor: {transport: uart, framing: cobs,
  baud: 115200, tx, rx}`, and hold an expander's `coprocessor_rst` line high (`tools/test_boards.py`,
  `tools/test_experimental_boards.py`)
- the panel opens the link on the chip's last UART only in an image built with `CONFIG_BOARD_IO_COPROCESSOR_LINK`; no
  other image carries this module

## note

2026-12-21: the packet types and their floats are HW-215's, read from Seeed's Apache-2.0 ESP32 code; the ranges are the
SCD41, SGP40 and AHT20 datasheets'. Seeed's stock RP2040 firmware sends only CO2, the VOC index (sampled every 5 s, not the
1 s its algorithm expects) and, with a Grove AHT20 fitted, its temperature and humidity; the SCD41's own temperature and
humidity (0xB0, 0xB1) need RP2040 firmware that sends them. Not seen on glass: the readings arriving on a D1S, the expander
line holding the RP2040 out of reset, and GPIO19/20 working as a UART beside the S3's USB pins.
