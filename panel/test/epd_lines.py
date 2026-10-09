#!/usr/bin/env python3
"""epd_lines - how a 1-bit panel draws lines, judged against centre sampling of the ideal stroke (UI-96).

    python3 panel/test/epd_lines.py [--out DIR] [--size WxH] [--show CASE,..] [--update]

Draws two test cards through the render tier's `--color epd` (mono class): a sweep of widths 1..8 px at
angles 0..90, and polylines, polygon outlines, 1 px in 100 slopes, hairlines and a 36-sample sparkline.
Each case is compared with the capsule round its centre line, a pixel ink when its centre lies within half
the width, and with itself drawn twice and drawn B to A. --out keeps the cards as 1-bit PNGs, 4 times
larger. --show prints a case as text; --update records the cards' digests in epd_lines.golden.json.
Exit 0 when no case has a defect and the cards match it, 1 otherwise.

@req UI-96
"""
import hashlib
import json
import math
import os
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "plugin" / "host" / "render"))
from render_test_util import read_rgb, render_binary  # noqa: E402

WIDTHS = (1, 2, 3, 4, 5, 8)
ANGLES = (0, 5, 15, 30, 45, 60, 75, 90)
CRITERIA = ("width", "staircase", "gap", "join", "cap", "symmetry", "vanish", "twice", "reversed")
GOLDEN = Path(__file__).with_name("epd_lines.golden.json")
CLASSES = {f"w{w}": {"stroke_color": "fg", "stroke_width": w, "fill_color": "bg"} for w in WIDTHS}
CLASSES |= {"hair": {"stroke_color": "fg", "stroke_width": "0.05mm"},
            "hairmm": {"stroke_color": "fg", "stroke_width": "0.1mm"}}


def case(name, box, pts, width, closed=False, cls=None, pad=None, more=()):
    """`pts` are whole pixels of the case's own box (x, y, w, h) in the card; `pad` the ink allowed past it;
    `more` the (box, pts) of nodes that continue the line from its last point."""
    return {"name": name, "box": box, "pts": pts, "w": width, "closed": closed, "cls": cls or f"w{width}",
            "pad": math.ceil(width / 2) + 1 if pad is None else pad, "more": list(more)}


def parts(c):
    return [(c["box"], c["pts"])] + c["more"]


def sweep():
    out = []
    for j, w in enumerate(WIDTHS):
        for i, a in enumerate(ANGLES):
            dx, dy = round(18 * math.cos(math.radians(a))), round(18 * math.sin(math.radians(a)))
            out.append(case(f"s{w}_{a}", (i * 50, j * 50, 50, 50), [(25 - dx, 25 - dy), (25 + dx, 25 + dy)], w, pad=0))
    return out


