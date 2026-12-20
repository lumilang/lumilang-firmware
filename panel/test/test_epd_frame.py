#!/usr/bin/env python3
"""test_epd_frame - the e-paper frame: its bytes, and every screen in black and white.

    python3 panel/test/test_epd_frame.py [--frame-only] [--faces T,D] [--out DIR]

1. Builds test_epd_frame.c against harness.py's host LVGL with panel/main/epd_frame.h
   and runs it: the pack, the wire, what LVGL hands the pack, and a text's and a run's letter and line space as LVGL
   measures them (UI-7). The code screen of a board without touch is test_confirm_pattern.py's.
2. Boots the shipped set as the NM-EPD-420 with a stored dark theme (HOST_EPD=1
   LUMILANG_THEME=hearth-dark, scenarios/epd-pure.yml: home, the plugin list, settings,
   each light, no label cut short, and idle for 60 s with no flush) and renders lumilang/examples through the render
   tier's `--color epd`, mono class. A pixel neither black nor white fails, counted
   and named by the deepest widget it falls in. Once per mono face option (LUMILANG_MONO_FACES,
   theme/lumilang_fonts.h: D, the default, and T; --faces picks some), under DIR/<option>/.
3. Edges (panel/test/epd_crisp.lumi.json): circles mirror-symmetric on both axes, strokes
   whole pixels and no thinner than 1, filled shapes one run a row, equal flex cells equal,
   stems unbroken, no isolated ink pixel. --out keeps the pictures.
4. Presses three step keys 70 ms apart on the same board (scenarios/epd-key-burst.yml, HOST_EPD=1): no frame until
   the burst's last key, then one; three keys a second apart draw one each (UI-101).
5. Renders the same examples as a tri-colour board (`--color epd-bwy`, `epd-bwr`): every pixel one of the three
   inks as LVGL's RGB565 widens them, no dither, no blend; and lumilang's `light` token lands on the yellow ink.
Exit 0 passed, 1 failed (a screen, or the e-paper scenario stopped before its end), 2 could not build.

@req HW-23 @req UI-96 @req UI-97 @req HW-46 @req UI-102 @req UI-101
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
BURST = ROOT / "plugin" / "host" / "scenarios" / "epd-key-burst.yml"
EXAMPLES = ("clock-face", "bar-progress", "energy-flow", "espresso")
CRISP = ROOT / "panel" / "test" / "epd_crisp.lumi.json"
FACES = ("D", "T")
STROKES = {"h1": 1, "h2": 2, "h3": 3, "ht": 1, "v1": 1, "v2": 2, "v3": 3}   # ht: 0.1 mm, under a pixel


def frame_test():
    try:
        lib = harness.build_lvgl(quiet=True, depth=harness.WITH_OBJECTS)
        exe = harness.BUILD / "test_epd_frame"
        flags = ([harness.OPT, "-std=gnu17", "-g", f"-I{ROOT / 'panel' / 'main'}", f"-I{ROOT / 'components' / 'board_io' / 'include'}",
                  f"-I{harness.HOST / 'shim'}"]
                 + [f"-I{path}" for path in harness.ENGINE_INCS + [harness.lwjson_dir()]] + harness.lv_flags(harness.WITH_OBJECTS) + harness.MONO_FLAGS)
        sources = [ROOT / "panel" / "test" / "test_epd_frame.c"]
        sources += harness.engine_sources() + [harness.PORT_HOST_SRC, harness.lwjson_source()]   # its texts are LumiLang's, in the faces it draws with
        objects, _ = harness.compile_all([(path, "epd_frame__" + path.stem) for path in sources], flags,
                                      harness.BUILD / "obj-epd-frame", "test_epd_frame")
        harness.link(objects, exe, extra=[str(lib), f"-Wl,-rpath,{lib.parent}"])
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


def screens(out, faces):
    r = subprocess.run([sys.executable, str(ROOT / "plugin" / "host" / "harness.py"), "os", "--scenario",
                        str(SCENARIO), "--out", str(out)], capture_output=True, text=True,
                       env={**os.environ, "HOST_EPD": "1", "LUMILANG_THEME": "hearth-dark", "LUMILANG_MONO_FACES": faces})
    if r.returncode:
        print(r.stdout[-2000:] + r.stderr[-2000:])
        return None
    shots = sorted(out.glob("[0-9][0-9]-*.png"))
    fails = 0 if shots else 1
    for png in shots:
        rgb = png_rgb(png, W, H)
        widgets = json.loads(png.with_suffix(".json").read_text())["widgets"]
        pts = [(i // 3 % W, i // 3 // W) for i in range(0, len(rgb), 3) if rgb[i:i + 3] == b"\xff\0\0"]
        fails += verdict(f"{faces} {png.stem}", pts, widgets)
        cut = cut_labels(widgets)
        if cut:
            print(f"FAIL  {faces} {png.stem}: text cut at 400x300: {cut}")
            fails += 1
    return fails


def key_burst(out):
    """UI-101: a burst of keys draws no frame until its last key, then one; keys apart draw one each."""
    r = subprocess.run([sys.executable, str(ROOT / "plugin" / "host" / "harness.py"), "os", "--scenario", str(BURST),
                        "--out", str(out)], capture_output=True, text=True, env={**os.environ, "HOST_EPD": "1"})
    if r.returncode:
        print(r.stdout[-2000:] + r.stderr[-2000:])
        print("FAIL  key burst: UI-101, the e-paper key burst's frames are not as epd-key-burst.yml expects")
        return 1
    print("ok    key burst: three keys 70 ms apart drew once, after the last")
    return 0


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


def examples(out, faces):
    exe = render_binary(ROOT, "clock-faces", f"{W}x{H}")
    fails = 0
    for ex in EXAMPLES:
        d = ROOT / "lumilang" / "examples" / ex
        st = d / f"{ex}.state.json"
        args = [str(exe), "--size", f"{W}x{H}", "--dpi", "150", "--doc", str(d / f"{ex}.lumi.json"),
                "--color", "epd", "--raw", str(out / ex), "--png", str(out / ex)]
        r = subprocess.run(args + (["--state", st.read_text()] if st.exists() else []), capture_output=True,
                           text=True, env={**os.environ, "LUMILANG_THEME_DISPLAY": "mono", "LUMILANG_MONO_FACES": faces})
        if r.returncode:
            print(f"FAIL  {ex}: render exit {r.returncode}\n{r.stderr[-800:]}")
            fails += 1
            continue
        rgb = read_rgb(out / f"{ex}-{W}x{H}.rgb", W, H)
        pts = [(i // 3 % W, i // 3 // W) for i in range(0, len(rgb), 3) if rgb[i] not in (0, 255)]
        widgets = [json.loads(line[4:]) for line in r.stdout.splitlines() if line.startswith("@@W ")]
        fails += verdict(f"{faces} example {ex}", pts, widgets)
    return fails


def ink_runs(line):
    """[start, end) of each run of ink in a row or column of booleans."""
    runs, start = [], None
    for i, v in enumerate(list(line) + [False]):
        if v and start is None:
            start = i
        elif not v and start is not None:
            runs.append((start, i))
            start = None
    return runs


def asymmetric(crop):
    return [f"{n}: its quadrants differ (not mirror-symmetric)" for n in ("dot_odd", "dot_even", "ring", "disc")
            if crop[n] != [r[::-1] for r in crop[n]] or crop[n] != crop[n][::-1]]


def stroke_widths(crop, box):
    out = []
    for n, want in STROKES.items():
        c, w = crop[n], box[n]
        got = [b - a for a, b in ink_runs([r[w["w"] // 2] for r in c] if n[0] == "h" else c[w["h"] // 2])]
        if got != [want]:
            out.append(f"{n}: stroke {got} px across, want [{want}]")
    return out


def speckled(crop):
    out = []
    for n in ("dot_odd", "dot_even", "disc", "tri"):
        bad = [y for y, r in enumerate(crop[n]) if len(ink_runs(r)) > 1]
        if bad:
            out.append(f"{n}: rows {bad[:4]} break into more than one run (speckle)")
    return out


def broken_stems(crop):
    out = []
    for n in ("stem_body", "stem_label", "stem_caption"):
        cols = [ink_runs(col) for col in zip(*crop[n])]
        tall = max((b - a for runs in cols for a, b in runs), default=0)
        stems = ink_runs([any(b - a >= tall * 0.5 for a, b in runs) for runs in cols])
        if len(stems) < 4:
            out.append(f"{n}: {len(stems)} of 4 stems unbroken in 'Il1|'")
    return out


def lone_pixels(ink):
    h, w = len(ink), len(ink[0])
    lone = [(x, y) for y in range(h) for x in range(w) if ink[y][x] and sum(
        ink[j][i] for j in range(max(y - 1, 0), min(y + 2, h)) for i in range(max(x - 1, 0), min(x + 2, w))) == 1]
    return [f"{len(lone)} isolated ink pixels, first at {lone[0]}"] if lone else []


def edge_faults(ink, widgets):
    """What makes an edge not crisp, one line each. `ink[y][x]` is True where the frame is black."""
    box = {w["name"]: w for w in widgets if w.get("name")}
    crop = {n: [row[w["x"]:w["x"] + w["w"]] for row in ink[w["y"]:w["y"] + w["h"]]] for n, w in box.items()}
    cell = box["cells"]
    cells = sorted({w["w"] for w in widgets if w["y"] == cell["y"] and w["h"] == cell["h"] and w["w"] < cell["w"]})
    unequal = [f"cells: equal flex cells are {cells} px wide"] if len(cells) != 1 else []
    return asymmetric(crop) + stroke_widths(crop, box) + speckled(crop) + unequal + broken_stems(crop) + lone_pixels(ink)


def edges(out, faces):
    exe = render_binary(ROOT, "clock-faces", f"{W}x{H}")
    r = subprocess.run([str(exe), "--size", f"{W}x{H}", "--dpi", "150", "--doc", str(CRISP), "--color", "epd",
                        "--raw", str(out / "crisp"), "--png", str(out / "crisp")], capture_output=True, text=True,
                       env={**os.environ, "LUMILANG_THEME_DISPLAY": "mono", "LUMILANG_THEME": "hearth-light",
                              "LUMILANG_MONO_FACES": faces})
    if r.returncode:
        print(f"FAIL  {faces} edges: render exit {r.returncode}\n{r.stderr[-800:]}")
        return 1
    rgb = read_rgb(out / f"crisp-{W}x{H}.rgb", W, H)
    ink = [[rgb[(y * W + x) * 3] == 0 for x in range(W)] for y in range(H)]
    faults = edge_faults(ink, [json.loads(line[4:]) for line in r.stdout.splitlines() if line.startswith("@@W ")])
    for f in faults:
        print(f"FAIL  {faces} edges: {f}")
    if not faults:
        print(f"ok    {faces} edges: symmetric, whole-pixel strokes, one run a row, equal cells, unbroken stems, no speckle")
    return 1 if faults else 0


def widen565(rgb):
    """The RGB888 the render tier writes for an ink: epd_frame.h's EPD_RGB565, then fb_format.h's bit replication."""
    r, g, b = rgb >> 16 & 0xff, rgb >> 8 & 0xff, rgb & 0xff
    r5, g6, b5 = r >> 3, g >> 2, b >> 3
    return bytes((r5 << 3 | r5 >> 2, g6 << 2 | g6 >> 4, b5 << 3 | b5 >> 2))


def inks_in_header(mode):
    """EPD_INK_RGB in epd_frame.h equals lumilang/theme.json's palette, ink for ink."""
    src = (ROOT / "panel" / "main" / "epd_frame.h").read_text()
    row = src.split("EPD_INK_RGB[] = {")[1].split("}")[0]
    ink = [int(x, 16) for x in row.replace(" ", "").split(",")]
    pal = json.loads((ROOT / "lumilang" / "theme.json").read_text())["palettes"][mode]
    return ink[0] == 0 and [int(pal[2][1:], 16)] == [ink[{"bwr": 1, "bwy": 2}[mode]]]


