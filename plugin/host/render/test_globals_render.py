"""@req UI-89 - a host's globals reach the picture, a moved one patches in place, one that flips a
`hidden` builds that node in place (UI-15) or, where a route holds the screen's anchors, the screen, and
the harness refuses a global the document does not declare.

    python3 plugin/host/render/test_globals_render.py
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, render_binary  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import calc, read  # noqa: E402

HARNESS = ROOT / "plugin" / "host" / "harness.py"
SIZE = "320x240"
DOC = {"lumilang": 1, "id": "gl", "globals": {"g.time.hour": 12},
       "root": {"type": "col", "width": "fill", "height": "fill", "padding": "3mm", "children": [
           {"type": "label", "id": "h", "text": read("g.time.hour")},
           {"type": "label", "id": "night", "text": "NIGHT", "hidden": calc("g.time.hour < 18")}]}}
ROUTED = dict(DOC, root=dict(DOC["root"], children=DOC["root"]["children"] + [
    {"type": "label", "id": "a", "text": "a"}, {"type": "line", "route": {"from": "h", "to": "a"}}]))


def harness(directory, name, globals_text, doc=True):
    prefix = Path(directory) / name
    document = ["--doc", str(Path(directory) / "doc.json")] if doc else []
    r = subprocess.run([sys.executable, str(HARNESS), "render", "calculator", "--size", SIZE, "--png", str(prefix),
                        "--no-tree", *document, "--globals", globals_text],
                       cwd=ROOT, capture_output=True, text=True)
    png = Path(f"{prefix}-{SIZE}.png")
    return r.returncode, r.stdout + r.stderr, png.read_bytes() if png.exists() else b""


def harness_checks(tmp):
    """Through harness.py: the picture follows the globals, and a global the contract or document lacks is refused."""
    fails = []
    rc_n, out_n, noon = harness(tmp, "noon", '{"g.time.hour": 12}')
    rc_m, out_m, night = harness(tmp, "night", '{"g.time.hour": 23}')
    if rc_n or rc_m or not noon or noon == night:
        fails.append(f"noon and 23:00 should both render and differ ({rc_n}, {rc_m})\n{out_n}\n{out_m}")
    for bad, why in (('{"g.time.minute": 1}', "does not declare"), ('{"g.time.hours": 1}', "did you mean"),
                     ('{"g.time.hour": 24}', "runs 0..23")):
        rc, out, _ = harness(tmp, "bad", bad)
        if rc == 0 or why not in out:
            fails.append(f"--globals {bad} should be refused with '{why}': {rc}\n{out}")
    exit_code, output, _ = harness(tmp, "own", '{"g.time.hour": 1}', doc=False)
    if exit_code == 0 or "does not declare 'g.time.hour'" not in output:
        fails.append(f"the calculator's own view declares no g.time.hour, so --globals should be refused: {exit_code}\n{output}")
    return fails


def again_checks(tmp):
    """Straight to host_render: a moved global patches in place, one that flips `hidden` builds that node in
    place, and with a route on the screen rebuilds it."""
    fails = []
    exe = render_binary(ROOT, "calculator", SIZE)
    for doc, again, rebuilt in (("doc", '{"g.time.hour": 13}', "false"), ("doc", '{"g.time.hour": 20}', "false"),
                                ("routed", '{"g.time.hour": 20}', "true")):
        r = subprocess.run([str(exe), "--size", SIZE, "--doc", str(Path(tmp) / f"{doc}.json"), "--no-tree",
                            "--globals", '{"g.time.hour": 12}', "--again-globals", again],
                           capture_output=True, text=True)
        line = next((ln for ln in r.stdout.splitlines() if ln.startswith("@@GLOBALS ")), "")
        got = json.loads(line[10:]) if line else {}
        if r.returncode or got.get("took") != 1 or json.dumps(got.get("rebuilt")) != rebuilt:
            fails.append(f"{doc} --again-globals {again}: want rebuilt {rebuilt}, got {line or r.stderr}")
    return fails


def declared_checks(directory):
    """Straight to host_render: a key the built view does not declare (a plugin's view, known only once built)
    draws no frame."""
    fails = []
    binary = render_binary(ROOT, "calculator", SIZE)
    for keys, want in (("g.time.hour", 0), ("g.time.hour,g.time.minute", 2)):
        result = subprocess.run([str(binary), "--size", SIZE, "--doc", str(Path(directory) / "doc.json"), "--no-tree",
                                 "--globals", '{"g.time.hour": 12}', "--globals-declared", keys],
                                capture_output=True, text=True)
        if result.returncode != want or (want and "'g.time.minute'" not in result.stderr):
            fails.append(f"--globals-declared {keys}: want exit {want}, got {result.returncode}\n{result.stderr}")
    return fails


def main():
    with tempfile.TemporaryDirectory() as tmp:
        (Path(tmp) / "doc.json").write_text(json.dumps(DOC))
        (Path(tmp) / "routed.json").write_text(json.dumps(ROUTED))
        fails = harness_checks(tmp) + again_checks(tmp) + declared_checks(tmp)
    for f in fails:
        print("FAIL:", f)
    print("test_globals_render:", "ok" if not fails else f"{len(fails)} failed")
    return 1 if fails else 0

if __name__ == "__main__":
    sys.exit(main())
