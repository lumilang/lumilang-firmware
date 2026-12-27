# MEA-13 — A change to LumiLang is measured on a small chosen set of documents that sees what it can move, in more than a static frame

## need

A CPU proof ran either the whole corpus (about 554 documents, a quarter of an hour at the lab's load) or the fixed band of
`tools/lvbase.py` (the empty document and every sixth corpus document). The band is a systematic sample: nothing says it
touches every engine path that holds a share of the corpus, or every kind a document can use, and it measures a static
frame (build, first draw, one patch and its settle) and no motion. A chosen set, built from the corpus' own function
profiles and held to past changes, gives a proof that is a fraction of the time and says what it can and cannot see.

## accepts

- `python3 tools/benchset.py profile --out FILE` stores every corpus document's callgrind Ir per phase (build, first draw, the 30 frames after it, a patch, the 30 frames after the patch, one idle frame) and the self Ir of every function in each phase [host, 480x480]
- `python3 tools/benchset.py select FILE` writes `benchmarks/bench-set/quick.txt` and `benchmark.txt` (a document path a line) by a greedy cover of the functions holding a share of a phase and of the format's features, the empty document, the panel's screens and the heaviest documents always in; `selection.json` gives each reason
- `python3 tools/benchset.py bench --tier quick|benchmark` measures a tier in those phases, the motion steps and the wasm32 heap, and with `--base FILE` prints every slower row in Ir and its share
- `python3 tools/benchset.py validate` replays base and head corpus figures of past changes against the band and each tier: the corpus' summed change, the set's prediction of it, and which slower corpus rows the set shows
- `python3 tools/test_benchset.py` shows the parts' reading, the cover, the replay arithmetic and the report lines
- the gate and the band of `tools/lvbase.py` are unchanged
