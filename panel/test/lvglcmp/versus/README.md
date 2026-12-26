# LumiLang against LVGL: the comparison page's figures

The page `/lumilang-vs-lvgl/` (lumilang-web) shows what the same screens cost in LumiLang, in LVGL's XML and in LVGL C.
`versus.py` measures every figure; nothing on the page is typed from anywhere else.

```
python3 panel/test/lvglcmp/versus/versus.py all --out /tmp/versus    # in a lab (valgrind, ESP-IDF, QEMU; `npm ci` first): figures.json
python3 panel/test/lvglcmp/versus/versus.py check                    # CI: the instrument against known cases only
```

Copy `figures.json` to lumilang-web `src/versus/figures.json`. Its `provenance` names commit, tool versions and date per stage.
CI runs `check` when the comparison's inputs change; instruction counts, RAM and flash need a lab run (the runners have
no valgrind, ESP-IDF and QEMU together).

## What is compared

| Figure | Tier | Arms |
|---|---|---|
| build, draw, change, tap | host x86-64, callgrind Ir, 480x320 | LumiLang; C on LVGL 9.6 and 9.4; XML on 9.4 |
| RAM of a screen, RAM of the engine | QEMU esp32c3 | LumiLang and C, both on 9.6 |
| the room-climate screen | host, callgrind Ir; QEMU and chip link esp32c3 | LumiLang; C on 9.6 (host) and 9.4 (chip); XML on 9.4 |
| flash of four screens | chip link esp32c3 and esp32s3 | LumiLang minimal; XML and C on 9.4 |
| lines, compressed bytes | the source files | LumiLang, XML |

XML is on 9.4 because it is the last version whose XML loader is part of the MIT library. The page claims no version
boundary for the licence: LVGL's licence page names a separate runtime licence and none.

## The rows of the page, fixed before they were measured

Written down on 26 December 2026, before the first of these runs. Every row is shown, whoever is ahead; a row that cannot be
measured is named with its reason. LVGL is always shown with the better of its two C forms: one object per part, and its own
widget that draws many parts as one object (`lv_buttonmatrix`, `lv_table`; arm `own96`). LVGL 9.6 has no list that reuses rows.

| Row | Screens | Arms | Stage |
|---|---|---|---|
| Building | clock, keypad, list of 50, dial | LumiLang, C, C own widgets, XML | `rows` |
| Building and the first drawing | the same four | the same | `rows` |
| The list as it grows, both counts | 10, 50, 200 rows | the same | `rows` |
| RAM of the screen | clock, keypad, list of 10, 50, 200 | LumiLang, C, C own widgets | `ram` |
| Scrolling: a steady drag of 16 px a frame, mean and worst frame | list of 50, 200 | LumiLang, C, C own widgets, XML | `rows` |
| A new screen on a running device: bytes to send | the keypad's file; for C the whole firmware file, compressed | LumiLang, XML, C | `docs`, `flash` |
| A new screen on a running device: work until it shows | the clock is replaced by the keypad | LumiLang, XML; C restarts | `rows` |
| Drawing the keypad again | a whole redraw, not the first drawing | LumiLang, C, C own widgets | `host` |
| Changing a text, a tap, RAM of the engine, flash | as before | as before | `host`, `ram`, `flash` |

Not measured, and said so: XML in RAM for the four small screens (the room-climate screen has it), the dial in XML, the flash LVGL's two extra widgets add.

A LumiLang list keeps 64 rows (`LUMILANG_EACH_LIMIT_MAX`) and drops the rest, so its place at 200 rows is a limit, not a figure:
`holds_all()` refuses a list that ends too early. (`lists.py`, the longer lists of lvglcmp, lacks that check.) At 200 rows LVGL needs
more than the board's 96 KB pool on a 64-bit host, whose pointers are twice as large; every host arm gets four times that pool.

## The room-climate screen

