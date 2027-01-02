# panel/ — the application a board runs after the probe

The display and touch start code in `main/panel_display.c` changes only when a task asks for it: read `components/board_io/CLAUDE.md` first.

One application, two boards. `PANEL_SIM` (an environment variable, not
Kconfig — `plugc.py` sets it for the bench) selects the QEMU backend
(`board_qemu.c`, `sim_control.c`) instead of `panel_display.c` and `panel_input.c` (the touch sampler and the drag latency record).

Two board tiers. `PANEL_PSRAM` (same shape, read by `plugc.py`): on, it
appends `sdkconfig.psram` to `SDKCONFIG_DEFAULTS`, where every
PSRAM-dependent Kconfig choice lives; off, no `esp_psram` code links.
Defaults from `psram_bytes` in `plugin/targets.json`; `PANEL_PSRAM=0 plugc.py
--target esp32s3 build ...` builds the same silicon for a board with the part
unpopulated. `@req HW-18`. `sdkconfig.psram` also sets the 32 KB instruction cache for the esp32s3 PSRAM tier (any esp32s3 class: chip plus PSRAM mode, chosen from the probe record, never a board name; esp32/esp32c3 keep theirs, `@req HW-53`): glass frame 102.7 -> 76.4 ms (-25.6 %), costing 16 KB IRAM and 16.1 K settled free heap (97.9 K -> 81.8 K); measured on one board and document, reasons and re-measure in the fragment. **A plain `idf.py -C panel -DIDF_TARGET=esp32s3
build` builds the no-PSRAM tier** — a hand build is not the shipped path
unless it says so. It also writes one `panel/sdkconfig` for whichever
target ran last, so two hand builds (esp32 then esp32s3) in one lab need
`-B build.<target> -DSDKCONFIG=build.<target>/sdkconfig` each; `plugc.py`
already isolates every set (`-DSDKCONFIG={setdir}/sdkconfig`).

4 MB boards are built by class, not by model (`@req HW-54`): `esp32s3-4mb`, `esp32c3-4mb` and `esp32-4mb` in `plugin/targets.json` (`publish: class`, a `panel/sdkconfig.<class>` fragment each); `dis08070h`, `dis03024h` and `esp32-2424s012` are `aliases` of them, and a board's pins, panel and touch come from its stored configuration (HW-1). On the PSRAM tier the LVGL pool is `CONFIG_PANEL_LVGL_POOL_SIZE` (on ESP-IDF's multi_heap) from PSRAM, or 20,480 B from internal RAM when no PSRAM boots (`@req HW-55`, `main/lvhook/lv_pool_alloc.c`), so one esp32s3 4 MB image serves a module with and without the part. S3 classes by PSRAM mode (`@req HW-94`): `esp32s3` (octal, 16 MB; the first flash rewrites its header for 8 MB, WEB-39), `esp32s3-4mb` (octal), `esp32s3-4mb-quad` (quad or none, any flash; `psram_fragments` set the mode); `panel_setup.c` holds 33-37 only while octal PSRAM is up.

An esp32s3 built for QEMU (`PANEL_SIM=1` or `PANEL_PSRAM=quad`) also gets `sdkconfig.qemu-esp32s3`, no USB-Serial-JTAG console: ESP-IDF v6.1.1's monitor spins in QEMU's BBPLL calibration; a hand-written s3 QEMU project needs `CONFIG_ESP_CONSOLE_SECONDARY_NONE=y` itself.

`PANEL_COLOR_DEPTH=24|32` (`plugc.py`) appends `sdkconfig.depth24|32`, an image whose LVGL draws RGB888 or XRGB8888: no shipped image is one; CI links one esp32s3-4mb at 24 bits so the code stays buildable, and the size report shows it as a level, charged to no flash gate (`@req CAP-11`).

LVGL capabilities a build may drop are flags named by what they keep, on by default (`PANEL_LVGL_BLEND_MODES`, `_PREMULTIPLIED`, `_A8_TARGET`, `_RECOLOUR`, `_IMAGE_CACHE`, `_SWAP_RGB565`; `main/Kconfig.projbuild`); `PANEL_LVGL_PROFILE=<name>` (`plugc.py`, the host harness) appends `sdkconfig.lvgl-<name>`, a list of flags off (`size-floor` is the smallest working LVGL; `PANEL_LVGL_<FLAG>=0` turns one off on the host). `BUILD-FLAGS.md` documents each flag and profile and `tools/lvgl_flags_check.py check` holds it to the build files; `test/test_lvgl_paths.c` draws each kept path and `test/test_lvgl_flags.py` fails unless each flag's off build cuts exactly its cases (`@req UI-171 @req UI-176 @req UI-180`).

The P4 is built twice (`@req HW-208`): `esp32p4` for silicon rev 0 to 1 and the class `esp32p4-rev3` (`panel/sdkconfig.esp32p4-rev3`, 400 MHz) for rev 3, each naming its `chip_revisions`; the page writes the one the chip's revision fits, and a rev 3 panel updates from firmware.json's `chips.esp32p4-rev3` (`PANEL_OTA_TARGET`). The P4's hex PSRAM runs 200 MHz: `plugin/targets.json` `esp32p4` lists `sdkconfig.psram.esp32p4` after the S3-speed `sdkconfig.psram`, and CI fails a P4 image without `CONFIG_SPIRAM_SPEED_200M=y` (`@req HW-29`).

`python3 tools/imagebudget.py check` (CI `panel`, `--help`, CAP-7) holds each built image's flash code, read-only data, static DRAM and IRAM to `benchmarks/image-budget.json`, and the two censuses below hold theirs the same way: a figure that grows by more than its noise (none; read-only data 1 KiB) fails, naming it, until the PR records it with `record --why "<ID>: cause"` (`unknown` when the cause is not known), which writes the change, the main commit and the date into the entry, so main carries no growth no PR owns; a raise past 256 B (read-only data 1 KiB, RAM 32 B) also needs the `Budget:` line `record` prints in the PR body; a saving is recorded the same way, or the scheduled run lowers it.

`python3 tools/lvglcensus.py check` (CI `panel`, `--help`, CAP-8) holds each built image's LVGL flash per module to `benchmarks/lvgl-usage.json` the same way, and fails on LVGL no caller outside LVGL reaches unless `dead` lists it with a reason, and on any byte of a module `refused` lists (a widget or monitor the panel replaced); `measure BUILD_DIR` prints the census.

`python3 tools/grey_blend_check.py config|link --built FILE|selftest` (CI `logic` and `panel`, `--help`, CAP-12) keeps LVGL's L8 blend path in every shipped image: no class turns `CONFIG_LV_DRAW_SW_SUPPORT_L8` off (only its `EXCEPTIONS`, the small test image's stand-ins) and each built `panel.map` links both L8 blenders; `lumilang/test_colour_format.py` holds the drawn e-paper frame to `lumilang/epaper_l8_golden.json`. E-paper is supported.

