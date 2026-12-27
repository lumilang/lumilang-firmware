# PLG-90 — A WASM-hosted plugin's own C is checked for real bug patterns before merge, not by eye

## need

A WASM-hosted plugin's module is hand-rolled C against no libc (`-nostdlib
--target=wasm32`), with no IDF underneath to catch a mistake at the API
boundary. A wrong-sized buffer, a copy from the wrong variable, a stack too
small for a call tree are hard to catch by reading, and none of `reqtrace
check`, `test_boundaries.py`, `wasmcheck.py` or the host-tier tests asks "does
this line write past the buffer it names."

`tools/wasmlint.py` runs `cppcheck` and `clang-tidy`, mature maintained
analysers, over every WASM-hosted plugin's own `.c`/`.h` and the capability
bridge headers under `plugin/caps/*/include/*_wasm.h`, discovered from each
plugin's `CMakeLists.txt` so a future plugin is in scope the day it lands.
Compile flags come from `plugin/host/harness.py`'s `compose()`, and generated
doc headers via `plugin/plugc.py`'s `module_recipe()`, not a second
hand-maintained guess. Neither tool ships in a tinylab pod image (verified
2026-09-13; display-fleet#554); CI fetches both as it does `wasi-sdk`, and a
lab runs `apt-get install cppcheck clang-tidy`.

## accepts

- `tools/wasmlint.py check` runs both tools over every `.c`/`.h` in a
  plugin directory whose `CMakeLists.txt` names `target=wasm32`, plus
  `plugin/caps/*/include/*_wasm.h`
- a plugin's compile flags (`-I`, per-file `-D`) come from
  `plugin/host/harness.py compose()`, not a second copy of them
- `cppcheck`'s one accepted idiom (`comparePointers` on an `EMBED_FILES`
  start/end symbol pair) is suppressed by checker id, globally, with the
  reason stated in code - not baselined per occurrence, so a future
  WASM-hosted plugin using the identical idiom is not flagged as "new"
- `clang-tidy` runs `bugprone-*` plus `clang-analyzer-core`/`unix`/
  `deadcode`, explicitly excluding `clang-analyzer-security.insecureAPI.*`
  (a blanket ban on `strcpy`/`sprintf`/etc this repository has not
  adopted) and `bugprone-easily-swappable-parameters` (measured as the
  largest source of noise against this tree's real files, catching
  nothing a reviewer reading the signature would not already see)
- a lumilang-backed plugin's generated doc header (`calc_doc.h`,
  `clock_doc.h`) is produced into a scratch directory before `clang-tidy`
  runs, via `plugin/plugc.py module_recipe()` rather than a second
  CMakeLists reader; a plugin whose module recipe this cannot resolve has
  that one file's pass skipped with a printed notice, not a silent pass
- a bridge header checked standalone (no plugin's `compose()` to inherit
  from) still gets `plugin/host/shim` and every capability's own
  `include/` directory (`common_incs()`), so `#include "esp_err.h"`
  resolves to the intended host-tier fake rather than nothing
- the one real ESP-IDF component a WASM plugin's real-target shim reaches that no host test names (`wasm-add.c`'s `esp_heap_caps.h`, from `heap`) is named specifically (`IDF_FALLBACK_COMPONENTS`), not resolved by adding every IDF `include/` directory to clang-tidy's path, which could silently resolve an `#include` to the wrong component's header instead of the loud "not found" a genuinely unreproducible file (`sdkconfig.h`) gives
- an unresolvable system header (real ESP-IDF internals needing a
  generated `sdkconfig.h`, reached only through a WASM-hosted plugin's
  small real-target-only shim) is reported once, as a named gap in this
  tool's own reach, and does not fail the check - a real finding and "this
  file could not be fully analysed" are kept visibly distinct
- `check` exits 0 clean, 1 on a real finding, 2 when a required tool is
  not installed (nothing to baseline around a tool that is not there)
- `selftest` proves, on scratch fixtures: `cppcheck` catches a wrong-sized
  buffer write, the suppressed idiom still reproduces with no suppression
  (so the suppression is real, not vacuous), and `clang-tidy` catches an
  implicit-widening multiplication - each shown able to fail before a pass
  from it counts (MEASURING.md)
- runs in CI (`build.yml`'s `panel` job, gated the same as the host-tier
  tests already there) and locally via `python3 tools/wasmlint.py check`

## note

The first full run (2026-09-13) found one systematic false positive
(`cppcheck`'s `comparePointers` on the linker-symbol pair every `EMBED_FILES`
plugin declares, safe by construction) and four real defects, fixed in the
same change: `asyncify-probe.c` widened a multiplication to `int64_t` only
after adding; `wasm_caps_resource.c` called `malloc()` without `#include
<stdlib.h>`, tolerated by the host tests' `cc` but a parse error under
`clang-tidy`; and the shared `field()` idiom in `cap_wol_wasm.h` and
`cap_ws_wasm.h` wrote only a terminator, leaving the tail of a stack buffer
uninitialised for the fixed-window `unhex` read
(`clang-analyzer-core.CallAndMessage`, found only once `clang-tidy` resolved
`esp_err.h`). None outlived the PR, so no baseline of accepted findings
exists; one is added, as `tools/copycheck.py` and `tools/complexcheck.py` do,
the day a real backlog is found.

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
