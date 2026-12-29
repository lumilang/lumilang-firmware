# MEA-24 — LumiLang and LVGL are measured on the same screens with one command, both sides built alike

## need

Someone choosing between LumiLang and plain LVGL wants to know what the same screen costs in each: flash, RAM, the work to
build, change and draw it, and how much there is to write. Figures gathered by hand, on different days, with different
compiler settings or from a different screen on each side, favour one of them without anyone noticing, and nobody else can
repeat them. CAP-3 bounds the engine against hand-written code to stop regressions; it does not give figures a reader outside
the project can check.

## accepts

- one command writes every published figure to one file, each stage with its date, commits, LVGL version, compiler, optimisation and tool versions (`panel/test/lvglcmp/versus/versus.py all`)
- both sides show the same screens with the same features, and each RAM figure is the first screen after a start
- the code that is published is the code that was measured, at the same optimisation level on both sides: NOT HELD for flash, whose programs have screen code of their own (`versus/flash/`)
- a frame of another size than the one named, or a screen an engine refused, stops the run instead of becoming a figure: `versus.py check`, which CI runs when a path of `measured-paths.txt` changes; a moved engine pin is not among them: NOT HELD
- rows where LVGL is cheaper are written like the others
- every screen of the page is measured in LVGL's XML too, in instructions and in RAM, or the case XML cannot express is named with its reason
- every RAM figure has the RAM held and the peak reached, both allocators together and counted alike on each side
- every program of a comparison links the same font faces with the same glyphs, read from its link map, and the run stops where they differ
- the drawing paths the engine optimises (rounded clip, repeat, component, gradient, arc, shadow) are measured the same way, cases LumiLang loses included, their pictures held within stated bounds (`versus/drawing/drawing.py`): NOT HELD by CI, which runs none of it
- what is not measured is listed beside the figures (`panel/test/lvglcmp/versus/README.md`)
- every arm shares its styles where its library allows it: NOT HELD, in the instruction counts the list rows in C and the keys and rows in XML set their look on every object, so LVGL's figures there may be somewhat high

## note

Not covered: speed on a real board. Instruction counts are from a host build, RAM from an emulated esp32c3, flash from linked
images; none is a time.
