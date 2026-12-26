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
| flash of four screens | chip link esp32c3 and esp32s3 | LumiLang minimal; XML and C on 9.4 |
| lines, compressed bytes | the source files | LumiLang, XML |

XML is on 9.4 because it is the last version whose XML loader is part of the MIT library. The page claims no version
boundary for the licence: LVGL's licence page names a separate runtime licence and none.

## Rules that keep it fair

- The same screens with the same features on both sides; only what LVGL itself offers (no hand-written recycling list).
- Still open: LVGL also offers `lv_buttonmatrix` and `lv_table`, which draw many keys or rows as one object. The screens here use
  one object per key and row, so LVGL can be cheaper than these figures in RAM and build. The page says so; measure them next.
- Runtime loading is compared with runtime loading (XML); the rows LumiLang loses are shown.
- Everything is `-Os`: LVGL under every arm too.
- C keys share one style in every figure.
- Still open: in the instruction counts the list rows in C, and the keys and rows in XML, set their look on every object; the
  flash programs share it. Sharing one style took the C keypad on 9.6 from 6.41 to 5.29 M instructions, so LVGL's figures there
  may be somewhat high. The page says so; share them before the next measurement.
- Each RAM figure is the first screen after start, on both sides.
- LumiLang is built with only the parts the four screens need; fonts count on both sides and the difference is stated.
- The code the page shows is the code measured.

## What went wrong before

| Fault | Effect | Now held by |
|---|---|---|
| A teardown left the engine unloaded | later cycles measured a refusing engine | cycle case: four equal builds, no refusal |
| A refused row was recorded as a result | a refusal looked like a fast build | refused case: a bad document must stop the run; every row is checked |
| C keys had own styles for instructions, a shared style for RAM | each figure from the arm that suited it | one `screens.c` for every stage |
| The figures were labelled 480x480, the harness drew 480x320 | the page named the wrong screen size | the size case in `known_cases` |
| LVGL built `-O1` under arms built `-Os` | LVGL's instructions overstated | `HOST_OPT` set and asserted |
| LumiLang's keypad RAM measured first, C's after the clock | unequal start state | `LVGLCMP_ONLY`: one screen per start |
| Flash of the full engine against a minimal C program | 487 kB against 145 kB, not the same thing | engine parts named in `PARTS`; fonts and programs counted alike |

Not measured yet: scrolling (`lists.py` and `scroll.py` beside this directory measure it; the page's scroll row is empty).
The flash programs (`flash/`) have their own screen code, with buttons and a dial, and are not `screens/screens.c`.
