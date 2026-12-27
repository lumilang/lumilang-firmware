# WEB-11 — The docs site lets a reader drag a point and read it as [x, y] and {radius, angle}, turn a polygon with rotate, and fan a repeat into a sunburst

## need

SPEC.md gives two ways to write a position and how `rotate` turns a shape; a
reader must hold both frames to see they name one point. The docs site gives a
point to drag in a box, drawn by its live renderer (render.wasm, WEB-7), as
Cartesian and polar pictures with the values read out. `rotate` does not apply
to a point, so it is shown apart, on a polygon of polar points turning about
its box centre. A third combines them: a `repeat` whose one polar petal is
turned by `i*360/total`, so petals stack without the turn and fan out with it.

Each example is a LumiLang document doing its own work (`drag`, state-driven `at`
and `rotate`, a `checked` chip), shown beside its render as source; page code
is left only for what a document cannot say. Only its canvases and controls
take touches, as it is read on phones.

## accepts

- the docs site has a coordinates page (`?page=coordinates`), linked from its navigation, whose first screen is `LumiLangScreen` drawing through render.wasm a document whose box carries a `drag` and whose only placed shape is a dot with `at` bound to the drag's keys, with no `rotate` control beside it
- a Cartesian/polar switch picks one of two documents: Cartesian's drag has `x`/`y` parts, places the dot with `at: [x, y]` and draws axes, a grid and projections; polar's has `angle`/`radius` parts (radius held to the edge circle), places it with `at: {radius, angle}` and draws rings, the 0 degree ray and a clockwise angle arc
- under each point document's box, labels bound to its drag's keys read out its own frame's pair large (x and y, or radius and angle); the page shows no readout its own code computes
- further down, under a heading naming lines and polygons, a second document draws a polygon whose points are all `{radius, angle}`, its outline at 0° and the same polygon with `rotate` bound to a key an `angle` drag writes, with a ray and an arc bound to that key and a label reading it out
- a third document's only generator is a `repeat` whose `count` comes from a page slider (3 to 16), holding one polygon of `{radius, angle}` points with `rotate: {expr: "on ? i * 360 / total : 0"}` and a chip whose `checked` is bound to `on`; a tap asks for `!on` and the petals stack or fan out
- each of the four documents is shown beside or below its render, formatted, as the text the renderer is given
- only a canvas or a control takes touch: `touch-action: none` is set on the canvases alone, and a touch drag beside or below the first canvas scrolls the page
- `npm run --prefix docs build` passes, and `docs/verify_coordinates.mjs`, against the built page beside render.wasm in headless Chrome at a phone and a desktop viewport, sees no console error
- in both views a drag on the first canvas moves the rendered dot under the finger without scrolling and changes the readout, which a second drag to the same place restores; Cartesian shows a grid and polar rings where the other has none; a polar drag into a corner holds the dot on the edge circle
- a drag round the second canvas turns the rendered arrow to the finger's angle and changes its readout; the third render's petal count, counted around a ring of its pixels, follows the count slider while the chip is checked and stays one after a tap unchecks it; the shown documents carry the `drag`, `at`, `rotate` and `checked` bindings
