# MEA-25 — The LumiLang and LVGL suite re-measures every figure with one command, every arm alike

## need

The suite's figures say where LumiLang stands against LVGL screen by screen. An LVGL side read from a record of an older
tree, built at another optimisation level, carrying asserts a product leaves out, written as no LVGL developer would write it,
or counted with another set of fonts or another allocator gives a standing that is wrong in either direction, and nothing in
the figure shows it.

## accepts

- one command builds the suite and measures every scenario and comparison again (`panel/test/lvglcmp/retest.py`); no figure is read from an earlier run
- every arm is built at the same optimisation level on LVGL as a product builds it, and the run stops where the binaries hold different font tables
- LVGL is measured one object a part and, where it has a widget that draws many parts as one, with that widget; LumiLang stands against the cheaper
- RAM held and its peak are the system heap, LumiLang's included, and LVGL's pool together, counted the same way for every arm
- where an arm's frame differs from LumiLang's, the number of differing pixels is a figure; where a scenario asserts one picture, a difference fails the run
- a list LumiLang cuts to 64 rows is marked as a limit beside its figures
- a list LVGL's pool cannot hold is refused, never counted as a short list
- the drawing cases (`versus/drawing/`) run in the same command, with the same fonts
- what stays unmeasured or unequal: host figures only (8-byte pointers make LVGL's objects larger than on a chip), no time, no static RAM or flash comparison (`versus/` has those from chip builds), and `tools/flashcompare.py` still builds the older `arm_raw.c`: NOT HELD
