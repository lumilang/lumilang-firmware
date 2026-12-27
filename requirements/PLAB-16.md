# PLAB-16 — The OS's platform bindings are doubled to the same standard as the capabilities

## need

PLG-30 needs NVS, the radio, the update path and the clock to answer on a
host. That is a second boundary beside `plugin/host/fakes/`, and a weaker
standard here would undo the first. So the standard is PLG-21's: a double is
scriptable, recording, fault-injecting and faithful, and faithful is checked,
here against an ESP-IDF header readable in the lab. That catches a double that
grew a function, one that lost one, and a name in double, shim and register
that ESP-IDF does not have.

Refusal is the default for an outcome nobody scripted, but configuration calls
such as `esp_wifi_init()` abort on a device rather than return, so they carry
a fault injector instead. Where a file is pure logic with the platform at the
leaf, the real file is compiled and only its leaf supplied
(`@double-uses-real`). The host's own network is never touched.

## accepts

- NVS answers a namespace, a key that is absent, a value that does not fit the caller's buffer, and a store that survives a scenario's simulated restart but not a run
- esp_wifi, esp_netif and esp_event answer a scan that returns a scripted list, a join that succeeds, a join that fails with the real error, a disconnect after N ms, and the event order main.c depends on - handlers running on a task, as they do on a device
- esp_https_ota and esp_app_desc answer a manifest with a version, the version already running, a download that fails, and probation and rollback (OTA-2, OTA-4)
- the clock is frozen unless a test moves it, which is what makes a screen that shows the time assertable
- an outcome no scenario scripted is a refusal, not a silent success; a configuration call is accepted, recorded, and has a fault injector
- every double carries an @mirrors block naming each ESP-IDF header it copied and listing the refusals one by one
- one register states each binding's surface, and a test fails a double whose surface drifts from it in either direction, fails a shim header wider than its double, and fails a name ESP-IDF does not declare
- where a file is pure logic with the platform at the leaf, the real file is compiled and the double supplies only the leaf, declared with @double-uses-real
- no double reads or writes the host's own network: no nmcli, no iw, no /sys/class/net, and no listening socket

## note

Built 2026-09-02. Seven bindings, 62 functions (nvs_flash 13, esp_wifi 13 with
netif, event and mac, esp_https_ota 19 with its neighbours, esp_http_server 7,
setup_console 7, sntp 2, esp_system 1), all checked against /opt/esp/idf by
`plugin/test/test_boundaries.py`, which makes the `@mirrors` blocks a program.
Two bindings are required without being in the issue's table (`panel_wifi.c`
needs esp_http_server; `panel_setup.c` needs a UART, a chip identity and a
semaphore), recorded in `bindings.json`. Marked `gap` for the last-but-one
accepts line. `panel_config.c` is compiled with `fake_nvs.c` as its leaf;
`store_url.c` needs no double; the callers `panel_ota.c`, `panel_store.c` and
`panel_wifi.c` are compiled unchanged without the `@double-uses-real` claim.
Fidelity limit: FreeRTOS's `xSemaphoreTake` and neighbours are macros, so
there is no prototype; the register lists them under `macros` and the check is
that the name exists as spelled.