def colour_examples(out):
    exe = render_binary(ROOT, "clock-faces", f"{W}x{H}")
    fails, inked = 0, {}
    for mode in ("bwy", "bwr"):
        if not inks_in_header(mode):
            print(f"FAIL  epd_frame.h's {mode} ink is not lumilang/theme.json's")
            fails += 1
        ink = int(json.loads((ROOT / "lumilang" / "theme.json").read_text())["palettes"][mode][2][1:], 16)
        allowed = {widen565(0), widen565(0xffffff), widen565(ink)}
        for ex in EXAMPLES:
            d = ROOT / "lumilang" / "examples" / ex
            st = d / f"{ex}.state.json"
            tag = f"{ex}-{mode}"
            args = [str(exe), "--size", f"{W}x{H}", "--dpi", "150", "--doc", str(d / f"{ex}.lumi.json"),
                    "--color", f"epd-{mode}", "--raw", str(out / tag), "--png", str(out / tag)]
            r = subprocess.run(args + (["--state", st.read_text()] if st.exists() else []), capture_output=True,
                               text=True)
            if r.returncode:
                print(f"FAIL  {tag}: render exit {r.returncode}\n{r.stderr[-800:]}")
                fails += 1
                continue
            rgb = read_rgb(out / f"{tag}-{W}x{H}.rgb", W, H)
            px = [rgb[i:i + 3] for i in range(0, len(rgb), 3)]
            bad = [(i % W, i // W) for i, v in enumerate(px) if v not in allowed]
            widgets = [json.loads(line[4:]) for line in r.stdout.splitlines() if line.startswith("@@W ")]
            fails += verdict(f"example {tag} (three inks)", bad, widgets)
            inked[mode] = inked.get(mode, 0) + px.count(widen565(ink))
    for mode in ("bwy", "bwr"):
        if not inked.get(mode):
            print(f"FAIL  no example drew the {mode} colour ink: the three-ink check could not fail")
            fails += 1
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
        fails = rc
        for f in a[a.index("--faces") + 1].split(",") if "--faces" in a else FACES:
            (out / f).mkdir(exist_ok=True)
            got = screens(out / f / "os", f)
            if got is None:
                print(f"FAIL  test_epd_frame: UI-96, the e-paper scenario ({f}) did not run to its end; harness.py os's tail is above")
                return 1
            fails += got + examples(out / f, f) + edges(out / f, f)
        fails += colour_examples(out) + key_burst(out / "burst")
    print(f"{'FAIL' if fails else 'ok   '} test_epd_frame: UI-96, {fails} screen(s) not black and white or not crisp")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
