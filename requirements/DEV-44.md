# DEV-44 — Motion wakes a dimmed or dark screen on a panel whose board file or setup line declares a motion sensor, as a touch does

## need

A wall or desk panel that dims after idle wakes only to a touch or a key. Boards carry an accelerometer that can tell a picked-up or moved panel from a still one, and nothing reads it. Its interrupt may reach no pin of the main chip, and some, the BMI270 among them, give no data until a firmware image is uploaded to them at start.

## accepts

- while the screen is dimmed or off the panel reads the sensor over I2C, and motion past a threshold lights the screen through the path a touch uses and restarts the idle timer (host test with a fake sensor: dim, motion, lit); a still sensor never wakes
- while the screen is lit motion wakes nothing and restarts no idle timer; the sensor is read then for DEV-68's readings (host test)
- motion is not a touch: it adds nothing to `up/input` and wakes at most once a second (host test)
- without a declared sensor there is no bus traffic, no pin and no interrupt; a stored line that names no motion sensor takes the board file's, and a stored empty `part` stays none (host test)
- a sensor that needs no firmware image (the LSM6DS3TR-C, the QMI8658, the ICM-42607-P and ICM-42670-P) is started from its datasheet's identity and control registers alone and read at ±2 g as the BMI270 is (host test)
- a sensor started by its identity and register writes alone (the KXTJ3-1057, the BMA530) is a row of one register table, not its own code path (host test per row)
- a sensor that needs a firmware image at start gets the maker's smallest image that gives raw acceleration, fetched at a pinned commit with its licence recorded and never committed (REG-7); a sensor that does not answer or take it is not started (host test) and the boot log says so
- only an image whose build flag, set from board data, keeps the driver carries it (tools/test_boards.py), and an image without it logs a line that names a motion sensor
- the threshold is set from a recording on a board, still and moved (tester test; recording kept)

## note

2026-11-30: the maintainer decided to add wake on motion. BMI270: Bosch's 328-byte maximum-FIFO configuration (BSD-3-Clause, `components/board_io/deps/bmi270.json`), not the 8,192-byte one: only raw acceleration is used. Tab5: the BMI270's INT1 reaches no ESP32-P4 pin (it drives the PMS150G's E_TRG), so the sensor is polled. No composed setup line writes a motion sensor yet (lumilang-tools refuses them); the board file's text reaches the panel in `board_keys.h`. Deep-sleep wake is PWR-1's. Decision DEC-183.

2026-12-21: LSM6DS3TR-C (`lsm6ds`, WHO_AM_I 0x6A): registers from ST's datasheet DocID030071 Rev 3, no firmware image, its own build flag. The boards we know with one wire it to a bus of its own (`sda.scl`, HW-172).

2026-12-21: the QMI8658 (QST 13-52-25 Rev A) is polled too: its own wake on motion mode makes no data (section 6). The ICM-42607-P (TDK DS-000451) is in no image yet.

2026-12-21: KXTJ3-1057 (ROHM Rev. 7.0) and BMA530 (Bosch BST-BMA530-DS000-04, first transfer unanswered): table rows.
