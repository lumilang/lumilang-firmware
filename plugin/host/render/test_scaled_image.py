"""@req UI-94 - a still image drawn at a scale is scaled once into a copy LumiLang holds and drawn 1:1, with the same pixels.

    python3 plugin/host/render/test_scaled_image.py

A 24x16 RGB565A8 picture stretched over half the screen and a bound icon stretched to a bound width are kept
scaled (lumilang_cache.inc scaled_draw()). Every step must leave nothing stale and equal a fresh build: the box
changing (relayout), the bound source changing, the theme changing. With the policy off (`--scaled-cache 0`), a
copy over a quarter of the budget (F120), no PSRAM to spare (F119), or a source changed again within seconds,
nothing is kept for it, it is counted, and the pixels are the same as with the copies.
"""
import base64
import json
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, patch_step, read_rgb, render_at, step_verdict  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import read  # noqa: E402

WIDTH, HEIGHT = 480, 320


def picture():
    """24x16 RGB565A8: a colour ramp, its alpha falling to the edges (mixed-alpha bilinear taps)."""
    width, height = 24, 16
    rgb = b"".join(struct.pack("<H", ((x * 31 // width) << 11) | ((y * 63 // height) << 5) | 12)
                   for y in range(height) for x in range(width))
    alpha = bytes(min(255, 40 * min(x, width - 1 - x, y, height - 1 - y)) for y in range(height) for x in range(width))
    head = struct.pack("<BBHHHHH", 0x19, 0x14, 0, width, height, width * 2, 0)
    return base64.b64encode(head + rgb + alpha).decode()


DOC = {"lumilang": 1, "root": {"type": "col", "width": "fill", "height": "fill", "children": [
    {"type": "image", "id": "art", "src": {"data": picture()}, "alt": "art", "width": "50%", "height": 120, "fit": "fill"},
    {"type": "image", "id": "pic", "src": {"$": "icon"}, "alt": "icon", "width": read("w"), "height": 90, "fit": "fill"}]}}
STATE = {"icon": "pause", "w": 120}
THEMES = [{"mode": "dark", "colors": {"fg": "#f0e0c0"}}, {"mode": "dark", "colors": {"fg": "#40c0ff"}}]


def phases(exe, doc, extra):
    import re
    r = render_at(exe, doc, WIDTH, HEIGHT, ["--partial", "--state", json.dumps(STATE), "--phases", "2", *extra])
    return json.loads(re.search(r"^@@PHASES (\{.*\})$", r.stdout, re.M).group(1))


def frame(exe, doc, tmp, tag, extra):
    render_at(exe, doc, WIDTH, HEIGHT, ["--partial", "--state", json.dumps(STATE), "--ticks", "10", "--raw", f"{tmp}/{tag}", *extra])
    return read_rgb(Path(f"{tmp}/{tag}-{WIDTH}x{HEIGHT}.rgb"), WIDTH, HEIGHT)


def check(label, ok):
    print(f"{'ok  ' if ok else 'FAIL'} {label}")
    return 0 if ok else 1


FLICKER = ["--again-state", json.dumps(dict(STATE, icon="play")), "--again2-state", json.dumps(STATE), "--again2-ms", "500"]
# Each run keeps no copy for some picture, counts why, and must draw the copies' pixels.
UNKEPT = [
    ("policy off: nothing kept, reported", ["--scaled-cache", "0"],
     lambda stats: not stats["enabled"] and stats["bytes"] == 0 and stats["misses"] == 0),
    ("a copy over a quarter of the budget is not kept, counted; the icon's is", ["--scaled-cache", "200000"],
     lambda stats: stats["oversized"] == 1 and stats["misses"] == 1 and stats["refused"] == 0),
    ("no PSRAM to spare refuses and counts", ["--psram-free", "0"],
     lambda stats: stats["refused"] > 0 and stats["bytes"] == 0 and stats["misses"] == 0 and stats["oversized"] == 0),
    ("a source changed again within seconds is not kept, counted", FLICKER,
     lambda stats: stats["unsteady"] == 1 and stats["misses"] == 3),
]


def kept_steps(exe, doc, tmp):
    """Copies kept, and a box, source or theme change over them equal to a fresh build."""
    on = phases(exe, doc, [])["scaled"]
    fails = check(f"two copies kept: {on}", on["enabled"] and on["misses"] == 2 and on["bytes"] > 0 and on["hits"] > 0
                  and on["refused"] == 0 and on["unsteady"] == 0 and on["oversized"] == 0)
    for step, (key, was, now) in enumerate((("w", 120, 200), ("icon", "pause", "play"))):
        ph, area, same = patch_step(exe, doc, WIDTH, HEIGHT, dict(STATE, **{key: was}), dict(STATE, **{key: now}), tmp, step)
        fails += step_verdict(f"{key} {was} -> {now}, {ph['scaled']['misses']} copies made", ph, area, same,
                              ph["scaled"]["misses"] >= 3)
    themed = [json.dumps(theme) for theme in THEMES]
    patched = frame(exe, doc, tmp, "t0", ["--theme-msg", themed[0], "--again-theme-msg", themed[1]])
    fresh = frame(exe, doc, tmp, "t1", ["--theme-msg", themed[1]])
    return fails + check("a theme change over kept copies equals the theme built fresh", patched == fresh)


def main():
    exe = clock_faces_render_binary(ROOT, f"{WIDTH}x{HEIGHT}")
    with tempfile.TemporaryDirectory() as tmp:
        doc = Path(tmp) / "scaled.lumi.json"
        doc.write_text(json.dumps(DOC))
        fails = kept_steps(exe, doc, tmp)
        base = frame(exe, doc, tmp, "on", [])
        for case, (label, extra, counted) in enumerate(UNKEPT):
            stats = phases(exe, doc, extra)["scaled"]
            fails += check(f"{label}: {stats}", counted(stats))
            fails += check(f"{label}: the same pixels", frame(exe, doc, tmp, f"unkept{case}", extra) == base)
    print(f"{4 + 2 * len(UNKEPT)} check(s), {fails} failure(s)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
