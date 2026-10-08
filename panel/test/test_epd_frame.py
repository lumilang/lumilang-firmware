#!/usr/bin/env python3
"""test_epd_frame - the e-paper frame: its bytes, and every screen in black and white.

    python3 panel/test/test_epd_frame.py [--frame-only] [--out DIR]

1. Builds test_epd_frame.c against harness.py's host LVGL with panel/main/epd_frame.h
   and runs it: the pack, the wire, what LVGL hands the pack.
2. Boots the shipped set as the NM-EPD-420 with a stored dark theme (HOST_EPD=1
   LUMILANG_THEME=hearth-dark, scenarios/epd-pure.yml: home, the plugin list, settings,
   each light, no label cut short, and idle for 60 s with no flush) and renders lumilang/examples through the render
   tier's `--color epd`, mono class. A pixel neither black nor white fails, counted
   and named by the deepest widget it falls in. --out keeps the pictures.
Exit 0 passed, 1 failed, 2 could not build.

@req HW-23 @req UI-96 @req UI-97
"""
import json
import os
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "plugin" / "host"))
sys.path.insert(0, str(ROOT / "plugin" / "host" / "render"))
import harness  # noqa: E402
from render_test_util import png_rgb, read_rgb, render_binary  # noqa: E402

W, H = 400, 300   # boards/nm-epd-420.yml
SCENARIO = ROOT / "plugin" / "host" / "scenarios" / "epd-pure.yml"
EXAMPLES = ("clock-face", "bar-progress", "energy-flow", "espresso")


def frame_test():
    try:
        lib = harness.build_lvgl(quiet=True)
        exe = harness.BUILD / "test_epd_frame"
        flags = [harness.OPT, "-std=gnu17", "-g", f"-I{ROOT / 'panel' / 'main'}"] + harness.lv_flags()
        objs, _ = harness.compile_all([(ROOT / "panel" / "test" / "test_epd_frame.c", "test_epd_frame")], flags,
                                      harness.BUILD / "obj-epd-frame", "test_epd_frame")
        harness.link(objs, exe, extra=[str(lib), f"-Wl,-rpath,{lib.parent}"])
    except harness.Refused as e:
        print(f"test_epd_frame: could not build: {e}", file=sys.stderr)
        return 2
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    print(r.stdout + r.stderr, end="")
    return 1 if r.returncode else 0


def blame(widgets, pts):
    """Each offending pixel charged to the deepest, then smallest, widget box holding it."""
    who = Counter()
    for x, y in pts:
        hit = [w for w in widgets if w["x"] <= x < w["x"] + w["w"] and w["y"] <= y < w["y"] + w["h"]]
        w = max(hit, key=lambda w: (w.get("depth", 0), -w["w"] * w["h"])) if hit else None
        who["(no widget)" if not w else
            f"{w['type']} '{w['name']}' {w['x']},{w['y']} {w['w']}x{w['h']} font={w.get('font')} "
            f"fg={w.get('fg')} bg={w.get('bg')} scrollbar={w.get('scrollbar')} text={w.get('text', '')[:24]!r}"] += 1
    return who


def verdict(label, pts, widgets):
    if not pts:
        print(f"ok    {label}: black and white")
        return 0
    print(f"FAIL  {label}: {len(pts)} pixels neither black nor white")
    for name, n in blame(widgets, pts).most_common(8):
        print(f"        {n:6d}  {name}")
    return 1


def screens(out):
    r = subprocess.run([sys.executable, str(ROOT / "plugin" / "host" / "harness.py"), "os", "--scenario",
                        str(SCENARIO), "--out", str(out)], capture_output=True, text=True,
                       env={**os.environ, "HOST_EPD": "1", "LUMILANG_THEME": "hearth-dark"})
    if r.returncode:
        print(r.stdout[-2000:] + r.stderr[-2000:])
        return None
    shots = sorted(out.glob("[0-9][0-9]-*.png"))
    fails = 0 if shots else 1
    for png in shots:
        rgb = png_rgb(png, W, H)
        widgets = json.loads(png.with_suffix(".json").read_text())["widgets"]
        pts = [(i // 3 % W, i // 3 // W) for i in range(0, len(rgb), 3) if rgb[i:i + 3] == b"\xff\0\0"]
        fails += verdict(png.stem, pts, widgets)
        cut = cut_labels(widgets)
        if cut:
            print(f"FAIL  {png.stem}: text cut at 400x300: {cut}")
            fails += 1
    return fails


def cut_labels(widgets):
    """Labels ellipsised (LVGL writes the dots into the text it reports) or outside an ancestor below the nearest
    scroller. UI-97"""
    cut, chain = [], []
    for w in widgets:
        chain = chain[:w.get("depth", 0)] + [w]
        near = []
        for a in reversed(chain[:-1]):
            if a["scroll"]:
                break
            near.append(a)
        out = any(w["x"] < a["x"] or w["y"] < a["y"] or w["x"] + w["w"] > a["x"] + a["w"] or
                  w["y"] + w["h"] > a["y"] + a["h"] for a in near)
        if w["type"] == "label" and w["text"] and (w["text"].endswith("...") or out):
            cut.append(w["text"])
    return cut


def examples(out):
    exe = render_binary(ROOT, "clock-faces", f"{W}x{H}")
    fails = 0
    for ex in EXAMPLES:
        d = ROOT / "lumilang" / "examples" / ex
        st = d / f"{ex}.state.json"
        args = [str(exe), "--size", f"{W}x{H}", "--dpi", "150", "--doc", str(d / f"{ex}.lumi.json"),
                "--color", "epd", "--raw", str(out / ex), "--png", str(out / ex)]
        r = subprocess.run(args + (["--state", st.read_text()] if st.exists() else []), capture_output=True,
                           text=True, env={**os.environ, "LUMILANG_THEME_DISPLAY": "mono"})
        if r.returncode:
            print(f"FAIL  {ex}: render exit {r.returncode}\n{r.stderr[-800:]}")
            fails += 1
            continue
        rgb = read_rgb(out / f"{ex}-{W}x{H}.rgb", W, H)
        pts = [(i // 3 % W, i // 3 // W) for i in range(0, len(rgb), 3) if rgb[i] not in (0, 255)]
        widgets = [json.loads(line[4:]) for line in r.stdout.splitlines() if line.startswith("@@W ")]
        fails += verdict(f"example {ex}", pts, widgets)
    return fails


def main():
    a = sys.argv[1:]
    if a and a[0] in ("-h", "--help"):
        print(__doc__.strip())
        return 0
    rc = frame_test()
    if rc == 2 or "--frame-only" in a:
        return rc
    keep = a[a.index("--out") + 1] if "--out" in a else None
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(keep or tmp)
        out.mkdir(parents=True, exist_ok=True)
        fails = screens(out / "os")
        if fails is None:
            print("test_epd_frame: the e-paper scenario did not run", file=sys.stderr)
            return 2
        fails += examples(out) + rc
    print(f"{'FAIL' if fails else 'ok   '} test_epd_frame: UI-96, {fails} screen(s) not black and white")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
