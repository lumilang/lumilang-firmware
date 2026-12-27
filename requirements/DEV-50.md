# DEV-50 — Platform-neutral firmware code reaches the chip only through a named port, the ESP-IDF includes outside it can only fall, and the ESP image does not change

## need

The firmware runs on ESP32 chips only. LumiLang's engine is platform-free (FMT-12), and panel/main runs on a Linux host and as an
Android app against shim headers, but 157 of the 408 source files in panel/main, plugin/caps, plugin/plugins, components and
loader include an ESP-IDF header (574 lines, 120 distinct headers; main 1247752a, 2026-10-25), mostly log, error, FreeRTOS,
timer, heap, NVS, GPIO and the esp_lcd bus drivers. A user whose display runs an STM32 or another chip cannot run the panel,
and nothing stops that number growing: every new esp_* call widens what a port must supply. The surface a port must supply
has to be named, counted and held, without costing the ESP image a byte or a pixel.

## accepts

- a tool prints, per API family, the files and call sites outside the port layer, and CI holds the files that include an ESP-IDF header outside it (157 at main 1247752a by display-fleet#3480's pattern) to a baseline that only falls; a raise needs a named reason
- the port is a listed set of headers under one directory `trees:` classifies, and a test fails when a port function has no implementation in the ESP port or in the host port
- the portable set (LumiLang engine and public headers, then the manifest, signature, parse and verify code, listed in one file that only grows) compiles with no ESP-IDF header on the include path under a pinned non-ESP 32-bit toolchain, in CI
- no file of the portable set names ESP_PLATFORM or a CONFIG_IDF_TARGET symbol, and a test fails on one that appears
- no figure of `benchmarks/image-budget.json` rises for any target in a pull request of this requirement, `CONFIG_LV_MEM_SIZE_KILOBYTES` stays 96 in internal RAM, and `plugc.py ram` is unchanged
- the PLG-30 host tier and the Android build pass unchanged, every lvglcmp frame differs in 0 pixels, and the QEMU esp32c3 and esp32s3 images boot and answer `@@MEM`
- a reference port that is not an ESP chip builds the portable set and implements every port function, compile only first; a run of it names its tier and the figures it measured

## note

Asked 2026-10-25, display-fleet#3480, decision DEC-226; #3010 (Zephyr spike) is the first user. Phases: report and ratchet; port headers for log, error, time, memory class,
key-value store, task and lock; portable set under a non-ESP toolchain; second port. Not here: a rewrite, a pixel or behaviour change, an ESP flash or RAM rise.
Native widgets (UI-124, DEC-204) shrink the LVGL surface but LVGL stays and is itself portable. Open: the target RTOS
(Zephyr, STM32Cube with FreeRTOS, bare metal); shimming the IDF API per target or calling the port; the TLS stack off ESP-IDF (SEC-2);
MCUboot or the panel's own OTA; the patched LVGL or the vendor's; whether the probe is in scope; the first board owned.
Affected: panel/main, plugin/caps, plugin/plugins, components/board_io, loader, plugin/host/shim, lumilang/ports.