`python3 tools/lumilangcensus.py check` (CI `panel`, `--help`, CAP-9) holds each built image's LumiLang flash (the engine alone) per part (a source file, string literals counted before the linker merges them) to `benchmarks/lumilang-usage.json` the same way; a saving only warns and the scheduled run lowers it, and a debug part (the tree dump) must be listed under `debug` with a reason. `tools/firmwarecensus.py` holds the firmware and plugin parts (the lumilang-remote plugin, plug_view.c, plug_doc.c) to `benchmarks/firmware-usage.json` with the same rules; CAP-9 says which part is on which side.

`panel/PARTITIONS.md` (its "Specification" section: tables per class, first-flash plans, chain loader, size budgets, shared display layer) is the committed source of truth for flash layout
on both real targets - the literal offsets/sizes, not
`plugin/targets.json`'s descriptive prose. `esp32` (the 4 MB board) has
its own table, `panel/partitions.esp32-4mb.csv` +
`panel/sdkconfig.defaults.esp32`, with a 256 KiB `pluginstore` partition
trimmed out of both OTA slots (`@req PLG-42`); the `esp32-4mb` class does not use it, it chain-loads (`@req OTA-11`).

**`ctrl_channel.c` (base `PANEL_SRCS`) and `lumilang_dump.c` (the engine list)
are built on every board, not behind `PANEL_SIM` (LAB-13).** `sim_control.c`
keeps the bench's way in (console UART) plus `LUMILANG`/`FSTATE`. A way in on a
board is composed (a transport plugin feeding `cap_control_feed()`), never
configured: an image without one carries no client, no broker address, no
credential. `panel/CONTROL.md` lists every verb the core and every composed
plugin answer on that channel.

`PANEL_FRAMEBENCH=<path of private-devtools/debug/framebench/framebench.c>` (plugc passes it; empty in every CI and release image, `@req MEA-12`) builds the lab-only `FRAME` verb that times one forced frame; its seams are `LUMILANG_FRAME_STAMP` lines in the engine, `flush_back()` and `ctrl_service()`, each nothing without it. A `:`-list of paths adds `rendercheck.c` (`@@BAND` checksums of each flushed band, `BAND PULL`); `python3 tools/rendercheck.py watch --help` compares them with the host's picture (`@req MEA-17 @req MEA-18`).

`tools/lumilangcaps.py write` regenerates `main/lumilang_caps.h` (and websim's
copy), the `caps` up/announce lists, from `@lumilang-cap` markers (DEV-18). `tools/firmware_headers.py write` (CI-42) writes `main/setup_fields.inc` (the setup
line's `FIELDS` and `LACKS`, with their markers, from lumilang-tools' `setup_fields.json`, HW-149) and `main/board_*.h` (`boards/*.yml`); none is committed, the image build, the harness and CI's logic job write them, and a hand `cc` of a panel test needs it run first; edit the schema, never the `.inc`. `tools/setupfields.py line-fields [FILE]` writes the table `components/board_io`'s line parser includes (HW-157), on demand and never committed.

The panel's own screen documents are `main/screens/*.lumi.json`: `main/screens/screenpack.py` (`--help`, FMT-31; a `"$NAME"` string of its MACROS becomes that `#define`, as the edge pill's `NAVBAR_TARGET_MM`) packs them deflated into one FMT-14 bundle at configure (its reader is held to the writer by `python3 panel/test/test_lumibundle.py`, `--help`) and `builtin_document()` names one for any lumilang load, which reads it piece by piece as it parses (16 KB for the decoder, in LVGL's pool when it has room), so no document's decoded text stands whole in memory; a screen shown because something failed stays a C literal, and `panel/test/test_builtin_docs.py` holds both. Code in `panel/main` reaches LumiLang only through `lumilang/include/lumilang.h` (load a document, set state, emitted verbs, layers) and never builds, reads or patches records or the record tree, which are the renderer's own; a missing capability is the smallest public `lumilang.h` addition (2026-11-13).

`cap_ident` (SEC-10): the panel's own P-256 key, its id (SHA-256 of the key, 128 bits, hex; never the MAC), its self-signed bootstrap certificate (`self`, CN = id) and the issued one (`cert`), NVS namespace `ident`, key never logged or returned; mqtt-link has key and `self` made once the link and clock are up, or after 30 s of link with no clock (`self` then from the floor, the clock left unset), and before that there is no id: mqtt-link and the log sink dial nothing until there is one, and `cap_ident_mqtt_id()` is the one call that names a panel on the broker, never the account (DEV-40); `up/health` carries `ident` (none, key-made, claimed, certified, id-taken); the serial door's `ident state|cert|reset` (`help` lists it).

`python3 tools/mqtt_id_check.py check` (CI `logic`, `--help`) fails on a topic `disp/<literal>/` or a topic, client id or device name taken from the login account (`# mqttid: ok <reason>` excepts a line); `python3 tools/clear_account_topics.py ACCOUNT [--apply]` (`--help`) empties the retained `disp/ACCOUNT/` topics an older image left, and needs a login that may write `up/`.

A board setting changes only through `panel_settings_propose()` (`screen_confirm.h`, HW-73): it is kept once the glass
confirms it (`panel_confirm.c`s corners, a key or the pages digits; with no touch `confirm_pattern.c` draws a large code, corner marks and a dither strip, and `screen skip` keeps it unverified, HW-106) and reverted otherwise, and leaves a report (HW-72); a
new caller (a live rotation) passes `live`. Only a field `FIELDS` classes CONFIRM (`setup_fields.inc`, HW-143) starts a trial or moves the digest; a FREE-only change is stored at once, and a new field names its class in the schema. `python3 tools/test_setup_fields_drift.py` names a key, kind, member, class, capability, word or NVS key where the table and the schema differ. After the first setup a key press keeps a changed CONFIRM field and is reported as input `button`, weaker than the install's code (HW-144). A configuration no verdict kept (its digest is not `setuprvt/kept`) is put on
trial at boot, so any install is tested once, except an update over the air from an image that kept no digest (grandfathered, never tested); an XPT2046 without `tcal=` is fitted by that test (HW-40). Under `confirm=skip` (NVS `prefs/confirm`, DEV-29) a proposal, a restore and an install are kept untried; a line changing only `part=` attaches its drivers live (`part_attach.c`) with no restart; `tools/setupline.py` (`--help`) sends both. A kept verdict a person gave (corners, key, digits) is final (HW-195) and ends the probe's handover through `panel_ota_confirm()` (OTA-19); the asking boot arms `panel_trial_guard_start()` before the display starts, a timer and watchdog user that restart into the revert 30 s after the asked time, which is `CONFIRM_FIRST_SECONDS` 60 while no setup was ever kept on the panel and `CONFIRM_SECONDS` 30 after (HW-73, HW-196, `PANEL_CRASH_TEST` trial source `hang` stands for a display that never starts); the Display screen's clock picks start at a board file's `timing.pclk_min_hz` (with `pclk_min_source`), else offer the board's own clock only (HW-197). Three misses of a capacitive touch test whose presses all carry a raw point put the one setting of the touch-only keys that lands them on trial as source `derived` (`confirm_ask_solve_touch`, HW-191), once; the Settings row "Touch test" starts that test on the configuration in force; a miss shows the next corner not yet touched.

Pixel aspect (`pxby`, `@req HW-95`): where `pxa` is 1030 or more, `row_stretch.c` has LVGL draw `round(h * 1000 / pxa)` rows and the flush writes some twice, on rgb and dsi with partial buffers at every rotation, along the glass's rows (LVGL's width at 90 and 270; `pixel_fix.c` resolves the mode, says why not and holds the per-rotation area and touch maps); `touch_read` maps the point back. `pxby=ppa` (DSI with a PPA client, opt-in, never auto, P4 image only: elsewhere it stretches, `pxby_why` chip) has LVGL draw `round(w * pxa / 1000)` lines along the glass's columns that the PPA squeezes in strips of 16 as it copies and turns (`pixel_strips.c`, unseen on glass). `panel/test/qemu_pixel_stretch.py [--chip c3|s3]` boots a bench built with `BOARD_FB_MODE=0 BOARD_PIXEL_ASPECT=1048`.

