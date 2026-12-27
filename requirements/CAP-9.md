# CAP-9 — Each shipped image's LumiLang flash is measured per part, and only rises with a named reason

## need

LumiLang is the largest code in an image after LVGL (about 446 KB of flash on esp32c3-4mb, 2026-10-22), and
nothing said which part of it grows: CAP-7 holds the image's totals and CAP-8 the LVGL inside them,
so a LumiLang part could take 6 KB while the image total stayed within a pull request's reason. LumiLang's
flash is judged more strictly than the rest of the firmware, so a growth is named in the change that
makes it, and debug code that ships in a release image is listed with its reason, not silent.

LumiLang is the engine alone. The firmware and plugin code linked beside it (the lumilang-remote plugin's transport and image
fetch, main's plug_view.c and plug_doc.c, the documents they embed) is optimised on its own terms, so it has its own
census, held the same way, and none of its bytes are in a LumiLang figure.

## accepts

- LumiLang is the engine's objects (liblumilang.a: renderer and its `.inc` parts, theme, words, fonts, icons, the luminode document parser, the port); the firmware's are the lumilang-remote plugin with its embedded documents, plug_view.c, plug_doc.c and luminode_merge.c, which only plug_doc.c links
- `FIRMWARE_OBJECT` in `tools/lumilangcensus.py` is the one place that says which is which: a part is the firmware's when it is the source file of such an object, and no part is in both censuses
- `tools/lumilangcensus.py measure` places every LumiLang byte of an image in exactly one part (a source file), from the link map and DWARF, strings and constants counted before merging; the parts sum to `esp_idf_size`'s flash for the LumiLang objects plus those strings and their initialised data, to the byte, less the firmware parts
- the panel job runs `tools/lumilangcensus.py check` on every image it builds, main included, from the link maps and objects that build left, with no build of its own
- `benchmarks/lumilang-usage.json` holds each image's LumiLang total and every part; a figure above it by any byte fails, naming it, until the change records it with `record` (cause or `unknown`, change, main commit, date), a raise past 256 B also needs a `Budget:` line, and one below it, or no longer linked, only warns
- the scheduled run on main lowers `benchmarks/lumilang-usage.json` to what main links (`tools/lumilangcensus.py lower`, CI-40) and never raises it
- `benchmarks/lumilang-usage.json` lists under `debug` each part that only a debug build needs (the tree dump, LAB-13) with its reason per image; a debug part linked and not listed fails, and a listing for a part no longer linked warns
- `tools/lumilangcensus.py selftest` breaks each rule and is refused, before every check
- `tools/firmwarecensus.py` measures, checks, records, lowers and selftests the firmware parts with the same rules, against `benchmarks/firmware-usage.json`; the panel job reports it on its own line, from the same link map, with no build of its own
- a size check's step prints one line while its figures are within their baselines and only its findings and their record command otherwise; the tables, savings and lists sit in one collapsed log group (`tools/sizeadvisory.py selftest`)
- the size report comment shows one short table of the chips whose LumiLang + LVGL code or image flash moved (code before -> after, the image's change); the JSON block and the full tables sit in one collapsed `<details>`, and `prgate.py` still reads the report (`tools/sizereport.py selftest`)

## note

2026-10-22: the method is the LumiLang flash census of that day. A part is a source file because the engine's `.inc` parts (lumilang/engine/CLAUDE.md, Layers) are what a reviewer changes; inlining moves a few hundred bytes between neighbours, which the tolerance and a `Budget:` line absorb.

2026-11-07: main's p4 total drifted +275 B over three merges, each under the 256 B line and none recorded, and 363 of 631 figures of the six images differed from their baselines. The 256 B is now the line past which a raise needs a `Budget:` line; below it a change records its growth, and two builds of one tree measure the same (907 figures of four runs on main did not move, but 6 B of the image's read-only data).
