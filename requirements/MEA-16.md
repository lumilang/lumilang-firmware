# MEA-16 — A document carries its own benchmark suite, and the host and the board read the same cases

## need

What a document is measured on should travel with the document. A suite file beside it names the cases (the state
change the grid uses, its first draw, later a scroll, an animation, a tap), so the host's callgrind run and the
board's run mean the same thing by a case, and a benchmark is told what to measure instead of running everything.

## accepts

- a document's suite is the file `<document>.bench.json` beside it, in the scenario format of MEA-11 with one added field, `kind` (patch, build, animate, scroll or tap; patch when absent), and `document` taken from the file's name (`tools/test_framebench.py`)
- the command `python3 tools/framebench.py host lumilang/examples/thermostat/thermostat.bench.json` measures its patch case with the same instruction counts as the same case in `tools/framebench-scenarios.json` [host]
- a runner that does not run a case's kind writes the case as refused, naming the kind, and never drops it (`tools/test_framebench.py`)
- the board answers one `@@BENCH` line for every case of a document's suite, with no broker round trip per case [glass]
