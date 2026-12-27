# DEV-56 — A panel's health line carries its CPU load, PSRAM free and lowest free, and its chip temperature

## need

A panel's load, PSRAM and chip temperature were readable only by a document that declares them (UI-164).
Fleet monitoring, Home Assistant and every benchmark or agent measurement read up/health, from any image and
any document, so the health line carries them too.

## accepts

- up/health and the HEALTH verb carry `cpu`, the cores' load in percent (0..100) from the idle tasks' run time: up/health's since the previous up/health, on a baseline of its own, and HEALTH's and the console health log's since the previous of those two; a reader's first line after boot and an image without run-time counting carry no `cpu`
- up/health's load, the console's and a document's `g.sys.cpu` keep separate baselines, so samples of the three interleaved give each the load of its own interval (host, `panel/test/test_panel_globals.c`)
- `psram` and `psram_min`, the free and lowest free bytes of `MALLOC_CAP_SPIRAM`, only where PSRAM booted; without PSRAM neither key appears (host)
- `temp`, the die in whole degrees C, only in an image that links the sensor's driver (`PANEL_SYS_TEMP=1`, UI-164) on a chip with one; a sensor no document holds is started for the reading and stopped after it, one a document holds is left running (host)
- reading `temp` never blocks a health line or the glass: a sensor whose conversion does not finish within 1 ms of its start (ESP-IDF's esp32s3 read spins unbounded with interrupts masked) is dropped for the boot and never started again (host; QEMU esp32s3, which never finishes one, answers HEALTH without `temp`)
- up/health and HEALTH carry `build`, the running app's ELF SHA-256 prefix as `esp_app_get_elf_sha256` keeps it (`CONFIG_APP_RETRIEVE_LEN_ELF_SHA`, 9 hex characters by default, 12 at most), right after `time`, so two images that report one `version` are told apart; the fault record's `elf` starts with the same characters
- the keys follow `heap_int_min` and `lv_max`, appended like every field after the core, so a buffer too short drops them and never an earlier field
- a health line is whole JSON or refused at every buffer size, its closing brace never cut, on an esp32s3 and an esp32p4 build with every field at its widest; HEALTH's buffer, taken once from PSRAM, holds an esp32p4 bench line with a fault record, the PSRAM figures and the whole `nvs` object (host, `panel/test/test_control_health.py`, display-fleet#4748)
- on QEMU esp32s3 with PSRAM, up/health read over the broker carries `build`, `cpu`, `psram` and `psram_min`
- hypothesis: on an esp32s3 board up/health's `cpu` is higher while a screen animates than on a still one, and `psram` is below the board's PSRAM size
