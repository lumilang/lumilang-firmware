# PLG-61 — A composed set can carry more than one independently reloadable WASM-hosted plugin

## need

`plugin/plugins/wasm-host/` is one plugin exposing one module slot: `wasm_host_module()` and `reload()` (PLG-50) replace which bytes that slot runs. A composed set can therefore carry at most one WASM-hosted plugin whose module can be pushed and reloaded on its own, because exactly one plugin in the tree is shaped to be a byte-provider host. The runtime is not what bounds this: `cap_wasm` holds many module instances open at once (wasm-bench, PLG-12 and PLG-15, opened eleven concurrently on an esp32c3 until the heap refused, and the heap returned to the byte). Its single-threaded execution serialises calls, as every plugin already is, and says nothing about how many modules are resident. So a set must be able to name more than one hosted id, each with its own module bytes and each reloadable without disturbing the others, bounded by the RAM wasm-bench measures rather than by how many host plugins the tree contains.

## accepts

- a composed set names more than one WASM-hosted plugin id at once, and each one's module bytes are its own
- a module pushed for one id (PLG-46) is loaded into that id's slot and reaches no other
- reloading one hosted id leaves every other hosted id in the set running its own bytes
- what bounds how many a set may carry is RAM, measured the way wasm-bench measures it, and a set naming more than fits is refused when it is composed rather than when it is run

## note

Filed as display-fleet#473. The work touches the module host's own ABI (how a pushed module names which slot it is for) and PLG-46/PLG-50's receiver and loader wiring. Three questions that sound like this one are settled elsewhere. Exactly one `kind: app` plugin owns the screen at a time, by design and permanently (`plug.h`; PLG-9 chooses which); that is the right answer, not a limit to lift. A `kind: library` plugin already runs alongside the active app, natively, through `plug_every()`/`plug_after()` (PLG-31). And `cap_wasm` already holds many module instances concurrently, per the wasm-bench measurement above.

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