`climate/`: a dial for the target temperature, a landscape whose chimney smokes while the room is colder than the target, today's
curve, four rooms with a switch each and a choice of four modes; all values are made up. It is one document (`climate.lumi.json`), one C
version (`climate.c`) and one in XML (`xml/`, with `climate_xml.c`). LVGL 9.4's XML cannot compare two live values, repeat an
animation or give a chart live values; the first two are in C, the curve is fixed text. The decimal numbers and the chosen mode are in C
too, though XML can do both with `LV_USE_FLOAT` and four separate buttons in place of the button matrix. A reviewer who knows LVGL and had not
written them read both versions before anything was measured; what it found is in them (constant styles, no component for a plain
shape, a small smoke box that redraws only when a puff moved, shapes outside the clip not queued, fixed label sizes).

- Stage `climate`: building, first picture, and the mean of 30 frames each with the smoke alone, while the dial turns, and while the
  measured temperature changes in every frame. The display is drawn in eighths and only where something changed (`--bands`), as on a
  board; the other figures of the page redraw the whole screen for each frame, on both sides.
- Before that, the pointer tries every control in every version: a control that changes no more than
  the same gesture on an empty spot stops the run, and C and XML must draw the same picture after each.
- Stage `climate-chip`: what the screen adds in flash to the program of the four screens, and its RAM as the first screen after
  start, with all it registers: heap, LVGL's pool and static RAM; C and XML both on 9.4.
- While the temperature changes, LumiLang reads its whole state, as a panel gets it; LVGL is handed one whole number. In LumiLang
  and C the day's curve is a live value; in XML it is fixed text, because a chart there takes none.
- Differences: letters sit up to half a pixel apart, the curve is LVGL's chart against LumiLang's line, and the smoke is drawn 20
  (LVGL) and 23 (LumiLang) times in 30 frames. LumiLang's own switch takes the colour of its knob from the theme, so the switch
  here is two boxes.

## Rules that keep it fair

- The same screens with the same features on both sides; only what LVGL itself offers (no hand-written recycling list).
- LVGL's own widgets for many keys or rows are measured too (`screens_own.c`). The matrix draws the same keypad, and its last
  row on to the edge where the others stop 6 px above it; the table's
  rows touch, so its gaps are borders and its rows have square corners and no outline.
- Runtime loading is compared with runtime loading (XML); the rows LumiLang loses are shown.
- Everything is `-Os`: LVGL under every arm too.
- Keys and rows share one style, in C and in XML, in every figure.
- Each RAM figure is the first screen after start, on both sides.
- LumiLang is built with only the parts the four screens need; fonts count on both sides and the difference is stated.
- The code the page shows is the code measured.
- Two builds of one screen in one run differ by up to 3,099 instructions (0.02 %) in XML and about a hundred in LumiLang.

## What went wrong before

| Fault | Effect | Now held by |
|---|---|---|
| A teardown left the engine unloaded | later cycles measured a refusing engine | cycle case: four equal builds, no refusal |
| A refused row was recorded as a result | a refusal looked like a fast build | refused case: a bad document must stop the run; every row is checked |
| C keys had own styles for instructions, a shared style for RAM | each figure from the arm that suited it | one `screens.c` for every stage |
| The figures were labelled 480x480, the harness drew 480x320 | the page named the wrong screen size | the size case in `known_cases` |
| LVGL, a shared library on the host, looked up each function at its first call | LVGL's instructions overstated in every first build and drawing | `LD_BIND_NOW`; `lookup_case()`; `counted()` and `flush_of()` refuse a profile with a lookup |
| A dead control on the room screen passed, because the smoke moved on | "every control works" was not shown | each control against the same gesture on an empty spot |
| LVGL built `-O1` under arms built `-Os` | LVGL's instructions overstated | `HOST_OPT` set and asserted |
| A long list in C ran in the pool sized for LumiLang, 20 KB | its RAM run stopped | `sdkconfig.pool` for the lists |
| A list of 200 rows was built with 64 in LumiLang | a figure for a list it does not show | `holds_all()` |
| Drawing the keypad again was shown against one object per key, and was its first drawing | LumiLang's lead looked four times as large | `draw` redraws, and holds LVGL's button matrix too |
| LumiLang's keypad RAM measured first, C's after the clock | unequal start state | `LVGLCMP_ONLY`: one screen per start |
| Flash of the full engine against a minimal C program | 487 kB against 145 kB, not the same thing | engine parts named in `PARTS`; fonts and programs counted alike |

The flash programs (`flash/`) have their own screen code, with buttons and a dial, and are not `screens/screens.c`.
