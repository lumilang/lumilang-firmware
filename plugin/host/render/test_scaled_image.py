"""@req UI-94 - a still image drawn at a scale is scaled once into a copy LumiLang holds and drawn 1:1, with the same pixels.

    python3 plugin/host/render/test_scaled_image.py

A 24x16 RGB565A8 picture stretched over half the screen and a bound icon stretched to a bound width are kept
scaled (lumilang_cache.inc scaled_draw()); a third image says `"cache": false`. Every step must leave nothing stale and
equal a fresh build: the box changing (relayout), the bound source changing, the theme changing. With the policy
off (`--scaled-cache 0`) or a budget too small for a copy, nothing is kept or it is refused and counted (F119),
and the pixels are the same as with the copies.
"""
import base64
import json
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, patch_step, read_rgb, render_at, step_verdict  # noqa: E402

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
    {"type": "image", "id": "pic", "src": {"$": "icon"}, "alt": "icon", "width": {"$": "w"}, "height": 90, "fit": "fill"},
    {"type": "image", "id": "off", "src": "play", "alt": "off", "width": 70, "height": 70, "fit": "fill", "cache": False}]}}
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


def main():
    exe = clock_faces_render_binary(ROOT, f"{WIDTH}x{HEIGHT}")
    fails = 0
    with tempfile.TemporaryDirectory() as tmp:
        doc = Path(tmp) / "scaled.lumi.json"
        doc.write_text(json.dumps(DOC))
        on = phases(exe, doc, [])["scaled"]
        fails += check(f"two copies kept, not the cache:false image: {on}", on["enabled"] and on["misses"] == 2
                       and on["bytes"] > 0 and on["hits"] > 0 and on["refused"] == 0)
        for n, (key, was, now) in enumerate((("w", 120, 200), ("icon", "pause", "play"))):
            ph, area, same = patch_step(exe, doc, WIDTH, HEIGHT, dict(STATE, **{key: was}), dict(STATE, **{key: now}), tmp, n)
            fails += step_verdict(f"{key} {was} -> {now}, {ph['scaled']['misses']} copies made", ph, area, same,
                                  ph["scaled"]["misses"] >= 3)
        themed = [json.dumps(t) for t in THEMES]
        patched = frame(exe, doc, tmp, "t0", ["--theme-msg", themed[0], "--again-theme-msg", themed[1]])
        fresh = frame(exe, doc, tmp, "t1", ["--theme-msg", themed[1]])
        fails += check("a theme change over kept copies equals the theme built fresh", patched == fresh)
        base = frame(exe, doc, tmp, "on", [])
        off = phases(exe, doc, ["--scaled-cache", "0"])["scaled"]
        fails += check(f"policy off: nothing kept, reported: {off}", not off["enabled"] and off["bytes"] == 0
                       and off["misses"] == 0)
        fails += check("policy off draws the same pixels", frame(exe, doc, tmp, "off", ["--scaled-cache", "0"]) == base)
        tight = phases(exe, doc, ["--scaled-cache", "1000"])["scaled"]
        fails += check(f"a budget too small refuses and counts: {tight}", tight["refused"] > 0 and tight["bytes"] == 0 and tight["misses"] == 0)
        fails += check("refused copies draw the same pixels", frame(exe, doc, tmp, "tight", ["--scaled-cache", "1000"]) == base)
    print(f"7 check(s), {fails} failure(s)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
