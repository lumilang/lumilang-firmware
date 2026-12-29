# LumiLang against LVGL: the drawing paths

`versus.py`'s screens are widgets and text. These cases are the paths the engine draws with its own code: a rounded clip, a
repeat, a component, a gradient, arcs and shadows. Every case is in the figures, whoever is ahead. None is on the page yet.

```
python3 panel/test/lvglcmp/versus/drawing/drawing.py check   --out /tmp/drawing   # renders every case and state, no valgrind
python3 panel/test/lvglcmp/versus/drawing/drawing.py measure --out /tmp/drawing   # in a lab: the same, then drawing.json
```

CI runs neither. Nothing else of `versus/` is changed by them, and they build LVGL under `--out`.

## Cases

| Case | Screen | LVGL arms |
|---|---|---|
| `reuse`, `reuseflat` | eight room cards as one component; the same cards written out | a function a card, shared styles |
| `clip` | six rounded tiles whose header and fill the corners cut | `c96`: objects with `clip_corner`; `own96`: one object a tile, drawn in a draw event |
| `arcs` | six gauges with a number | `lv_arc` and a label |
| `meter` | 160 cells, 16 x 10, one marked | `c96`: an object a cell; `own96`: a draw event, one invalid area a column |
| `grad` | a ramp ground, four ramp cards with a reading | background gradient styles |
| `shadow` | six cards with a soft shadow and a reading | shadow styles |

For each: build, build and first drawing, a full redraw, a change of one thing (`one`), of many (`all`), an animation frame
(`frame`: the mean of ten steps between two states), RAM, and the document's bytes. Where a case has two LVGL arms, a
comparison uses the cheaper one of each figure, as the page does, and both are in `drawing.json`.

## How it stays fair

`versus.py`'s rules and build settings: `-Os` on both sides, one LVGL 9.6 library under both, LVGL as a product builds it,
the harness's pixel copy subtracted, a change drawn in eighths and only where something changed. LVGL is handed ready numbers
and sets only what differs; LumiLang reads its whole state each time, as a panel gets it. 5 % or less is equal.

Three settings differ from the page's figures, so LVGL is shown at its best:

| Setting | Why |
|---|---|
| `LV_DRAW_SW_SUPPORT_RGB888` 1 | LVGL draws a horizontal gradient from an RGB888 row. The panel's config leaves it off and then draws nothing. |
| `LV_DRAW_SW_SHADOW_CACHE_SIZE` 64 | without it LVGL computes each shadow's blur again for every area it redraws |
| `LUMILANG_LV_GUARDS` 0 | the panel builds LVGL without its shadow drawer and layers |

The pictures: the component, the meter and the tiles with `clip_corner` are the same pixel for pixel in every state.
`drawing.py` holds what the others may differ in (`BOUNDS`): arcs and the hand-drawn tiles in edge smoothing, gradients in
rounding (no channel more than 24 of 255), shadows in their blurred edges. A state that draws the first picture stops the run.

## Not measured

A chip, QEMU or glass; flash; RAM with 32-bit pointers, and static RAM; XML and LVGL 9.4; polygons and paths under a rounded
clip beyond plain rectangles, which LVGL's widgets cannot express; conic, radial and pattern fills; cached surfaces; 3D;
scrolling; eased motion (a frame here is a stepped value).
