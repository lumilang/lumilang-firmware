#!/usr/bin/env python3
"""What K instances of one component cost, at K = 1, 10, 50.

    python3 panel/test/lvglcmp/siblings.py <bindir> [--no-ir] [--json OUT]

The documents are audio_mixer's own components instantiated K times, so the
figure is the shipped definition and not a toy:

  knob_K    K sibling `knob` instances, ids k1..kK, no repeat
  strip_K   K sibling `channel_strip` instances (each holds two knobs, a
            fader and a meter, so K strips are 4K nested instances)
  rep_K     one `repeat` of K `knob` instances

Each one is built once by the lvglcmp lumilang arm (`--op build`); the figures are
suite.measure()'s: pool_max is LVGL's pool high-water and ram_peak the
allocator's high-water during the build, `ir` the callgrind instructions of
the build (not a time). A build the renderer refuses reports `refused`.

@req UI-74
"""
import json
from pathlib import Path
from sys import argv
from tempfile import TemporaryDirectory

import suite

SOURCE = suite.ROOT / "lumilang" / "examples" / "audio_mixer" / "audio_mixer.lumi.json"
MEMBERS = {"strip": ("fader", "gain", "eq"), "knob": ("",), "rep": ("",)}


def document(kind, k):
    """The audio_mixer document with `root` replaced by K instances, ten to a row."""
    doc = json.loads(SOURCE.read_text())
    doc["id"] = f"{kind}_{k}"
    if kind == "strip":
        kids = [dict(type="channel_strip", id=f"s{i}", label=f"CH {i}", grow=1, seed=i) for i in range(1, k + 1)]
    else:
        kids = [dict(type="knob", id=f"k{i}", label=f"K{i}") for i in range(1, (1 if kind == "rep" else k) + 1)]
    if kind == "rep":
        kids = [dict(type="repeat", count=k, children=kids)]
    rows = [dict(type="row", width="fill", gap="1mm", children=kids[i:i + 10]) for i in range(0, len(kids), 10)]
    doc["root"] = dict(type="col", width="fill", height="fill", gap="1mm", children=rows)
    return doc


def state(kind, k):
    """Every key the document reads, a value each: `<id>.v`, or `<id>.<member>.v` for a strip."""
    names = [f"s{i}" for i in range(1, k + 1)] if kind == "strip" else [f"k{i}" for i in range(1, k + 1)]
    st = {"xf": 0, "master.v": 0}
    for i, n in enumerate(names, 1):
        for m in MEMBERS[kind]:
            st[".".join(x for x in (n, m, "v") if x)] = i % 7 - 3
    return st


def report():
    bindir, flags = Path(argv[1]), argv[2:]
    with TemporaryDirectory() as tmp:
        out = {}
        for kind in ("knob", "strip", "rep"):
            for k in (1, 10, 50):
                doc = Path(tmp) / f"{kind}_{k}.lumi.json"
                doc.write_text(json.dumps(document(kind, k)))
                sc = {"id": doc.name.removesuffix(".lumi.json"), "screen": "value", "n": 1, "op": "build", "doc": str(doc),
                      "state": json.dumps(state(kind, k))}
                out[sc["id"]] = suite.measure(sc, "lumilang", bindir, tmp, "--no-ir" in flags)
    text = json.dumps(out, indent=1, sort_keys=True)
    if "--json" in flags:
        Path(flags[flags.index("--json") + 1]).write_text(text)
    print(text)


if __name__ == "__main__":
    report()