Outputs (`panel_outputs.c` logic over a fake-able pin/NVS table, `panel_outputs_esp.c` GPIO, LEDC timer 3 channels 3-5, NVS `outputs/state`; DEV-42, HW-172): the setup line's `out=` (`relay:G:L`, `rgb:R:G:B:L`, `ws2812:G` on RMT through board_io's led_strip under `CONFIG_BOARD_IO_LED_STRIP`, each with a boot word off|on|restore, default off; one LED at most; `buzzer:G:L`, no boot word, sounded by `{"hz","ms"}` on board_io's LEDC timer 2 under `CONFIG_BOARD_IO_BUZZER`, HW-226) starts every output before the display, level set before the pin turns to an output; `restore` returns the commanded state only after power-on, a deep-sleep wake or a restart made through `panel_restart_planned()` (update, user, setup), never after a panic, watchdog, brownout or the EN pin; below the battery floor `on` and `restore` start off. Commands arrive on `dn/out/<name>` through `cap_control_output_command` (never a verb, never retained), the state leaves on retained `up/out` through `cap_control_outputs`. NVS is written for `restore` outputs only, at most once a minute (and once before a planned restart). A crash or watchdog path never names an output: `python3 panel/test/redcheck_outputs.py` (`--help`) breaks each rule and that grep and expects red. Unseen on glass; a deep sleep releases the pins, a restart returns them to the chip's reset state.

Backlight level (HW-180, HW-198, UI-120, DEV-47): `board_io_backlight_path()` says how a light is driven (an emissive SH8601/CO5300 by DCS 0x51 with no pin or rate, a GPIO by LEDC once a rate is set, an expander line or a GPIO without a rate on and off only, `up/device` `backlight` `command|pwm|switch|none`); the Display screen's Backlight dimming pick sets `blhz` on any GPIO backlight. A board file's `panel.backlight_pwm_hz` reaches the setup line as `blhz` (CONFIRM, capability `setup_blhz`), and only then does `board_io_backlight.c` hold LEDC timer 0, channel 0 on the pin at 10 bits and `panel_display.c` say `panel_display_dims()`; every other board keeps its switch and the sheet says so. The person's level (1-100, default 100; `panel_brightness.c` logic over a fake-able store, `panel_backlight.c` the instance) is shown before the first frame, a dim panel shows a third of it, off is the light fully out, and flash is written at most once a minute with the last level winning (also before a planned restart). The sheet's slider, the `sys.brightness` value and mqtt-link's `up/brightness` / `dn/brightness` all end in `panel_backlight_set()`/`_ask()`. `python3 panel/test/redcheck_brightness.py` (`--help`) breaks each rule of the level and the duty table and expects red. The bench shows a slider when built with `BOARD_BACKLIGHT_DIMS=1`, which `python3 panel/test/qemu_backlight.py` (tinylab) drives through a tap, a second level and a planned restart; a host scenario with `panel: {dimmable: true}`. Unseen on glass.

`panel_plugfs.c` mounts PluginFS in every image (lock, list, find, remove); `panel_plug_install.c` fetches a store app over HTTPS into it under that lock (`@req PLG-107`, `python3 panel/test/test_plug_install.py`, which also breaks each guard); the plugin manager (`plugin/plugins/plugin-manager`) lists the store's `apps.json` entries this image can run and installs one on a tap, with progress from `panel_plug_install_progress()`, in every image that announces `python`; list and remove exist without a broker receiver, `ask` and the broker push `panel_plug_mqtt.c` stay a dev tool. A network app (PLG-124) gets the network only after python-host's question at its first open was answered with Allow, kept as that PluginFS entry's trusted bit (PLG-150); after a no python-host's note stands in place of the app. `panel/test/qemu_python.py` installs Scarf Hare from a store served at `PANEL_STORE_ORIGIN` (PLG-107). A store app is an FMT-14 bundle (`plugc.python_app_bundle()`); `plug_bundle.c` joins its document and script on open into the bytes the former form held, which is still lent as stored (`python3 panel/test/test_plug_bundle.py`, `--help`; PLG-126); `CONFIG_PANEL_PLUG_BUNDLE`, off in the size-floor profile, leaves the joiner out, announces no `bundle` and refuses one by name).
`components/hex_text` (PLG-170) is the one hex converter for the panel, capabilities and plugins: `hex_decode` (either case), `hex_decode_lowercase` (signatures and digests), `hex_encode` and `HEX_ENCODE` (array form, size checked at compile time); never write a second; `python3 panel/test/test_hex_text.py`.

`plug_verify.c` checks a native store row's signature against the key the image embeds (`@req PLG-108`); the installer that admits a native kind must call it. `panel_ota.c` checks a manifest's last line, `sig <hex>` (`tools/mksite.py write_manifest`), with the same key before parsing it (OTA-2). `python3 panel/test/test_plug_verify.py` (host, mutants), `--qemu` (esp32s3).
Probation (`ota_probation.c`, OTA-4, OTA-20): an image the probe handed over (`setuprvt/fresh`, a person at the cable) is kept at its first drawn frame (`main.c`), so no restart the panel makes nor power cycle undoes it; an update is kept once its followed origin answers or a broker session was accepted (`panel_broker_session_seen()`) after the minute, and rolled back at 10 minutes (150 s on the bench); an update that resets by panic or watchdog (`reset_was_fault()` in `crash_report.h`, doc_guard's rule too; a brownout is the supply's and never counts) `OTA_CRASHES_MAX` times with no stable run (`OTA_STABLE_MS`) between is marked invalid and refused and the image before it boots (`panel_ota_crash_boot`, OTA-21; `ota/crashes` in NVS), while a handover only says `crash_loop` in health; `confirm` on the serial door and the owner-only topic `dn/confirm` confirm by hand (`brokercheck.py` holds who may write it; `qemu_install_final.py` replays both); a version is refused after three tries, a try counted once its image is whole (OTA-23). `test_ota_probation.c` and `redcheck_ota_probation.py` are the host proof; `python3 panel/test/qemu_ota_https.py` (full lab, `--help`) runs it on the esp32s3 two-slot path, then refuses another key's, an unsigned, an older and a lower-numbered (replayed) image with otadata and ota_0 untouched, and a build below the number kept in NVS (OTA-2; CI stamps `PLUG_BUILD_NUMBER` into `secure_version`), and a manifest unsigned, signed by another key or changed after signing.

