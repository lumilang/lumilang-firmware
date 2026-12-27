#!/usr/bin/env python3
"""espsim's tree reader asks again for a dump whose line the serial console stuttered."""
import importlib.util
import json
import sys

spec = importlib.util.spec_from_file_location("espsim", __file__.replace("test/test_espsim_tree.py", "tools/espsim.py"))
espsim = importlib.util.module_from_spec(spec)
spec.loader.exec_module(espsim)

GOOD = dict(zip(sorted(espsim.TREE_KEYS), range(99))) | {"name": "t0", "text": "Bed Light", "depth": 1}
CLEAN = json.dumps(GOOD)
STUTTER = CLEAN.replace('"text"', '"tttttttttttttext"')  # a key, as a lab's serial log showed
SCROLLED = json.dumps(GOOD | {"scroll_y": 5, "scroll_y_max": 90, "settled": True})


def dump(*lines):
    return "@@TREE_BEGIN\n" + "".join(f"@@W {ln}\n" for ln in lines) + "@@TREE_END\n"


def reader(*dumps):
    """fetch_tree against a console that answers each TREE with the next dump; returns (widgets, asks)."""
    asks, left = [], list(dumps)
    espsim.log_size = lambda: 0
    espsim.send = asks.append
    espsim.wait_for = lambda *a, **k: left.pop(0)
    return espsim.fetch_tree(), asks


ROWS = {  # what the console gave first: asked for again, then a clean dump
    "a clean dump is read once": ([dump(CLEAN)], 1),
    "a stuttered key": ([dump(CLEAN, STUTTER), dump(CLEAN)], 2),
    "a cut line": ([dump(CLEAN, STUTTER[:-9]), dump(CLEAN)], 2),
    "a scroll key torn": ([dump(SCROLLED.replace("scroll_y_max", "scroll_y_mx")), dump(SCROLLED)], 2),
    "a stuttered value": ([dump(CLEAN.replace("Bed Light", "Bed Lightttttttttttttt")), dump(CLEAN)], 2),
}
fails = []
for row, (dumps, want) in ROWS.items():
    w, asks = reader(*dumps)
    if w != [json.loads(ln[4:]) for ln in dumps[-1].splitlines() if ln.startswith("@@W ")] or len(asks) != want:
        fails.append(f"{row}: read {w} after {len(asks)} asks, wanted {want}")
try:
    reader(*[dump(STUTTER)] * espsim.TREE_TRIES)
    fails.append("every garbled dump in a row must fail, not return a short tree")
except SystemExit:
    pass

print("\n".join(fails) or "ok: espsim tree rereads a garbled dump")
sys.exit(1 if fails else 0)
