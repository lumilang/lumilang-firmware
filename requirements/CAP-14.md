# CAP-14 — LumiLang's paint shader is measured per kind, and a kind past its soft budget is seen

## need

Most fill kinds LumiLang draws (ramps, grain, glow, patterns) are inlined into a few paint functions, so neither a link
map nor the per-file census says which kind grew. A shader change of a few kilobytes then reads as one larger
lumilang.c, and nobody can weigh what a new kind costs against the room every other feature shares.

## accepts

- `benchmarks/shader-budget.json` names each kind (shared pipeline, key reading, ramp colour, linear, radial, conic, grain, glow, two-ink, patterns shared, lines, rings, spokes, dots, dither) with its functions and tables in `lumilang/engine/lumilang_paint.inc` and `lumilang_paint_math.h`, a budget per kind and a total per chip
- `tools/shader_census.py check` charges each code byte of `lumilang.c.obj` to the kind of the paint function its DWARF line falls in, wherever it was inlined, in the panel job for every image and in the LumiLang objects job for every chip, and writes the kinds as `shader` size records
- a kind or the total over its budget prints a warning naming chip, kind, bytes and budget, and fails nothing; a function or file-scope table of the paint files in no kind fails the step, naming it; an object with no paint code is refused (`tools/shader_census.py selftest`)
- the size report comment shows per chip each kind that moved and the total, main -> head, beside its budget; a chip judged on its LumiLang objects compares with main's kinds, and a chip only one side measured shows no change (`tools/sizereport.py selftest`)
- (not yet observed) a pull request that changes a paint function shows the per-kind table in its size report comment

## note

2026-11-28: the owner asked for a soft size limit on the paint shaders, set from an inventory of every fill kind.
It counts object bytes of lumilang.c.obj, not the linked image, so main and a pull request that builds no image
(CI-23) measure alike: at 09a35ed9 20,176 B on esp32s3-4mb and 14,274 B on esp32c3-4mb, where the inventory's
linked figures were 19,184 and 13,788 B.