Receive-only boot (`panel_ota.c`, OTA-23; two-slot tables only, `PANEL_OTA_RECEIVE=0` on a chain-load one): a push whose broker session drops, or a store download that fails in transfer (not a refusal its server sent), restarts the panel into a boot that starts no app (an RTC record, at most two restarts a version and four in all per power-on; never on probation or a sleeper), says `receive-only:` on up/ota so `tools/otaflash.py` sends once more, and restarts after a failure or 120 s without progress (`ota_screen.c`). `python3 panel/test/qemu_ota_starved.py` (tinylab or full lab, `--help`; the bench verb `HOLDRAM` stands for the apps' RAM) and `qemu_ota_https.py --only cut` are the QEMU proof.

Update channel (`panel_ota.c`, `store_url.c`, `ui_settings.c`, OTA-18): the Settings row Firmware channel switches between the store's stable manifest and the one fixed development manifest, stored as a name (`ota/ch`), never an address; an `ota/url` pin still wins. Built into every image unless `PANEL_UPDATE_CHANNEL=0` is in the environment (the single switch for a flavour that ships no development option). Development is confirmed only on the sheet, never by `FOLLOW` (which takes `STABLE`) and never while an agent controls the panel. `python3 panel/test/qemu_ota_channel.py` (full lab, `--help`) is the QEMU proof; `plugin/host/scenarios/settings-channel.yml` and `settings-channel-held.yml` run the sheet. The row Updates from (OTA-3, every image) picks the source: lumilang.ai (the default, the only one the watch asks), server (OTA-24's offer) or off; NVS `ota/src`, also the setup line's `updates=lumilang|server|off`; the channel is kept for when lumilang.ai returns (`settings-source.yml`).

`panel_mqtt_log.c` (log sink + `dn/ota` trigger, DEV-12) compiles on both
boards, inert unless `PANEL_MQTT_URI` was set at build; only the full lab
proves it. `panel/main` is the core, `panel/components/plug` the plugin
runtime; `plugin/test/test_boundaries.py` keeps the boundary.
`panel/components/image_decode` (`@req HW-185`) turns JPEG bytes into RGB565 in PSRAM through the P4's codec (`esp_driver_jpeg`, baseline only) or, on the ESP32-S3, in software (`@req HW-282`: patched JPEGDEC and `jpeg_s3_row16.S`; after a change of the pin, a patch or the row run `test/test_image_decode_soft.py` and `test/s3_decoder/run_qemu.py`), and names every refusal; other chips answer `no_decoder`. Camera pictures use it on both (`image_decode_jpeg_into`, `@req PLG-194`). `panel/test/test_image_decode.c` (host, CI's "JPEG decode refusals"), `PANEL_JPEG_SELFTEST=1` (test build: decodes a fixture at boot, logs `jpeg_selftest` lines and the byte-order verdict, repeated every 5 s for 30 s).
Prefer streaming to large buffers: data passes through small fixed buffers, nothing is held whole without a measured reason, and the streaming form comes first in interfaces and examples.

`panel/components/json_stream` is the one JSON reader the panel and plugins use (PLG-59); `json_pick.h` reads a short message member by member, the first of a member named twice. Paths are jq's (`.items[].id`, PLG-193), never a spelling of our own. Never cJSON (PLG-133); it shares the engine's one LwJSON (lumilang/ports/esp-idf/lwjson), so a change to the engine's LwJSON patch changes it too: `python3 tools/json_parser_check.py check` (CI logic, `--help`, `selftest`) fails on a cJSON include or dependency outside the host-only test files it names.
`panel/components/xml_stream` gives XML the same shape on yxml (PLG-121): paths by local name, `^`, `@attribute`, one scratch.

## PROD-BLOCKER — `panel_ota_mqtt.c` installs firmware nobody signed

`PANEL_MQTT_OTA` (DEV-14): image as MQTT payload on
`disp/<id>/dn/ota/{begin,data,end}`, written to the inactive slot as it
arrives, then booted; `tools/otaflash.py` is the other end. It exists
because the board cannot finish the HTTPS fetch a `dn/ota` trigger starts —
~48.5 KB internal DRAM free, `mbedtls_ssl_setup()` wants 23,384 (stale: 2,980 B with `CONFIG_MBEDTLS_DYNAMIC_BUFFER`, C3 QEMU).

**Two gates.**

1. **The build.** `#if defined(ESP_PLATFORM) && defined(PANEL_MQTT_OTA)` —
   an image built without it has no receiver, checkable with `nm`. Do not
   loosen it into a runtime check.
