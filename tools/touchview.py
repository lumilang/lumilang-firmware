#!/usr/bin/env python3
"""touchview - the touch areas of a LumiLang document drawn over its render (UI-88, UI-64), host tooling only.

    python3 tools/touchview.py DOC [--state FILE] [--size 480x320] [--dpi 165] [--out OUT.png]

Needs Pillow. Renders DOC through render-debug.wasm (`python3 tools/wasmsim/wasmsim.py build --debug`), whose tree dump carries `grab`,
`hit` and `outline`, and writes OUT.png: every node that takes a press gets a colour, a translucent fill where a finger
lands exactly, a lighter one in its pad, and a white line round its drawn box. Nothing of it is in the firmware.
"""
import argparse
import json
import subprocess
import sys
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "lumilang"))
import uihit  # noqa: E402

COLOURS = [(230, 60, 60), (60, 160, 240), (60, 200, 90), (240, 190, 40), (190, 90, 230), (40, 210, 210)]


def render(doc, size, dpi, state, png):
    build = ROOT / "tools" / "wasmsim" / "build"
    argv = [str(build / "wasmrun"), "--dir", str(ROOT), "--dir", str(build), "--", str(build / "render-debug.wasm"),
            "--size", size, "--dpi", str(dpi), "--shape", "rect", "--nav", "gesture", "--scale", "1", "--tick", "1000",
            "--seed", "1", "--doc", str(Path(doc).resolve()), "--png", str(Path(png).resolve())]
    if state:
        argv += ["--state", str(Path(state).resolve())]
    out = subprocess.run(argv, capture_output=True, text=True, check=True).stdout
    return [json.loads(line[3:]) for line in out.splitlines() if line.startswith("@@W ")]


def targets(rows):
    return [r for r in rows if r.get("clickable") and (r.get("emit") or r.get("emit_hold") or r.get("drag"))]


def inside(r, x, y, pad):
    """The press lands on `r` at panel pixel (x, y), exactly (pad 0) or in its pad too."""
    if r.get("outline"):
        return uihit.outline_contains(r["outline"], x - r["x"], y - r["y"], pad, r.get("pad_y", pad) if pad else 0)
    if r.get("hit"):
        return uihit.contains(r["hit"], r["w"], r["h"], x - r["x"], y - r["y"])
    gx, gy, gw, gh = r["grab"] if (pad and r.get("grab")) else (r["x"], r["y"], r["w"], r["h"])
    return gx <= x < gx + gw and gy <= y < gy + gh


def paint(px, size, r, c):
    """Fill r's exact area (strong) and its pad ring (light) into the layer's pixels."""
    pad = r.get("pad", 0) if r.get("outline") else 0
    down = r.get("pad_y", pad) if r.get("outline") else 0
    grab = r.get("grab")
    gx, gy, gw, gh = grab if grab and not r.get("outline") else (r["x"] - pad, r["y"] - down, r["w"] + 2 * pad, r["h"] + 2 * down)
    for y in range(max(0, gy), min(size[1], gy + gh)):
        for x in range(max(0, gx), min(size[0], gx + gw)):
            if inside(r, x, y, 0):
                px[x, y] = c + (110,)
            elif r.get("outline") and inside(r, x, y, pad) or not r.get("outline") and not r.get("hit"):
                px[x, y] = c + (50,)


def overlay(img, rows):
    layer = Image.new("RGBA", img.size, (0, 0, 0, 0))
    for k, r in enumerate(targets(rows)):
        paint(layer.load(), img.size, r, COLOURS[k % len(COLOURS)])
    out = Image.alpha_composite(img.convert("RGBA"), layer)
    d = ImageDraw.Draw(out)
    for k, r in enumerate(targets(rows)):
        d.rectangle([r["x"], r["y"], r["x"] + max(r["w"], 1) - 1, r["y"] + max(r["h"], 1) - 1], outline=(255, 255, 255, 150))
        d.text((r["x"] + 2, r["y"] + 2), r["name"], fill=COLOURS[k % len(COLOURS)] + (255,))
    return out.convert("RGB")


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    ap.add_argument("doc")
    ap.add_argument("--state")
    ap.add_argument("--size", default="480x320")
    ap.add_argument("--dpi", type=int, default=165)
    ap.add_argument("--out", default="touchview.png")
    a = ap.parse_args(argv)
    prefix = Path(a.out).with_suffix(".base")
    rows = render(a.doc, a.size, a.dpi, a.state, prefix)
    base = Path(f"{prefix}-{a.size}.png")
    overlay(Image.open(base), rows).save(a.out)
    for r in targets(rows):
        kind = "hit" if r.get("hit") else "grab %s" % r.get("grab")
        if r.get("outline"):
            kind = "outline+pad %s" % r.get("pad", 0) + (" x %s" % r["pad_y"] if "pad_y" in r else "")
        print(f"{r['name']:10} box {r['x']},{r['y']} {r['w']}x{r['h']}  {kind}")
    print("wrote", a.out)


if __name__ == "__main__":
    main(sys.argv[1:])
