# MEA-6 — A past commit's renderer is measured with today's definition of every metric

## need

A history of what the renderer costs answers "what did this pull request buy" only when every commit is
asked the same question of the same document by the same probe. The house history of 2026-10-06 was not:
its CPU rows for five commits came from one binary (38 of 39 documents bit-identical while every heap
moved), its "patch" was a server write crossing the turntable's face flips plus 30 drawn frames, its heap
was each document with no state, and its commits before #1527 had no CPU figure because the harness of the
day did not compile against them. #1601 measured −59 % for a turntable patch; the history showed −6 %.

## accepts

- `python3 tools/retromeasure.py run --range A..B` builds every first-parent commit in the range that touched the renderer from its own sources, as wasm32 and as x86-64 -Os, with one probe (`tools/retromeasure/probe.inc`) included into that commit's own `host_render.c`
- it appends parsed-tree heap, the rest of the heap, the LVGL pool, parse, build and first-draw Ir, a whole-frame redraw, a patch's evaluation alone and the frame after it, and a device-side drag step's evaluation and frame to `benchmarks/retro-history.csv`, never re-sorted
- every commit renders the documents as one revision (`--doc-rev`) has them; a commit that does not build, cannot take the probe, refuses a document or ignores part of it is a row with that status and no number
- `python3 tools/retromeasure.py control` reproduces #1535's kusama heap delta within 10 % and #1687's turntable build delta within 5 points, and exits 1 when either is missed
- on one commit the probe and `rendercost.py` (`host_render.c --phases`) agree within 0.1 % on heap and 1.5 % on build and draw Ir; the probe's parse is one call where the device's is 640-byte pieces (−7 % Ir on the turntable)
- `python3 tools/test_retromeasure.py` holds the hook, the scenarios, the rows and the append-only history

## note

Related: MEA-3 (`rendercost.py`, today's commit only) and CAP-3 (`memhistory.py`, heap with no state). The
probe is the definition: a metric's meaning changes only with `probe.inc`, whose hash every row carries.
