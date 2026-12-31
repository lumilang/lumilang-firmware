# WEB-7 — One WASI host, imported by every browser page that renders a screen

## need

Two things render a LumiLang document in a browser: the panel simulator `tools/websim/mkwebsim.py` assembles, and the documentation site in `docs/`. Both draw with the same `render.wasm` through the same fifteen WASI preview1 calls in `tools/websim/wasi.js`. That shim is the only new thing between the panel's renderer and the glass, and `tools/websim/test_websim.js` checks it against the native PNGs `wasmsim.py check` produced, so a screen in a browser is the screen the panel draws. A second copy of the shim is how that stops being true: it drifts, nothing re-checks it, and the fidelity claim is silently about one page. The same holds for a second renderer, a JavaScript LumiLang parser, or a reimplemented layout rule.

"No page contains a second renderer" cannot be checked mechanically, and stating it so would overclaim. The enforceable core is narrower: the shim exists once, and every consumer resolves it by import, not by copy.

## accepts

- exactly one tracked file is named `wasi.js`, and it is `tools/websim/wasi.js`, which only re-exports the engine's `lumilang-engine/web/js/wasi.js`; `contexts.js` beside it does the same
- the driver, its script steps and the 2x faces are the engine's (`lumilang-engine/web/driver`) and have no copy here under any name, and the view layer that a chip links (`panel/main/plug_doc.*`, `plug_view.*`, `theme_choice.*`, `plug_bundle.h`, `epd_frame.h`) equals the engine's copy in code: `python3 tools/movedcheck.py check`, in CI, with a planted fault for each in its `selftest`
- no other tracked file has that file's contents under any other name
- `docs/vite.config.js` still names that path, so the alias the docs site imports through cannot be quietly repointed or deleted
- `python3 tools/wasicheck.py check` asserts all three of the above and runs in CI, and its `selftest` shows it closing on each
- the alias has no fallback: removing the file fails the docs build outright, and an installed package of the same name does not shadow it (verified by hand; not checked in CI)

## note

`docs/` deliberately holds no copy of `render.wasm` either: the page
fetches `../sim/render.wasm`, the module the `pages` job already
publishes one directory up. That is a size argument (648 KB published
once, not twice) and the same argument as above - two copies of a
module only one of which `wasmsim.py check` holds against the native
build would be two different claims wearing one name.
