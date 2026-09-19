"""@req UI-37 - a route follows the layout: the same document at two display
sizes puts the connector between its two elements both times, and a
connector takes no layout cell.

    python3 plugin/host/render/test_route_layout.py

Tier 2 (host LVGL). The frame is sampled where the straight route must be -
between a's east side centre and b's west side centre, read off the @@W
tree the same render prints - and compared with the background.
"""
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, read_rgb  # noqa: E402

DOC = ROOT / "lumilang" / "fixtures" / "route.lumi.json"
SIZES = ((320, 240), (480, 320))


def render(exe, tmp, w, h, doc):
    prefix = Path(tmp) / f"rt{w}"
    r = subprocess.run([str(exe), "--size", f"{w}x{h}", "--doc", str(doc), "--raw", str(prefix)],
                       capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"render: exit {r.returncode}\n{r.stdout}\n{r.stderr}")
    widgets = [json.loads(ln[4:]) for ln in r.stdout.splitlines() if ln.startswith("@@W ")]
    routes = [json.loads(ln[8:]) for ln in r.stdout.splitlines() if ln.startswith("@@ROUTE ")]
    return read_rgb(Path(f"{prefix}-{w}x{h}.rgb"), w, h), widgets, routes[-1] if routes else None


def px(frame, w, x, y):
    i = (y * w + x) * 3
    return tuple(frame[i:i + 3])


def main():
    fails = 0
    with tempfile.TemporaryDirectory() as tmp:
        exe = clock_faces_render_binary(ROOT, "320x240")
        control = json.loads(DOC.read_text())
        control["root"]["children"] = control["root"]["children"][1:]
        cpath = Path(tmp) / "control.lumi.json"
        cpath.write_text(json.dumps(control))
        for w, h in SIZES:
            frame, widgets, routes = render(exe, tmp, w, h, DOC)
            by = {d["name"]: d for d in widgets}
            a, b = by["a"], by["b"]
            y = a["y"] + a["h"] // 2
            x0, x1 = a["x"] + a["w"], b["x"]
            bg = px(frame, w, 2, 2)
            mid = px(frame, w, (x0 + x1) // 2, y)
            quarter = px(frame, w, x0 + (x1 - x0) // 4, y)
            off = px(frame, w, (x0 + x1) // 2, y + 12)
            if mid == bg or quarter != mid:
                print(f"FAIL {w}x{h}: no stroke between a and b at y={y} (mid {mid}, quarter {quarter}, bg {bg})")
                fails += 1
            if off != bg:
                print(f"FAIL {w}x{h}: something painted 12 px below the straight route (a bent path?)")
                fails += 1
            if not routes or routes["routes"] != 1 or routes["short"]:
                print(f"FAIL {w}x{h}: @@ROUTE says {routes}, wanted one route and no short side")
                fails += 1
            _, cw, _ = render(exe, tmp, w, h, cpath)
            cby = {d["name"]: d for d in cw}
            if any((cby[k]["x"], cby[k]["y"]) != (by[k]["x"], by[k]["y"]) for k in ("a", "b")):
                print(f"FAIL {w}x{h}: the connector moved its targets - it took a layout cell")
                fails += 1
    print(f"route-layout: {len(SIZES) * 4 - fails}/{len(SIZES) * 4} checks, {fails} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    os.environ.setdefault("LUMILANG_THEME_DISPLAY", "colour")
    sys.exit(main())
