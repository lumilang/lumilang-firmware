#!/usr/bin/env python3
"""Extract the two profiling inputs from the tree, so neither is a hand copy.

    python3 panel/test/lumilangprof/mkinputs.py <outdir>

Writes into <outdir>:

    clock.lumi.json    panel/main/screens/clock.lumi.json minified, the
                        text the panel inflates from its packed screens.
    keypad.lumi.json   plugin/plugins/calculator/calculator.lumi.json, the
                        byte string the plugin's view() hands back verbatim.

Read out of the tree rather than copied, so the profile is always of the document the panel renders.
"""
import json
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import read  # noqa: E402

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent.parent


def clock_doc():
    doc = json.loads((ROOT / "panel" / "main" / "screens" / "clock.lumi.json").read_text(encoding="utf-8"))
    return json.dumps(doc, separators=(",", ":"), ensure_ascii=False)


def main():
    outdir = Path(sys.argv[1] if len(sys.argv) > 1 else ".")
    outdir.mkdir(parents=True, exist_ok=True)

    (outdir / "clock.lumi.json").write_text(clock_doc(), encoding="utf-8")

    keypad = (ROOT / "plugin" / "plugins" / "calculator" /
              "calculator.lumi.json").read_text()
    json.loads(keypad)
    (outdir / "keypad.lumi.json").write_text(keypad)

    # The synthetic wide screen, ~250 nodes, generated rather than found: no
    # document in this tree is that big, and the hypothesis under test is
    # stated about a screen that size. Its shape is deliberately ordinary -
    # rows of a label and a button, the two commonest nodes on any of the real
    # screens - so that what scales is the count and not the node kind.
    N = 83
    rows = []
    for i in range(N):
        rows.append({
            "type": "row", "width": "fill", "gap": "1mm", "children": [
                {"type": "label", "id": f"l{i}", "text": read("v"), "class": "sub",
                 "width": "fill"},
                {"type": "button", "id": f"b{i}", "width": "20mm", "height": "7mm",
                 "class": "go", "text": "go", "on": {"tap": {"emit": f"e.{i}"}}},
            ]})
    big = {"lumilang": 1, "id": "big",
           "classes": {"sub": {"font": "label", "color": "muted"},
                      "go": {"background-color": "accent", "border-radius": "1mm",
                             "color": "on-accent"}},
           "root": {"type": "col", "width": "fill", "height": "fill", "scroll": "y",
                    "gap": "1mm", "children": rows}}
    (outdir / "big.lumi.json").write_text(json.dumps(big, separators=(",", ":")))

    def nodes(n):
        return 1 + sum(nodes(k) for k in (n.get("children") or []))

    for name in ("clock", "keypad", "big"):
        d = json.loads((outdir / f"{name}.lumi.json").read_text())
        print(f"{name:8} {len(json.dumps(d, separators=(',', ':'))):6} bytes  "
              f"{nodes(d['root']):4} nodes")


if __name__ == "__main__":
    main()
