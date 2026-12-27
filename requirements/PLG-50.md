# PLG-50 — A plugin that publishes reload() runs the bytes PLG-46 wrote for its id

## need

PLG-46's header says what it deliberately did not do: "It does not load what
it writes." The 2026-09-06 ordering named this the
fourth piece, after the module host (PLG-12) and the receiver (PLG-46), a
loader. Until it exists, a push succeeds, is recorded and never runs: the gap
between "can be installed" and "can be loaded" in the owner's ask. PLG-12's
byte-provider function has the right shape (bytes in, running module out) and
no caller but a test plugin.

What was missing was a way for core, which `plug.h` insists must never name a
plugin, to reach a specific plugin's loader for an id it just wrote to flash.
`plug.h` grows a sixth, optional entry point, `reload`: a plugin whose bytes
are an argument implements it, every other leaves it NULL, and core calls it
only through the generic `plug_entry_t.api->reload` pointer.

## accepts

- plug_api_t gains `reload`, optional, at the end of the struct so every existing plugin's initializer is unaffected; test_boundaries.py's contract check is updated to 6 and still passes with no plugin naming another plugin's id in core
- the module host wires its own implementation of PLG-12's byte-provider function straight to this field
- do_end() (PLG-46's receiver), after recording an id's origin override, reads the bytes it just finalized back out of PluginFS and, only if the plugin that id resolves to in this image's linked set published a reload(), hands them over; on success this is reported on up/plug distinctly from "installed but not running"
- a buffer handed to a reload() call is not freed while that override is live, and is freed the moment it is superseded (the same id pushed again) or dropped (PLG-48's remove) - repeated pushes of the same id do not grow memory unboundedly

## note

Scoped to the shape this tree has: one runtime module-hosting slot, one id at
a time; loading several pushed ids into independent runtimes is a separate
design question. 2026-09-11: display-fleet#443 (merged 2026-09-10) proved this
host-tier only: `plugin/test/wasm_pushed_lifecycle.c` runs install, load, run
and uninstall through PluginFS's real allocator (a host-memory mock) and the
real WAMR interpreter, 20 cycles with a leak check, no growth. Never booted
under QEMU or on hardware; the PR's test plan left the real MQTT push round
trip unchecked. LAB-15 removed PLG-46's QEMU blocker (display-fleet#412) the
day before, but nobody has pushed a real module over `espsim`'s MQTT path into
a build with `wasm-host` and watched `reload()` run it. Status stays `gap`;
display-fleet#472 tracks the next step (`wasm-host` plus `PANEL_MQTT_PLUG`, a
broker reachable from a full lab, a real `.wasm` pushed, `reload()`
confirmed).

2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