2. **The board.** Per-board approval in NVS: namespace `ota`
   (`panel_ota.c`'s), key `push_ok`, present-and-1 or absent. Granted by
   publishing the board's own id to `disp/<id>/dn/ota/approve`, revoked via
   `disp/<id>/dn/ota/revoke` (also drops a transfer in flight), reported on
   `disp/<id>/up/health` as `"ota_push":"absent"|"unapproved"|"approved"`.
   A never-approved board refuses and says so on `up/ota` — **never
   silently**. `tools/otaflash.py --approve` / `--revoke`. **Default is
   refuse.** Enrolment persists across reboots and updates. A fleet control,
   not a security boundary — approve and image need the same `server`
   credential.

**No firmware image CI builds carries the flag (2026-12-25).** Every one may
publish, so the `panel app` legs unset the broker variables and
`PANEL_MQTT_OTA`, and `tools/releasecheck.py` refuses an image holding a
broker, a credential, an ACL account, a dev host or the receiver before it
uploads. Only a lab build sets the flag (a lab's profile, `otaflash.py`).

**The default is still off; inverting it is the thing to refuse.** Nowhere
else sets either variable — no CI job, no `sdkconfig`, no CMake, no
fork. DEV-14's `release: blocks` stops this surviving into a production
release — a question to answer, not a warning to wave through.

**Any build meant to reach a real board must set both, with the real
broker credential.** A lab build defaults to both (the lab's profile, as the lab's own
`lab-<name>` over TLS, PLAB-30); a one-off build outside a lab sets them by hand.
Without them `panel_ota_mqtt.c` is not linked, and the board that receives
the image can only be recovered by cable.

Posture: plaintext transport on CI's image (1883; a lab image uses TLS); a
broker password is the entire authentication; no image signature (the
header's `sha256` is the publisher describing its own bytes; OTA-2 would
close this and is `status: next`); rollback is the only backstop (nothing
calls `esp_ota_mark_app_valid_cancel_rollback()`; `main.c`'s
`panel_ota_confirm()` decides); a switch separate from `PANEL_MQTT_URI` so
the instrument does not open the hole; the per-board approval narrows the
blast radius and closes none of this. `grep -rn PROD-BLOCKER` is the whole
list; `reqtrace impact DEV-14` is the same list from the register.

`disp/<id>/up/health` leads with `version`, `target` and `ota_push`, so
`otaflash.py` can compose for the right chip, tell "came back on my image"
from "came back" (by `build`, the ELF digest prefix: lab builds of a set share
one `version`), and answer "is this a deployment target" without pushing.
+64 bytes on `mqtt_link.c`'s static buffer; `ctrl_health()` returns false
rather than truncating, since a short publish on a retained topic leaves a
late subscriber reading the previous value.

## After a crash: `fault:` on up/log (DEV-21)

`crash_report.c` wraps IDF's `esp_panic_handler` (`-Wl,--wrap`) and keeps the
last fault in RTC memory; once the broker session is up, `panel_mqtt_log.c`
sends one `fault: {"reset":N,"fault":{kind,cause,task,pc,bt[],up_ms,heap,count,version,elf}}`
line on `disp/<id>/up/log`, and `up/health` carries a short `fault` for that
boot. `"fault":null` is a fault reset that left no record. To decode one:

1. Find the ELF that crashed: its `sha256sum` starts with the line's `elf`.
   For a lab-built image (board ids `lab-<name>`)
   it is `panel/sets/esp32s3/<set>/build/panel.elf` in lab `<name>`; copy it
   aside when you flash, since a lab cleanup deletes build trees. CI keeps no ELF.
2. In a lab: `python3 tools/backtrace.py <elf> '<the fault: line>'` prints
   `function:file:line` per address; it refuses an ELF whose SHA differs.

On esp32s3 `bt` is the unwound chain; on RISC-V (`"scan":true`) it is PC, RA
and code addresses found on the stack, stale ones included. `panel_wdog.c` (DEV-27, DEV-41) sets
the task watchdog to 30 s with panic (`up/health` `disp_pass_ms` [since boot, recent] is the longest display pass; tighten once field data exists) and subscribes the display task, so a loop that stops
resets with cause `ui stalled`; an agent's control lapsing for 5 minutes ends in `crash_report_restart`
(kind `restart`, not a crash).
`PANEL_CRASH_TEST=1` builds add a `CRASH` verb (`panel/CONTROL.md`) to prove
this; never ship one. `python3 tools/shipcheck.py` (`--help`, UI-118) fails a shipped image holding a bench-only object or a literal only a SIM/TEST/SELFTEST/DEBUG switch compiles, read from `main/CMakeLists.txt` and `main/`. QEMU delivers no timer-group watchdog interrupt on the c3 or the s3
(`CRASH twdt` and `WDOG hang` stayed up 30 s, 2026-10-20), so `qemu_watchdog.py` ends a stall through `WDOG fire`, the expiry's own path.

## Traps

- **An e-paper board boots a light theme** (white, black ink); dark is an opt-in
  variant, and a stored dark preference still boots light there. Nothing the
  panel cannot show reaches its driver: any reduction (AA off, 1 bpp font, threshold,
  dither) is an upstream choice, and a test asserts the flushed frame holds
  only values the panel can show.
- **`-Wmissing-field-initializers` is fatal here, and `-Wno-error=extra` on
  the same line does not save you.** Adding a member to a struct with
  positional initializer lists breaks *every* existing list in the tree, not
  the new one — and a test written beside the change cannot catch that,
  because the new code is written to the new shape by construction. Build a
  caller that predates the change.
- **Declare component deps explicitly.** With no `REQUIRES`, includes resolve
  on the host tier and fail only at link on the board — hence the
  `PRIV_REQUIRES` list and the explicit `idf::espressif__esp_lcd_qemu_rgb` link in
  `main/CMakeLists.txt`; read its comments first.
- **`PANEL_SRCS` in `main/CMakeLists.txt` and `LUMILANG_ENGINE_SRCS` in
  `lumilang/engine/sources.cmake` are parsed by `plugin/host/harness.py`.** Only
  quoted names may appear in either `set()`.
- **The LumiLang engine lives in `lumilang/engine/` (`lumilang/include/` for its
  headers); `lumilang.c` is an amalgamation; `lumilang_*.inc` must never join a
  source list.** The parts are `#include`d by `lumilang.c`, the only
  translation unit, keeping ~190 definitions `static`; each part carries an
  `#error` guard. **Tools grep by extension**: a new tool scanning `lumilang.c`
  must also read `.inc`.
- **Configuration survives flashing, since WEB-4.** `esptool merge_bin`
  fills the gap between partition table and app with 0xFF, blanking NVS at
  0x9000 on every single-image flash. WEB-4's multi-part flash skips the
  gaps, so probe's NVS write (`probe/main/handoff.c`) reaches the panel;
  `panel_config_store` (`README.md`, `setup mac=...`, MAC-checked) is the
  path back in when it does not.
- **Real hardware is still mostly unexercised.** `panel_display.c`, `panel_input.c` and the
  `#if !PANEL_SIM` regions in `main.c`/`panel_wifi.c` link nowhere below a
  physical board — compile in no lab. Say so in the PR title; the entry stays `next` with `glass:` empty
  until a boot log is recorded there (register header) — `reqtrace check`
  lists `done` entries lacking one.
- **The board replaces your image** within a minute of Wi-Fi if the version
  (`base.txt` + set id) differs from the manifest's — version does not move
  when `panel/` changes, so a CI fix to `panel/` never arrives over the air on
  its own; the same applies to any hand-built image carrying a different
  version. Read the boot banner before believing a result.
- **A fault found on glass gets `need` + `accepts` + a `hypothesis:` line
  first**; the mechanism enters `need` after a `glass:` line says the board
  showed it.
- The provisioning screen is unreachable under the emulator; its only
  evidence is the host tier.
- **`mdi:` images are generated, not in the tree.** `main/images/mdigen.py`
  (`--help`) renders `mdi.txt`'s names from `deps/mdi.json`'s sha256 pin at
  configure time; every host build takes `harness.mdi_dir()` (UI-63).
- **Mono faces are generated.** `tools/monofonts.py` (`--help`) writes `theme/mono_d_*.c`, the
  default text of a 1-bit panel; `PANEL_MONO_FACES=T` builds today's 96/255 cut instead (UI-96).
- **Generated faces keep each byte once.** After lv_font_conv writes a `theme/` face again, run `tools/fontshare.py`: a
  kern map another face repeats becomes an extern, and each glyph picture is stored once in the face's pool
  (`tools/pixelpool.py`, also the MDI icons' pool in `mdigen.py`); `--check` (in CI) fails for a face not in that form.
- **`PANEL_FILL=0|1|2` sets what fills an image draws** (lumilang/SPEC.md "What an image draws"): 2 all, 1 ramps only (an
  esp32c3's default, 1 KB less), 0 none (4.8 KB less than 1 on c3; a `gradient-to` ramp is then flat). The announce's caps follow it (UI-134, UI-170).
- **`PANEL_SHADOW=0|1` sets whether an image draws shadows** (lumilang/SPEC.md "A node may cast a soft shadow or glow"):
  `plugin/targets.json`'s `defines` build 0 where the app slot is tight; such an image refuses a shadowed document (UI-137).
- **`PANEL_OVERSCROLL=0|1` sets whether an image has the scroll option `overscroll: bounce`** (lumilang/SPEC.md "Scroll"): `plugin/targets.json`'s
  `defines` build 0 on the four 4 MB classes, where a `bounce` document scrolls as `clamp` (UI-198).

## Verifying

- Battery presence (PWR-10, UI-183): `g.batt.present` is 1 only when a cell was read, and the home screen hides its battery on 0; a reading is a cell's only inside 2.5-4.5 V a cell (lithium cell and protection-IC datasheets, not re-read) and, on an ADC divider, only when the middle half of 16 reads spans 100 mV or less (a floating pin; unmeasured). Sources by board family: ADC divider (`bat=`: trmnl-og-75, nm-epd-420) `power_battery_sample`; a chip on `part=` (INA226: m5stack-tab5) `power_monitor_report`, per cell; a board file with `battery: adc: none` or no `battery:` (4848S040, dis03024h, esp32-2424s012) has no source and reads absent. A charger holding the pin at 4.2 V with no cell still reads as a cell; bsense's fitted-cell fact (HW-183) is not read yet. A view a plugin writes starts with `plug_view_write_begin()`, never `plug_doc_write_begin()` (state: its braces stay text).
- Readings (DEV-67, PLG-184): a board sensor's driver (`sensor_driver.h`; `aht20.c`, `light_sensor.c`) and a plugin's `reading` capability claim readings of one list, `components/reading`; `ctrl_env()` writes it as up/env. Tests: `test_reading.c`, `test_aht20.c`, `test_light_sensor.c`, `test_presence.c`.
- Battery and charger chips (PWR-8, PWR-11 to PWR-15): each has its registers in `power_ina226.c`, `power_gauge.c`, `power_pmic.c` or `power_charger.c`; `power_monitor.c` alone keeps, drops and reports the reading, `power_charge.c` reads a charger's pins. A class carries one only when a board file names it (`Kconfig.projbuild`, `tools/test_boards.py`). Tests: `test_power_monitor.c`, `test_power_chips.c`, `test_power_charge.c`.
- Wake on motion (DEV-44): `motion_sensor_esp.c` asks a `part=` or board-file `bmi270`, `lsm6ds`, `qmi8658` or `icm42670` through `wake_poll_motion()` on every UI pass; `components/board_io/board_io_motion.c` keeps it measuring, since a lit screen reports orientation and movement too (DEV-68), and `test/test_motion_wake.c` drives both over fake sensors. Each chip has its own `CONFIG_BOARD_IO_MOTION_*`, set only by a class with such a board (`sdkconfig.defaults.esp32p4`: BMI270; `.esp32s3`: QMI8658). No board has shown a wake by movement.
- A task's worst-case stack: build with `PANEL_STACK_GRAPH=1`, then `python3
  tools/stackbound.py check panel/sets/esp32s3/<set>/build` under IDF's
  `export.sh` (`show <build> <task>` prints the deepest path; UI-90).
- Plain `cc`: `panel/test/test_gesture.c`, `test_ctrl_stroke.c`, `test_control_lapse.c`, `test_pass_gauge.c`, `test_input_stats.c`, `test_store_url.c`,
  `test_dma_chunk.c`, `test_setup_door.c`, `test_setup_mqtt.c`, `test_screen_confirm.c`, `test_confirm_guard.c`, `test_power_state.c`, `test_power_gate.c`, `test_power_wire.c`, `test_power_store.c`, `test_power_link.c`, `test_power_battery.c`, `test_wake_source.c`, `test_wake_golden.c` (commands in `.github/workflows/build.yml`).
  `main/wake_source.c` (PWR-9) is the wake-source core: `panel_wake.c` registers the setup line's keys as its sources and `board_wake.c` is the only file naming the IDF sleep and pad calls (`test_wake_golden.c` checks their order against the old `arm_wake_sources` for the S3, C3 and a chip with no pad wake); `main/target_wake.h` is generated by `hwsupport.py wake-header` and committed; `PANEL_WAKE_PAD_SELFTEST=1` in the build environment (test builds only; defines BOARD_WAKE_PAD_SELFTEST) logs every pad where the table and ESP-IDF's `esp_sleep_is_valid_wakeup_gpio` differ; `python3 panel/test/redcheck_wake_source.py` (a CI step) breaks each of its rules in a copy and expects the test red; `panel/test/wake_vectors.json` holds the registry rules' cases for the board check to share.
  Deep sleep (`power_sleep.c`, PWR-1, PWR-2) is off until `POWER {"sleep":"deep"}` or a retained `dn/config/power` is stored; it sleeps only an e-paper panel, never while an image is unconfirmed or a lease is held, and is unverified on glass. A timer wake draws nothing until mqtt-link has settled (every subscription answered, 0.8 s without a message) and never sends a frame whose hash the record already holds; a key wake and a first wake with stored credentials wait the same way but for 20 s at most, and the press that woke the panel does not end the wait (PWR-7); the startup lease (45 s) ends with the wake's work, and a wake that never settles is forced to sleep at 90 s with the backoff and `fail` (the unconfirmed-image lease still holds up to 10 minutes, PWR-5); the Wi-Fi channel and BSSID ride in the same RTC record. mqtt-link and the core meet in capability `control` 1.14 (`cap_control_link_event`, `_sleep_kind`, `_power_config`, `_goodbye`, `_rev_known`, `_rev_note`, `_rev_skip`). A timer wake reads `dn/lumilang/rev` first (lumilang-remote): the record's FNV-1a 64 of the retained document and state equal to the rev's means neither is subscribed and nothing is drawn (`core_rev_skip`); any other wake, a different hash or three seconds without a rev fetches both, the state first (a document built before its state shows every page and is refused for the pool, PWR-6). A theme published alone does not reach a skipped wake. Updates on a sleeper (PWR-5, `power_sleep.c` and `panel_ota.c`): once the retained screen is in, one check per wake when the record's clock says an hour (the wait doubles per failed check, a day at most) or the image is unconfirmed; it draws no percent frames, holds the transfer lease while the transfer reports, reads the cell again half way and refuses below 30 % at rest. A sleeper confirms a new image only after a wake that reached the update source (`main.c` leaves it to the core), and an image still unconfirmed when the 10 minutes end is refused for good (NVS `ota/refused`) and rolled back. A chain-table board does not sleep. Nothing here has run on a board. The `HOLD [seconds]` verb (at most 30 min, 0 lets go) and a key held down keep a sleeper awake; the settings sheet of an e-paper panel has Sleep and Check in every, stored stamped `p` (`power_store_set_local`) and applied at once. Battery (`power_battery.c`, PWR-4, HW-132): the setup line's `batt=adc,divider*100,enable,chemistry` (NVS `bat0`..`bat3`) is read at rest in `power_boot` through `power_battery_read` (ADC oneshot, calibrated, median of 16); below 3.40 V `panel_config.c` writes nothing to flash, no frame is drawn and the panel sleeps a day. Curve and floor are estimates, unmeasured; the battery-low frame and the 30 % update refusal are not built, and the owner page and the lumilang-tools twins do not know `batt` yet. Power monitor (`power_monitor.c` logic, `power_monitor_esp.c` I2C, `test_power_monitor.c`; PWR-8, HW-172): with no divider, the line's `part=ina226:touch:0xAA:int:shunt_micro_ohms:charging:cells` (`board_io_part.c`) is read on the leased touch pair without a write, logged at boot and put in a sleeper's `batt` (`mv`, `pct` per cell, `ma` charging positive); it sets no floor, update refusal or HOLD cap. Unseen on glass.
- `python3 panel/test/qemu_screen_confirm.py [--shots DIR] [--guard]` — a setup line kept by its targets in turn, reverted by
  none and by a restart, kept by a lab's `screen keep`, an NVS install with no trial asked for once, its reports on the console (HW-73, HW-72); `--guard` (PANEL_CRASH_TEST=1)
  crashes a document mid-test against doc_guard. A tinylab boots it headless; `--shots` needs a full lab.
- `python3 panel/test/lumilang_cc.py records` (`--help`) compiles the records build into the drivers' cache once; CI's OS job runs it before its records steps (CI-19).
- `python3 panel/test/redcheck_records.py` breaks the engine where each claim of a lumilang host test on the records build (`lumilang_cc.run(records=True)`, `lumilang_records_rig.h`) is decided and wants that claim's check red (`--help`; not in CI).
- `python3 panel/test/qemu_install_confirm.py [--only hung|install]` (full lab, QEMU esp32s3, `PANEL_CRASH_TEST=1` panel and the probe) — a display start that never returns on a timing trial boots on the old configuration after the guard's 90 s (nothing was ever kept there); a page install handed over by the probe, kept by four taps, boots the panel at a reset inside 60 s, and the probe without the taps (HW-196, HW-195, OTA-19; the watchdog's own reset is not seen: QEMU delivers no task-watchdog interrupt).
- `python3 panel/test/redcheck_confirm_classes.py` mutates screen_confirm.c and panel_setup.c at each rule of HW-143 and shows the host tests going red (`--help`; not in CI, it rewrites source files).
- `panel/test/test_config_blob.c` (CI; DEV-46): `panelcfg` and `panelprev` are one blob each, copied from the keys an older image wrote at the first boot, keys erased once the image is confirmed, every field of the one table round-trips and reads its default when absent; `python3 panel/test/redcheck_config_blob.py` (`--help`, not in CI) breaks each rule in a copy and expects it red.
- `node panel/test/test_interaction.mjs [render.wasm]` (`--help`, CI os-e2e-web, CI-44) — every example's drags, knobs, arcs and sliders swept to both ends on five boards; `lumilang/CLAUDE.md` says how to run it.
- `python3 panel/test/fuzz_templates.py [--seed S] [--record]` — random component documents, template against written out (UI-58, CI); a document's state follows its seed, and `--record` keeps a failing one with that state in `fuzz_templates_seeds/`.
- `python3 panel/test/qemu_rollback_event.py [--minutes N]` (full lab) — an update installed over the air and killed unconfirmed, then ten minutes of every boot after it: the connection reaches `on_wifi` through the default event loop as a board's does, no panic, `rolled_back` in health; a handler that verifies the left-behind image panics on `sys_evt` (OTA-22). `python3 tools/test_event_handlers.py` (CI `logic`, `--help`) fails on an `esp_event` handler or the Wi-Fi callback that reaches an image verify; the system event task's stack is never the fix.
- `python3 panel/test/qemu_boot_screen.py [--no-build] [--shots DIR]` (`--help`; full lab for shots) — the boot screen (`main/screens/boot.lumi.json`, `ui_boot.c`) up while lumilang-remote reaches a silent broker, its status and version filled, then the first screen once the broker answers; with the host cut off, the app's own view after the server limit and settings on a tap (UI-210).
- `python3 panel/test/test_pool_s3.py` — the LVGL pool as an esp32s3 image makes it at boot, on QEMU esp32s3 with and without PSRAM (HW-55, tinylab).
- `python3 panel/test/qemu_backlight.py` (tinylab or full lab) — the settings sheet on two benches, `BOARD_BACKLIGHT_DIMS=1` or not: slider and a tap that reaches the backlight as a level, or the switch row and none (UI-120).
- `python3 panel/test/qemu_display_options.py [--no-build] [--from-test]` (tinylab or full lab) — the Display screen on the bench: a CONFIRM pick restarts into the confirmation and, kept, into the test once; a restart before the verdict reverts and opens nothing; a FREE-only pick restarts into the test; prints the pool it holds (UI-119).
- `python3 panel/test/qemu_mqtt_ui_stall.py [--no-build] [--expect-fail]` (full lab, `--help`) — the broker leaves esp-mqtt in 10 s network waits while mqtt-link publishes health every 2 s from the LVGL task; the longest UI pass stays bounded (PLG-93).
- `python3 panel/test/qemu_setup_door.py` (full lab) — the serial door's `keep`
  and `wifi` end to end in QEMU, and a refused broker named on the glass (WEB-16).
- `python3 panel/test/qemu_watchdog.py [--quick]` (PANEL_CRASH_TEST=1, tinylab or full) — queries take no control and 5 minutes of them restart nothing; control then silence restarts at the period with kind `restart`; a verb extends it, `FOLLOW RELEASE` ends it; a blocked or spinning display loop ends in `ui stalled` (DEV-27, DEV-41).
- `PANEL_CRASH_TEST=1 python3 panel/test/qemu_watchdog_broker.py [--quick]` (full lab) — the same panel on a recording broker: its alive publish takes no control and does not extend it, control then silence still restarts at the period, 5 minutes linked and untouched restart nothing (DEV-41).
- `python3 panel/test/qemu_chainload.py` (full lab, `--help`; the panel's ident bound to the lab's account, #3044) — chain-loading end to end on esp32c3, signed with a throwaway key; the loader refuses a build below the floor (OTA-2).
- `python3 panel/test/qemu_depth.py` (full lab) — a document nested past the
  LVGL task's bounds refused (F66, F108) with the task alive (DEV-21).
- `python3 panel/test/qemu_python.py` (full lab) — an app's script on QEMU esp32s3 with quad PSRAM:
  every() moves a label, a handler past its budget is stopped and a script nested past the bound is refused
  (PLG-102); with a broker, Scarf Hare pushed as a python app opens from the home screen and scores, and the same image
  without PSRAM refuses it naming `python` (PLG-103).
  `--apps` (a tinylab will do): every app the store lists installed, opened, tapped and closed in both stored forms, with the free memory (PLG-130).
  `--faults` (a tinylab will do; CI's scheduled run): a failed MicroPython check stops only its script, a second one reboots, and the assert wrapper is in IRAM (PLG-136).
  `--stall` (a PANEL_CRASH_TEST=1 image, a tinylab will do): a built-in call no budget reaches, from a script's top level, timer or tap, leaves the display loop passing and the script off, and nothing restarts the panel (PLG-140).
- `python3 panel/test/test_panel_fp.py` — the boot fingerprint (`panel_fp.c`, HW-37) never
  touches a pin any board file's configuration claims.
- `python3 panel/test/test_epd_frame.py` — the e-paper wire bytes, and home, plugins,
  settings and four lumilang/examples black and white, and their edges crisp, on the NM-EPD-420, once per
  mono face (D, T; UI-96).
  Also three inks as a `bwr`/`bwy` board (`SSD1683:bwr` in the controller string once confirmed; a declared unconfirmed variant is chosen by `epd=tricolour`, `EPDVARIANT`; UI-102, HW-46).
- `python3 panel/test/test_display_test.py [--mutants] [--out DIR] [--no-pool]` — the display test screen (`display_test.c`, UI-118; Settings > Display test): its behaviour with lumilang faked, its documents drawn by the tier-2 renderer and read pixel by pixel, its pool per mode against the 8 KB cap, each planted slip red; `--out` keeps PNGs.
- `python3 panel/test/test_display_options.py [--mutants] [--no-render]` — the Display screen (`display_options.c`, UI-119; Settings > Display, or the test's Settings): with screen_confirm.c and a watched fake store, every change through `panel_settings_propose()` and on trial as `FIELDS` classes it, `dtest/resume`, the pixel clock's walk from 16 MHz down to 8 and back up to the board's own (the board's clock found by any spelling of its id), its documents taken whole by lumilang, each planted slip (a direct write among them) red.
- `python3 panel/test/test_wifi_picker.py [--sources DIR] [--no-render] [--out DIR]` — the network picker (`ui_wifi.c`, PROV-3) over `panel_wifi.c`'s real scan and the Wi-Fi double: every network heard is a row that joins it (1 to 80 networks), one row per name, names reach NVS whole, Other network for a hidden one; its pages drawn at 320x240 and 480x480. `--sources` builds against another `panel/main`, to show it red there.
- `python3 lumilang-engine/host/test/test_lumilang_action.py` — what a built widget *carries* on
  the records build (verbs, `note`, the id arena; points read off the pixels).
  `python3 panel/test/redcheck_records.py test_lumilang_action` breaks the engine at
  each claim's deciding line and shows its check going red: 48 of 48 claims.
  Not in CI — it rewrites source files.
- The whole OS on a host: `python3 plugin/host/harness.py os` (tier 2b).
- The firmware push (DEV-14) needs a full lab, a broker and both flags:
  `PANEL_MQTT_URI=mqtt://10.0.2.2:1883 PANEL_MQTT_USER=<id> PANEL_MQTT_PASS=…
  PANEL_MQTT_OTA=1 PLUG_LINK=openeth python3 plugin/plugc.py --target
  <board> build net-agent`, boot, drive one `OPEN tcp 10.0.2.2 1883` over the
  control channel to force the link up, then `python3 tools/otaflash.py
  <device-id>`. `net-agent`'s `init()` sets `ESP_LOG_WARN`, so `ESP_LOGI`
  lines vanish; the push reports at WARN.
- Booted: `espsim run [ids...]` in a full lab —
  `panel/tools/espsim.py` composes via `plugin/plugc.py` (default `SIM_SET`,
  or `launcher`) and boots under QEMU (`.claude/skills/esp32-sim`).
- Theme parity (UI-11): `cd lumilang && python3 theme.py check && python3
  test_theme.py`.
- CPU per second of an animating or idle document, as a share of 160 MHz:
  `python3 panel/test/lvglcmp/rate.py [scenario]` (valgrind; a tinylab has it),
  frames at the board's 33 ms cadence (`render --board-loop`). Its
  `--check` holds the scenarios in `rate_baseline.json` to their committed
  sweep and idle Ir/s (UI-84; a lab runs it, CI has no valgrind), so run it
  in a lab after a change to a read path; `--update` records the new figures.
- LumiLang against LVGL's own widgets, touch and scrolling (CAP-3): the `lumilang`/`stock` scenarios of
  `panel/test/lvglcmp/scenarios.json` (arc, bar, slider, buttons, page, mixed); `pictures.py <bindir> <outdir>` writes each
  one's two screens and their difference as a PNG. An eased change (arc value, pressed look) is compared with the animation skipped, the value arriving at its final picture by what exists (a document without the ease, the harness clock moved to the end); the comparison adds no feature, and an animated row is a labelled extra (2026-11-23).
- Scrolling a long list: `scroll.py` measures plain against lazy `each`
  (`benchmarks/scroll-lazy-vs-normal.yml`); `scroll_check.py` exits 1
  until #1383 and #1384 are fixed, so it is not in CI.
- On glass: flash from the page, capture the console (`idf.py monitor` or
  the page's serial log) from reset for at least 60 s, keep it. The boot
  banner names the version; `disp: input:` and the `flushes` count say
  whether HW-13's callback ran; `lli full` means HW-15 is not fixed.

Heavily-marked requirements: UI-3 (gestures), UI-11 (theme parity), UI-13,
HW-11, OTA-2/OTA-3 (`README.md` explains what is deliberately slim).

The panel firmware is unaware of Home Assistant; only the app is: firmware code, comments, requirements and UI text name "the server", any controller, never Home Assistant (2026-11-27).

Theme choice (UI-194): `theme_choice.c` decides the look and mode (by the server, Light, Dark, the sun, a schedule; `panel/test/test_theme_choice.c`), `plug_view.c` wears it over the server's theme message, `panel_theme.c` hands it the local minute each time it turns and stores the one `prefs/theme` key, written only by the sheet's pick.
