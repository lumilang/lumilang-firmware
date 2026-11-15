"""@req UI-15 - a subtree its own `hidden` hides again stays built and hidden, and shows again as a fresh build draws it.

    python3 plugin/host/render/test_hidden_kept.py

Real LVGL, tier 2. A shown bar hidden by a patch is still in the tree with `hidden` true (kept, #1769); shown again,
its glass equals the state built fresh, values that moved while it was hidden included. A page its key leaves, and a
subtree reading `tick`, are removed rather than kept: one runs nothing hidden, the other holds no pool the document
was not admitted with.
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, read_rgb, render_at, render_binary  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import calc, read  # noqa: E402

W, H = 320, 240
BAR = {"type": "box", "id": "bar", "width": 120, "height": 40, "hidden": read("shown", eq=0),
       "style": {"background-color": "accent"}, "children": [{"type": "label", "id": "pct", "text": read("pct")}]}
DOC = {"lumilang": 1, "id": "kept", "root": {"type": "col", "width": "fill", "height": "fill", "gap": 4, "children": [
    {"type": "label", "id": "top", "text": "above"}, BAR, {"type": "label", "id": "low", "text": "below"}]}}
TICK = {"lumilang": 1, "id": "tick", "root": {"type": "col", "width": "fill", "height": "fill", "children": [
    {**BAR, "children": [{"type": "shapes", "width": 40, "height": 20, "children": [
        {"type": "box", "width": 4, "height": 4, "at": {"x": calc("tick % 100"), "y": 50}}]}]}]}}
PAGES = {"lumilang": 1, "id": "pages", "root": {"type": "box", "width": "fill", "height": "fill", "children": [
    {"type": "box", "id": f"p{n}", "width": 40, "height": 20, "hidden": calc(f"tab != {n}")} for n in (0, 1)]}}


def tree(exe, doc, *states):
    """The widgets by name after the first state and each next one patched in."""
    args = ["--state", json.dumps(states[0])]
    if len(states) > 1:
        args += ["--again-state", json.dumps(states[1])]
    if len(states) > 2:
        args += ["--again2-state", json.dumps(states[2]), "--again2-ms", "0"]
    r = subprocess.run([str(exe), "--size", f"{W}x{H}", "--dpi", "150", "--doc", str(doc)] + args, capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"test_hidden_kept: render exited {r.returncode}: {r.stderr[-300:]}")
    return {w["name"]: w for w in (json.loads(m) for m in re.findall(r"^@@W (\{.*\})$", r.stdout, re.M))}


def main():
    exe = render_binary(ROOT, "lumilang-remote", f"{W}x{H}")
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        paths = {}
        for name, d in (("kept", DOC), ("tick", TICK), ("pages", PAGES)):
            paths[name] = Path(tmp) / f"{name}.lumi.json"
            paths[name].write_text(json.dumps(d))
        on, off = {"shown": 1, "pct": 41}, {"shown": 0, "pct": 57}
        bar = tree(exe, paths["kept"], on, off).get("bar")
        if not bar or not bar.get("hidden"):
            fails.append(f"a shown bar its `hidden` hides is kept, hidden ({bar})")
        flags = ["--partial", "--ticks", "60"]
        render_at(exe, paths["kept"], W, H, flags + ["--state", json.dumps(on), "--again-state", json.dumps(off),
                                                     "--again2-state", json.dumps(dict(on, pct=57)), "--again2-ms", "500",
                                                     "--raw", f"{tmp}/back"])
        render_at(exe, paths["kept"], W, H, flags + ["--state", json.dumps(dict(on, pct=57)), "--raw", f"{tmp}/fresh"])
        if read_rgb(Path(f"{tmp}/back-{W}x{H}.rgb"), W, H) != read_rgb(Path(f"{tmp}/fresh-{W}x{H}.rgb"), W, H):
            fails.append("shown again, the kept bar draws what a fresh build of that state draws")
        if "bar" in tree(exe, paths["tick"], on, off):
            fails.append("a subtree reading `tick` is removed when hidden, not kept")
        if "p0" in tree(exe, paths["pages"], {"tab": 0}, {"tab": 1}):
            fails.append("a page its key leaves is removed, not kept")
        if "p1" in tree(exe, paths["pages"], {"tab": 0}, {"tab": 1}, {"tab": 0}):
            fails.append("a page first shown by a patch is removed when its key leaves it")
    for f in fails:
        print(f"FAIL {f}")
    print(f"test_hidden_kept: {'FAIL' if fails else 'ok'} ({len(fails)} failure(s))")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
