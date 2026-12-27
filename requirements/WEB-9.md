# WEB-9 — A reader can tap the rendered picture, the way they would touch a real device

## need

Interaction lived beside the picture:  `ActionControls`
drew an HTML button per `acts.js` entry and the canvas answered nothing. A real panel is touched where the button is drawn, and that surface was never demonstrable by a reader.

 `lumilang_dump_tree`
(`lumilang/TREEDUMP.md`) is the dump `Screen.resolve()` already grades a document
by, modelling `lv_indev_search_obj`:  later siblings are tried first because
they draw on top, a subtree with nothing clickable does not consume the press,
and a node is hit only when clickable and enabled. `docs/src/lib/lumilang.js` asks `render.wasm` for that dump each frame and ports the search (`hitTest()`).  A node's `emit` is the verb `acts.js` keys its patches by, so a tap and an `ActionControls` click reach `press()` through one call.

Coordinates must cross the canvas's backing-to-CSS ratio, and a press must not also scroll, zoom or drag out a copy of the canvas image: one Pointer Events path with `touch-action: none` and `preventDefault()`.

## accepts

- a press on an interactive example's canvas is read through the Pointer Events API (`pointerdown`/`pointerup`/`pointercancel`) alone, with no separate mouse or touch listener
- the canvas's own gesture handling is suppressed only where a tap acts on it (an example with no `acts.js` entry keeps ordinary page-scroll behaviour on its canvas)
- a canvas-pixel coordinate is computed from the element's backing resolution against its CSS display size, not assumed equal to it
- the coordinate is resolved against the same widget-tree dump and the same search order `lumilang/uicheck.py` grades a document by, not a second, hand-maintained rectangle map
- a press that lifts off a different node than the one it came down on fires nothing
- a resolved node's `on.tap` verb drives the identical state patch (`acts.js`'s `set`) the equivalent `ActionControls` button already sends
- the browser tests find a control by its name in that dump (`docs/verify_nodes.mjs`) and press it at the dump's own tap point, refusing with the covering node's name when the search says a press there would not reach it; `docs/verify_drag.mjs` presses every control it names that way
- `ActionControls` is not removed: it stays the only way in for a control with no on-screen home at the current geometry (this document's own tilt slider disappears under `compact`, WEB-8) and the only way in for a reader with no pointer or touch input at all

## note

Scoped narrower than `uicheck.py`'s model, on purpose. The port hit-tests a
node's raw `x`/`y`/`width`/`height`, not `visible_rect()`'s clipped one, and
does not walk into a virtualised container's `@@TEMPLATE` block (UI-15), since
no example puts an interactive control in a realised list item. `on.change` (a
slider dragged on the canvas) is not resolved: a drag's value depends on the
slider's travel, a second question, and every slider-bound value has a
`StateControls` entry.