def sparkline(n, w, x, y):
    """`n` samples of a day's curve over 144x30 px: one line of 16 points can not hold them, so nodes share a joint."""
    ys = [round(15 + 9 * math.sin(i / n * 2 * math.pi * 1.3) + 4 * math.sin(i * 1.7)) for i in range(n)]
    pts = [(round(i * 143 / (n - 1)), v) for i, v in enumerate(ys)]
    nodes = []
    for lo in range(0, n - 1, 15):
        chunk = pts[lo:lo + 16]
        x0 = chunk[0][0] // 2 * 2
        nodes.append(((x + x0, y, (chunk[-1][0] + 1) // 2 * 2 - x0 + 2, 30), [(px - x0, py) for px, py in chunk]))
    return [case(f"spark{n}_w{w}", nodes[0][0], nodes[0][1], w, more=nodes[1:])]


def misc():
    out = [case(f"slope_h{w}", (6, 6 + 14 * (w - 1), 100, 10), [(0, 4), (100, 5)], w) for w in (1, 2, 3)]
    out += [case(f"slope_v{w}", (130 + 20 * (w - 1), 6, 10, 100), [(4, 0), (5, 100)], w) for w in (1, 2, 3)]
    out += [case("hair_a", (200, 6, 60, 10), [(0, 5), (60, 5)], 1, cls="hair"),
            case("hair_a_diag", (270, 6, 60, 10), [(0, 0), (60, 10)], 1, cls="hair"),
            case("hair_b", (200, 20, 60, 10), [(0, 5), (60, 5)], 1, cls="hairmm")]
    for i, w in enumerate((1, 2, 3, 5, 8)):
        out.append(case(f"zig_w{w}", (8 + 78 * i, 120, 64, 44), [(0, 40), (16, 4), (32, 40), (48, 4), (64, 40)], w))
    for i, ang in enumerate((30, 60, 90, 120, 150)):
        c, s = math.cos(math.radians(ang)), math.sin(math.radians(ang))
        out.append(case(f"join{ang}", (8 + 78 * i, 176, 72, 40), [(4, 34), (34, 34), (round(34 + 30 * c), round(34 - 30 * s))], 3))
    shapes = {"tri": [(2, 38), (20, 2), (38, 38)], "dia": [(20, 2), (38, 20), (20, 38), (2, 20)],
              "hex": [(10, 2), (30, 2), (38, 20), (30, 38), (10, 38), (2, 20)]}
    for i, w in enumerate((1, 2, 3)):
        for k, (n, p) in enumerate(shapes.items()):
            out.append(case(f"poly_{n}{w}", (6 + 44 * (3 * i + k), 222, 40, 40), p, w, closed=True))
    out += sparkline(36, 1, 6, 266)
    return out


def pct(v, of):
    return round(v / of * 100, 2)


def node_id(c, k):
    return c["name"] + "~" * k


def doc(cases, size, order=None):
    """The card as a LumiLang document; `order` is "rev" (every line B to A) or "twice" (every node drawn twice)."""
    nodes = []
    for c in cases:
        for k, ((x, y, bw, bh), pts) in enumerate(parts(c)):
            node = {"type": "polygon" if c["closed"] else "line", "class": c["cls"], "id": node_id(c, k), "width": bw,
                    "height": bh, "at": {"x": pct(x + bw / 2, size[0]), "y": pct(y + bh / 2, size[1])},
                    "points": [[pct(px, bw), pct(py, bh)] for px, py in (pts[::-1] if order == "rev" else pts)]}
            nodes += [node, node | {"id": node["id"] + "_2"}] if order == "twice" else [node]
    return {"lumilang": 1, "id": "epd_lines", "classes": CLASSES, "root": {"type": "box", "width": "fill",
            "height": "fill", "children": nodes}}


def render(exe, d, size, tmp, tag):
    """The frame as a set of ink pixels, and the widget boxes."""
    path = tmp / f"{tag}.lumi.json"
    path.write_text(json.dumps(d))
    r = subprocess.run([str(exe), "--size", f"{size[0]}x{size[1]}", "--dpi", "150", "--doc", str(path), "--color",
                        "epd", "--raw", str(tmp / tag)], capture_output=True, text=True,
                       env={**os.environ, "LUMILANG_THEME_DISPLAY": "mono", "LUMILANG_THEME": "hearth-light"})
    if r.returncode:
        sys.exit(f"epd_lines: render exit {r.returncode}\n{r.stderr[-800:]}")
    rgb = read_rgb(tmp / f"{tag}-{size[0]}x{size[1]}.rgb", *size)
    ink = {(i // 3 % size[0], i // 3 // size[0]) for i in range(0, len(rgb), 3) if rgb[i] == 0}
    boxes = {}
    for line in r.stdout.splitlines():
        if line.startswith("@@W "):
            w = json.loads(line[4:])
            boxes[w.get("name")] = (w["x"], w["y"], w["w"], w["h"])
    return ink, boxes


def seg_dist(px, py, a, b):
    dx, dy = b[0] - a[0], b[1] - a[1]
    n = dx * dx + dy * dy
    t = 0.0 if n == 0 else max(0.0, min(1.0, ((px - a[0]) * dx + (py - a[1]) * dy) / n))
    return math.hypot(px - a[0] - t * dx, py - a[1] - t * dy)


def stroke_points(c):
    """The centre line in card pixels: an odd width runs through pixel centres, an even one between pixels."""
    o = 0.5 if c["w"] % 2 else 0.0
    p = []
    for (x, y, _, _), pts in parts(c):
        p += [(x + px + o, y + py + o) for px, py in pts if not p or (x + px + o, y + py + o) != p[-1]]
    return p + p[:1] if c["closed"] else p


def region(c, size):
    p = c["pad"]
    x0, y0 = min(b[0] for b, _ in parts(c)) - p, min(b[1] for b, _ in parts(c)) - p
    x1, y1 = max(b[0] + b[2] for b, _ in parts(c)) + p, max(b[1] + b[3] for b, _ in parts(c)) + p
    return [(py, px) for py in range(max(y0, 0), min(y1, size[1])) for px in range(max(x0, 0), min(x1, size[0]))]


def near(px, py, vertices, r):
    return any(math.hypot(px + .5 - x, py + .5 - y) < r + 1.5 for x, y in vertices)


def reference(c, size):
    """Pixels whose centre lies within half the width of the centre line, and which zone each falls in."""
    p, r = stroke_points(c), c["w"] / 2
    ends = [] if c["closed"] else [p[0], p[-1]]
    joins = p[1:-1] if not c["closed"] else p[:-1]
    ink, tie, zone = set(), set(), {}
    for py, px in region(c, size):
        d = min(seg_dist(px + .5, py + .5, p[i], p[i + 1]) for i in range(len(p) - 1))
        if d < r - 0.01:
            ink.add((px, py))
        elif d < r + 0.01:
            tie.add((px, py))   # a rounding away from either: neither required nor refused
        zone[(px, py)] = "join" if near(px, py, joins, r) else "cap" if near(px, py, ends, r) else "body"
    return ink, zone, tie


def mismatch(c, seen, ref, zone, tie):
    """Pixels differing from the reference, by what they fall in: body, join, cap; and the ones missing."""
    miss, extra = ref - seen, seen - ref - tie
    count = lambda s, *zones: sum(1 for q in s if zone[q] in zones)
    bad = {"staircase": count(miss | extra, "body"), "join": count(miss | extra, "join"),
           "cap": count(miss | extra, "cap"), "gap": count(miss, "body", "join")}
    return {k: v for k, v in bad.items() if v}


def asymmetry(seen, tie, p):
    """Ink with no partner when the stroke is turned half way round its middle."""
    mid = ((p[0][0] + p[-1][0]) / 2, (p[0][1] + p[-1][1]) / 2)
    twin = lambda q: (round(2 * mid[0] - q[0] - 1), round(2 * mid[1] - q[1] - 1))
    return sum(1 for q in seen if twin(q) not in seen and q not in tie and twin(q) not in tie)


def holes(seen, p):
    """Positions along a straight stroke's long axis that hold no ink."""
    along = 0 if abs(p[1][0] - p[0][0]) >= abs(p[1][1] - p[0][1]) else 1
    lo, hi = sorted((p[0][along], p[1][along]))
    cols = {q[along] for q in seen}
    return sum(1 for k in range(math.ceil(lo - .5), math.floor(hi + .5)) if k not in cols)


def judge(c, got, size):
    """The criteria `c` fails, each with the number of pixels or positions at fault."""
    ref, zone, tie = reference(c, size)
    seen = got & zone.keys()
    bad = mismatch(c, seen, ref, zone, tie)
    p = stroke_points(c)
    straight = len(p) == 2
    if straight and asymmetry(seen, tie, p):
        bad["symmetry"] = asymmetry(seen, tie, p)
    if straight:
        bad |= width_fault(c, seen, p)
    if not seen or (straight and c["w"] == 1 and holes(seen, p)):
        bad["vanish"] = holes(seen, p) if seen else 1
    return bad


def width_fault(c, seen, p):
    """Across the body of a straight stroke the ink thickness, scaled to the perpendicular, stays within the
    width: exactly for an axis-aligned stroke, one pixel otherwise."""
    dx, dy = p[1][0] - p[0][0], p[1][1] - p[0][1]
    along = 0 if abs(dx) >= abs(dy) else 1
    cosine = max(abs(dx), abs(dy)) / math.hypot(dx, dy)
    r = c["w"] / 2
    lo, hi = sorted((p[0][along], p[1][along]))
    worst = 0.0
    for k in range(math.ceil(lo + r + .5), math.floor(hi - r - .5)):
        n = sum(1 for q in seen if q[along] == k)
        worst = max(worst, abs(n * cosine - c["w"]))
    return {"width": round(worst, 2)} if worst > (0 if cosine == 1 else 1) else {}


def show(c, got, size):
    """The case as text: # both, + drawn only, - centre sampling only."""
    ref = reference(c, size)[0]
    r = region(c, size)
    for py in range(min(q[0] for q in r), max(q[0] for q in r) + 1):
        print("".join(("#" if (px, py) in got else "-") if (px, py) in ref else "+" if (px, py) in got else "."
                      for px in range(min(q[1] for q in r), max(q[1] for q in r) + 1)))


def png(path, ink, size, k):
    """A 1-bit greyscale PNG of the frame, each pixel k times larger."""
    w, h = size
    rows = []
    for y in range(h):
        row = bytearray((w * k + 7) // 8)
        for x in range(w):
            if (x, y) not in ink:
                for j in range(k):
                    bit = x * k + j
                    row[bit >> 3] |= 0x80 >> (bit & 7)
        rows += [b"\0" + bytes(row)] * k

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w * k, h * k, 1, 0, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(b"".join(rows), 9)) + chunk(b"IEND", b""))


def digest(ink, size):
    return hashlib.sha256("\n".join("".join("#" if (x, y) in ink else "." for x in range(size[0]))
                                    for y in range(size[1])).encode()).hexdigest()


def run(size, tmp, out=None, scale=4, show_cases=()):
    """({case: faults}, the number of cases, {card: sha256 of its frame}) over both cards."""
    exe = render_binary(ROOT, "clock-faces", f"{size[0]}x{size[1]}")
    faults, total, cards = {}, 0, {}
    for card, cases in (("sweep", sweep()), ("misc", misc())):
        got, boxes = render(exe, doc(cases, size), size, tmp, card)
        twice = set()   # the pool holds about 90 nodes: drawn twice, in halves
        for h in range(0, len(cases), 24):
            twice |= render(exe, doc(cases[h:h + 24], size, "twice"), size, tmp, f"{card}-twice{h}")[0]
        rev, _ = render(exe, doc(cases, size, "rev"), size, tmp, card + "-rev")
        for c in cases:
            for k, (box, _) in enumerate(parts(c)):
                if boxes.get(node_id(c, k)) != tuple(box):
                    sys.exit(f"epd_lines: {node_id(c, k)} laid out at {boxes.get(node_id(c, k))}, wanted {box}")
            bad = judge(c, got, size)
            area = {(px, py) for py, px in region(c, size)}
            for crit, other in (("twice", twice), ("reversed", rev)):
                if (other & area) != (got & area):
                    bad[crit] = len((other & area) ^ (got & area))
            faults[c["name"]] = bad
            if c["name"] in show_cases:
                print(c["name"], bad)
                show(c, got, size)
            total += 1
        cards[card] = digest(got, size)
        if out:
            png(out / f"{card}.png", got, size, scale)
    return faults, total, cards


def table(faults, total):
    lines = [f"{'criterion':<10} {'cases failing':>14}  of {total} cases"]
    for crit in CRITERIA:
        names = [n for n, f in faults.items() if crit in f]
        lines.append(f"{crit:<10} {len(names):>14}  {', '.join(names[:6])}{' ...' if len(names) > 6 else ''}")
    return "\n".join(lines)


def check(out=None, size=(400, 300), update=False, show_cases=()):
    """Print the verdict; the number of failures: cases with a defect, and cards that differ from the golden."""
    with tempfile.TemporaryDirectory() as tmp:
        if out:
            out.mkdir(parents=True, exist_ok=True)
        faults, total, cards = run(size, Path(tmp), out, show_cases=show_cases)
    bad = {n: f for n, f in faults.items() if f}
    for n, f in bad.items():
        print(f"FAIL  lines: {n}: {f}")
    if bad:
        print(table(faults, total))
    key = f"{size[0]}x{size[1]}"
    gold = json.loads(GOLDEN.read_text()) if GOLDEN.exists() else {}
    if update:
        GOLDEN.write_text(json.dumps(gold | {key: cards}, indent=1) + "\n")
        gold = {key: cards}
    moved = [c for c in cards if gold.get(key, {}).get(c) != cards[c]]
    for c in moved:
        print(f"FAIL  lines: card {c} differs from {GOLDEN.name} (python3 panel/test/epd_lines.py --update)")
    if not bad and not moved:
        print(f"ok    lines: {total} cases on centre-sampled strokes: width, edges, joins, caps, symmetry, "
              "drawn twice, drawn B to A")
    return len(bad) + len(moved)


def main():
    a = sys.argv[1:]
    if a and a[0] in ("-h", "--help"):
        print(__doc__.strip())
        return 0
    arg = lambda name, dflt: a[a.index(name) + 1] if name in a else dflt
    size = tuple(int(v) for v in arg("--size", "400x300").split("x"))
    out = Path(arg("--out", "")) if "--out" in a else None
    fails = check(out, size, "--update" in a, arg("--show", "").split(","))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
