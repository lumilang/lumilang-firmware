# plugin/ — the plugin architecture

No dynamic linker on an ESP32: `plugc.py` resolves a plugin set into ordinary
IDF components and composes them into `panel/`. A panel gains a plugin by
receiving a new image over OTA; resolution fails at build time, never on a
device.

Layout:
- `caps/` — versioned capabilities compiled into the base firmware
  (`cap_https`, `cap_store`, `cap_time`, ...). A provider is a cap here or
  another plugin's `provides`; both resolve the same way.
- `plugins/` — each carries `plugin.json`, its sources, a `test_*.c`, and
  (screen-bearing ones) `EXPECTATION.md`.
- `host/` — the host harness: `harness.py test <id>` (real `plug.c` + fake
  caps, ~0.2 s), `harness.py render <id>` (real renderer + host LVGL,
  multi-geometry; `LUMILANG_RECORDS=1` the records engine, built apart), `harness.py os` (the panel's own sources on the host;
  `--scenario FILE --build-only` compiles a scenario's images and runs nothing).
  From Python, `harness.renderer(<id>, ...)` builds once and draws a render per call (~10 ms).
  `os --epd` (or `HOST_EPD=1`) and the renderer's `--color epd` draw through `panel/main/epd_frame.h` (UI-96).
  The renderer's `--phases N --then-state JSON` (up to 8) times each further patch, with the heap after it on wasm32.
  The renderer's `--again2-doc FILE` draws `--again2-state` from another document: records build a screen again only for a new one.
  Every engine build is records-only (UI-157); `os --records` (or `LUMILANG_RECORDS=1`) builds the same in a set of its own.
  A test file's `/* host-def: -DX=1 */` line compiles its whole test with it.
  A test that cannot run calls `hp_skip(reason)`: counted as skipped, never a pass.
  Read `host/README.md` before changing it.
- `store/store.json`, `targets.json`, `costs.json`, `plugc.py`.
- `test/` — host tests; a new reader of text from outside the panel joins `fuzz_outside_text.py` (`--help`), which CI replays under ASan+UBSan.

`PANEL_PSRAM=1|0` overrides `targets.json`'s `psram_bytes` and selects
`panel/sdkconfig.psram` (`PANEL_PSRAM=0 python3 plugin/plugc.py --target
esp32s3 build launcher --name nopsram`). `PANEL_OTA_KEY` (a PEM) signs the
build, adds `panel/sdkconfig.signed` and embeds its public half for store-row
signatures (PLG-108; `tools/mkstore.py` signs with the same env var, nothing
without it). In a lab, a build signed with the dev manifest's dev key embeds that manifest's signer instead, read off the site, so it confirms on a dev board (DEV-58; `PANEL_OTA_MANIFEST` names another manifest). CI builds sign with the dev key and embed `PANEL_OTA_VERIFY_KEY=panel/ota_release.pub`; only the publishing job holds the release key (CI-58): `tools/release_sign.py` (`--help`) puts its signature on the release copies, `tools/test_release_sign.py` (IDF Python) tests it and `tools/test_release_key_scope.py` keeps the key out of every other job. A signed build with `PLUG_BUILD_NUMBER` is refused unless that number is above every image the
manifest at `PLUG_BUILD_FLOOR` names (OTA-2; 404 means never published). `plugc.py --help` has the rest.
`PANEL_TREE_DUMP=1` builds the tree dump into a chip image (LAB-13); unset, it is on in a lab (`LAB_NAME` is set in lab pods only; a lab signs with its own key, so the key says nothing) and off for any other build, `=0` forces it off; an image without it refuses `TREE`, the QEMU image and `PANEL_DEBUG_DUMP=1` carry it anyway.
A capability's `internal_dram` (cap_ble on esp32) makes plugc refuse a set before compiling when the target's held static DRAM plus that cost leaves less than PLG-73's floor (PLG-109).

## MicroPython stays as upstream releases it (PLG-135)

- MicroPython is fetched at an upstream release tag (`caps/cap_python/micropython.json`). It is never copied into the tree.
- MicroPython's sources are never patched. The pin's `"patches"` stays empty. That holds for `asyncio` too: `caps/cap_python/freeze_asyncio.py` freezes its files as released, `panel_asyncio.py` and `python_dev_async.c` stand around them.
- Configure MicroPython only through its own documented options: `MICROPY_*` and `MP_*` in `caps/cap_python/port/mpconfigport.h`, and the build flags MicroPython documents.
- Never redefine a MicroPython or libc macro (`assert`, `NDEBUG`, ...) to change how MicroPython behaves.
- Upgrading MicroPython is changing the pin: its `commit` and its release `source`. Then read the release's changes to `extmod/asyncio/`, since `panel_asyncio.py` names parts of it; run `test/test_cap_python_dev.py` and the walk; set the version in `NOTICE`.
- Our code is the port and the bindings; `python_math.c` is the `math` module (`MICROPY_PY_MATH` 0), over LumiLang's number functions: `host/python_number_host.c` is those functions on a host with no renderer.
- `python3 tools/micropythoncheck.py check` enforces this in CI.

## The version of the panel's Python (PLG-209)

`caps/cap_python/names.json` holds each name a script can use: the version it came with, the ability it needs, its arguments.
The version itself is `CAP_PYTHON_MAJOR` and `CAP_PYTHON_MINOR` in `cap_python.h`; the store, the panel and apps compare it.

- A new name or argument belongs to the next minor version after the last published firmware's. Several additions between two releases share it. `test/test_python_names.py --write` enters them.
- A name that goes away, or takes its arguments differently, belongs to the next major version, whose minor is 0. `test/test_python_names.py` is red otherwise.
- An old name that behaves differently is such a change too, and no test sees it: the version is then raised by hand, and the requirement says what changed.

## What the build redirects at link time

`-Wl,--wrap=NAME` sends calls of NAME from other object files to `__wrap_NAME`; calls inside NAME's own file stay. Every link of cap_python passes these flags: `caps/cap_python/CMakeLists.txt`, `host/harness.py` `python_real_parts` (wasm, Android, fuzz) and the host tests; `android/mkapk.py` adds `__assert2`. A new redirect joins this list.

- `mp_compile` (`python_vm.c`)
  - Changes: a script nested past the bound raises before it is compiled.
  - Why: the compiler recurses once per level (PLG-102).
  - At an upgrade: the build holds the signature; check `py/grammar.h`'s rule names, and that `py/compile.c` never calls it itself.
  - Fails: `test/test_cap_python.py` (nesting cases, the image's flag).
- `mp_seq_multiply` (`python_vm.c`)
  - Changes: a copy of more than `PTRDIFF_MAX` bytes raises MemoryError; any other goes to the original.
  - Why: a size check on `sequence * count` (PLG-139).
  - At an upgrade: the build holds the signature; check that `py/objstr.c`, `py/objlist.c` and `py/objtuple.c` still call it, that `py/sequence.c` never does, that no new sequence type repeats without it, and how each caller sizes its result.
  - Fails: `test/test_cap_python.py` (call sites, results, refusal, the image's flag); `panel/test/qemu_python.py --faults` (the image's call sites).
- `mp_cstack_check`, `mp_obj_equal`, `mp_unary_op`, `mp_call_function_n_kw`, `mp_call_method_n_kw`, `m_malloc_maybe` (`python_vm.c`)
  - Changes: each asks the script's bounds first.
  - Why: script limits are applied the same way everywhere (PLG-197).
  - At an upgrade: the build holds the signatures; read `py/runtime.c` and `py/malloc.c` for renamed or new entries.
  - Fails: `test/test_cap_python.py` (built-in calls, the image's flags).
- `mp_obj_str_locals_dict` (`python_dev_text.c`), only where the session is built
  - Changes: `str` has the methods of MicroPython's table and `casefold`.
  - Why: `lower()` knows A to Z only, and MicroPython has no option for more (PLG-207).
  - At an upgrade: `genembed.py` takes the rows from `py/objstr.c` and stops when the table is not there; check that `py/objstrunicode.c` still holds `str` and names the table.
  - Fails: `test/test_python_parts.py` (every method), `test/test_cap_python.py` (the image's flag).
- The C library's assert entry (`cap_python.c`): `__assert_func` on chips, `__assert_fail` on the host and in wasm, `__assert2` on Android
  - Changes: a failed MicroPython check stops the script (PLG-136).
  - Why: the C library's assert reboots the panel.
  - At an upgrade: the `py/` file and line the tests name, and the `-fmacro-prefix-map` mark.
  - Fails: `test/test_cap_python.py`, `test/test_cap_python_dev.py`, `panel/test/qemu_python.py --faults`.

## The Python score (PLG-172)

`python3 tools/python_score.py measure` (`--help`) builds the real python capability for the host and prints, against the last row of `benchmarks/python-score.jsonl`:
GOALS PASSED (the headline: `test/python_score/goals`, one small script per construct or behaviour, each naming the apps that use it; n of m, the share weighted by those apps, per
area, and the failing goals; `goals/MANIFEST.json` lists every id; expected output is CPython's from two runs), then the cross-checks: APPS RUN (the 58 cold-written apps in `test/python_score/apps`
under stand-ins for `lumilang.http`, `lumilang.websocket` and the clock keys, ending in CPython's state; those stopped by the document build's own bounds are counted apart), WEIGHTED CONSTRUCTS and OLD PROBES
(67 one-line probes, a diagnostic only). Read each against its ceiling. A goal that imports lumilang runs as an app; the tool stops on a goal CPython rejects, on two differing CPython runs and on a runner that is not the panel's.
Every Python language PR states base -> head for GOALS PASSED and APPS RUN; `measure --record --reason` stores a deliberate fall, a changed corpus, goal, stand-in or probe is a new base (`check` names it),
and so is another CPython version (rows store it). `test/test_python_score.py` runs in CI's dev Python session step.

## Traps

- Text from outside goes into a state or view with `plug_doc_write_text()` between quotes, never through `%s` (SEC-30).
- **The harness is 64-bit; every target is 32-bit.** `plugc size` compiles
  everything at 32 bits in ~0.8 s — run it before pushing anything
  generated or sized from `sizeof`.
- **A new `--name` is a cold build: ~240 s** in a tinylab (cmake configure 70-90 s, link 33 s, 99 % ccache
  hits already); the same `--name` again is ~20 s. Pick one name per target and reuse it (measured 2026-10-15).
- Requirement, EXPECTATION.md, test and recorded fixtures
  (`host/fixtures/<id>/`, redacted before commit) move together;
  `.claude/skills/plugin/SKILL.md` is the order.
- Only `test_qemu.py` and the `*_loop.sh` loops need a booted emulator;
  CI-6 still requires a boot before publishing.

`tools/lumilang_remote_server.py` serves lumilang-remote a document; `--camera WxH
[--still]` adds a camera link and serves its frames as lumilang-ha does.

`test/test_sonos_titles.py` (`--help`; PLG-125) runs plugins/sonos-app's script under a stand-in `lumilang` against real-shaped SOAP/DIDL replies (escapes, covers, radio, grouped rooms) and then breaks each rule in a copy; `test/mock_sonos.py --zones Name:port:getaa|jpeg|png` serves a cover from a zone.

`test/mock_mjpeg_camera.py` (`--help`; APP-25) is a camera serving an MJPEG stream and a snapshot of a generated animation (framing, credentials, drops and garbage frames set by flag); `test/test_mjpeg_camera.py` runs plugins/mjpeg-camera's script against it.

`test/redcheck_store_install.py` (`--help`; PLG-107) removes each store-install guard of plugin-manager and requires its host test red; it rewrites the file while it runs, so not in CI.
A plugin reads JSON with json_stream (`json_stream.h`, `json_pick.h`), never cJSON (PLG-133, `tools/json_parser_check.py`).

`test/test_lan_join.py` (`--help`; SEC-36) checks mqtt-link's join records, typed addresses and signed login against lumilang-interfaces' `vectors/lan-join-hmac.json` with the IDF tree's PSA built for the host.
`test/fuzz_json_stream.py` (`--help`; PLG-59) fuzzes json-stream whole and in chunks under ASan+UBSan; `tools/fuzzcheck.py json_stream`, dispatch-only in fuzz.yml.
`test/test_python_compatibility.py` (`--help`; PLG-171) runs the CPython probes of `python_compatibility_probes.txt` on CPython and on the python capability and fails when the probes that print the same differ from its `AGREE` list, so a `mpconfigport.h` switch moves the list in the same change.
`test/fuzz_python.py` (`--help`; PLG-102) fuzzes a script through MicroPython and the `lumilang` module under ASan+UBSan, 32-bit as the chips are; `tools/fuzzcheck.py python`, dispatch-only in fuzz.yml.

Checks: `harness.py test <id>`, `python3 test/test_boundaries.py`,
`test/host_tests.sh`, `test/test_peripherals_python.py` (i2c/uart through MicroPython).
No image carries WAMR (DEC-437): a runtime-installed plugin is a MicroPython app. Tier-1 host compiles run with
`-fsanitize=address,undefined` (PLG-91, `HOST_SANITIZE=0` to disable).
Dominant requirements: PLG-21, PLG-30, PLAB-16, PLG-20.
