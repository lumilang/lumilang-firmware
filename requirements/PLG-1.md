# PLG-1 — Where the runtime does not fit, a plugin set is composed into an image

## need

This entry was written as the architecture, the wrong way round. The main line
is PLG-12 (WebAssembly modules a panel downloads); composing a set into an
image is for boards where the runtime does not fit. PLG-8, PLG-14, PLG-15,
PLG-16 and the plugin supply-chain rule argue from "linked, not loaded" as the only shape; that
holds only for the boards it covers.

There is no dynamic linker on an ESP32, so here "downloading a plugin" is
receiving a new image with exactly that set. Everything fails on a build
machine: an unsatisfiable set fails a build, one that does not fit is refused
with the overage, and there is no half-loaded state. The device runs only
images we signed, so sandboxing does not arise.

Nothing built for it is wasted; this path must keep working. It costs a full
OTA per change; PLG-12 says which boards pay.

## accepts

- a requested set of plugin ids produces a bootable image with exactly those plugins and their dependencies in it
- a set directory built again under the same name, on a fresh or a reused tree, holds only the components of the set composed now: a component an earlier composition linked is removed (test_boundaries.py)
- no plugin identifier appears in hand-written core code
- the same set always produces the same set identifier, so an image cache can be keyed on it
- a plugin is an IDF component with its own directory and manifest, and is omittable without editing anything else

## note

`plugc.py`'s `build()` keeps a set's own sdkconfig across builds (ESP-IDF
applies `SDKCONFIG_DEFAULTS` only to values not already set, so a changed
default silently loses, as MEA-1 records for `CONFIG_SPIRAM=n`). Staleness was
decided by comparing fragment mtime to the sdkconfig's. Investigated
2026-09-03 after a board flashed with 0f42116 still hit the abort that
`CONFIG_ESP_PHY_DISABLE_PLL_TRACK=y` removes, from an ELF whose SHA256 matched
on the crashing and the later-working boot. The mtime compare cannot be shown
to have produced that image, but it is fragile on its own: `git checkout` can
tie with an existing build directory's timestamps and a strict `>` reads a tie
as "not newer", silently keeping a stale sdkconfig (reproduced locally,
a 2026-09-03 deep-debug investigation). Replaced by a content hash of the
fragments stored beside the generated sdkconfig, which has no clock in it.

2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
