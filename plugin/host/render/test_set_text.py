"""@req UI-42 - a `set` value prints as double evaluation prints it, though an expression computes in single precision.

    python3 plugin/host/render/test_set_text.py

A tap's `set` writes an expression's result as text into a state key, which a label shows and a server is told.
Two taps whose float results would print differently: `a - b` over -300 and -299.4 (float's cancellation reads
-0.600006) and `x + 0.5` over 9999.65 (float reads 10000.2 at six digits). Each label must read the double text.
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary  # noqa: E402

TAPS = {"d": ("diff", {"expr": "a - b"}, "-0.6"), "p": ("t", {"expr": "x + 0.5"}, "10000.1")}
DOC = {"lumilang": 1, "id": "settext", "root": {"type": "col", "children": [
    *({"type": "box", "id": t, "width": 120, "height": 40, "on": {"tap": {"set": {key: v}}}} for t, (key, v, _) in TAPS.items()),
    *({"type": "label", "id": f"l{t}", "text": {"$": key}} for t, (key, _, _) in TAPS.items())]}}
STATE = {"a": -300, "b": -299.4, "x": 9999.65, "diff": 0, "t": 0}


def rows_of(out):
    return [json.loads(m) for m in re.findall(r"^@@W (\{.*\})$", out, re.M)]


def main():
    exe = clock_faces_render_binary(ROOT, "480x320")
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        doc = Path(tmp) / "settext.lumi.json"
        doc.write_text(json.dumps(DOC))
        args = [str(exe), "--size", "480x320", "--state", json.dumps(STATE), "--doc", str(doc)]
        tree = subprocess.run(args, capture_output=True, text=True)
        if tree.returncode:
            sys.exit(f"test_set_text: the tree render exited {tree.returncode}: {tree.stderr[-300:]}")
        boxes = {w["name"]: w for w in rows_of(tree.stdout)}
        for tap, (_, _, want) in TAPS.items():
            b = boxes.get(tap)
            if not b:
                sys.exit(f"test_set_text: no box {tap} in the tree render")
            r = subprocess.run(args + ["--tap", f"{b['x'] + b['w'] // 2},{b['y'] + b['h'] // 2}"], capture_output=True, text=True)
            got = [w.get("text") for w in rows_of(r.stdout) if w.get("name") == f"l{tap}"]
            if r.returncode or got != [want]:
                fails.append(f"a tap on {tap} sets its key to {want!r}; its label reads {got} (exit {r.returncode})")
    for f in fails:
        print(f"FAIL {f}")
    print(f"test_set_text: {'FAIL' if fails else 'ok'} ({len(fails)} failure(s))")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
