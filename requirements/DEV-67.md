# DEV-67 — A panel reports every board sensor through one reading table, and an image carries a sensor's driver only where a board names it

## need

A user whose board carries a thermometer, a light sensor, a pressure, presence or motion sensor wants each value on the
server, the same way whatever chip measures it. Each sensor used to reach `up/env` its own way (the AHT20 through a
compiled-in row per board, the VEML7700 through `part=`, each merged into `up/env` by hand), so a second climate chip or a new
kind of reading had nowhere to go, and the AHT20's code sat in every image of its chip, whether or not a board had one.

## accepts

- one list of readings, shared with the server's integration: `temp_c`, `rh`, `lux`, `hpa` (°C, %, lx, hPa) in hundredths; `light_pct`
  (a photoresistor's %), `co2_ppm`, `voc_index`, `distance_cm`, whole; all sent periodically; `presence` and `moved` (true or
  false) and `orientation` (portrait, landscape, portrait_flipped, landscape_flipped, face_up, face_down), sent on change
- `up/env` carries a key only while a sensor has a value for it, and `{}` once when the last value goes, so the retained one does
  not outlive its sensor (`panel/test/test_reading.c`)
- a second sensor of one key reports as `<key>_2` (up to `_4`), after the first; a source keeps its name when another
  detaches (`panel/test/test_reading.c`, `test_aht20.c`)
- a value is one word and the list only grows, so `up/env`, written on another task, never sees half a store; it is made by the
  first sensor: a board without one holds a pointer (`panel/components/reading/reading.c`)
- each kind of reading is its own object, so an image links only the kinds its drivers name (map of the linked image)
- one driver interface (`panel/main/sensor_driver.h`): open, and a step returning the delay to the next on the part's one-shot
  esp_timer (no task); a detach gives the readings back at once and the timer frees bus, rail and state at its last run; the
  AHT20, AHT30, VEML7700 and Sensirion's SHT4x, SHT3x and SHTC3 use it (host tests with a fake bus, `panel/test/test_sht4x.c`)
- `part=` takes the climate purpose (`aht20|aht30|sht4x|sht3x|shtc3:<bus>:<address>:<interrupt>:<rail>:<level>`, rail -1 for none); the board file's
  `sensors:` entry with a `driver` reaches the panel as such an item in `board_keys.h` and is opened whatever the line says,
  unless the line names that chip itself (`components/board_io/test/test_board_io_part.c`, `tools/test_boards.py`)
- the climate driver reads the AHT20 and, as `aht30`, the AHT30, which sends the same frame; after each power-up a status
  without bits 4 and 3 (0x18) both set makes the AHT20 reset registers 0x1B, 0x1C and 0x1E (datasheet V1.0.03 section 7.4),
  twice at most, and the AHT30 count a miss (`panel/test/test_aht20.c`)
- the Sensirion driver sends one high-repeatability command and checks both CRCs of its frame; it wakes the SHTC3 before the
  command and puts it back to sleep after the read, a bad frame included (`panel/test/test_sht4x.c`)
- a climate part that does not answer, such as the ESP32-S3-BOX-3's AHT30 without its sensor dock, is probed once a period,
  reports nothing and logs its first two misses only (`panel/test/test_aht20.c`)
- a part's interrupt, its own bus pins and its rail are owned pins the fingerprint never touches (HW-37, `panel/test/test_panel_fp.py`)
- each board sensor's driver has its own build switch (`CONFIG_PANEL_SENSOR_<CHIP>`), on in exactly
  the image classes with a board that names that sensor (`tools/test_boards.py` holds both ways); the VEML7700, attached by
  hand to any board, stays in every image

## note

Battery stays in `up/power`. `moved` and `orientation` are kinds a motion sensor's driver will claim; none does yet. Not seen on
glass: the AHT20 on the NM-EPD-420 at 400 kHz through the shared bus, and the VEML7700 after the move. The ESP32-S3-BOX-3's AHT30
(0x38 on GPIO41/40, on its optional sensor dock) is in the reference catalogue only, so no image switches the AHT30 on; no board file names an SHT4x, SHT3x or SHTC3 yet, so none
switches them on either.
