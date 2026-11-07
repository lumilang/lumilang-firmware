#!/usr/bin/env python3
"""scroll.py - what scrolling a long list costs: a plain column, a lazy `each`, a realise-all `each`.

    python3 panel/test/lvglcmp/scroll.py [case ...] [--rows 30] [--step 12] [--size 320x240] [--mhz 160] [--json]
    python3 panel/test/lvglcmp/scroll.py --fling [case ...]      # one thrown drag, then the coast

Cases, each the same rows drawn the same:
  plain   a scrolling `col` with the rows as literal children - no `each`, built in full
  lazy    an `each`, overscan 1 (today's LUMILANG_LAZY_MARGIN_ROWS)
  lazy0   overscan 0 (negative control: a smaller window, so a smaller rebuild)
  lazy8   overscan 8, the schema's largest (a 31-row window at most)
  all     every row realised. NOT a document property: it needs the two-line lab edit in --all-patch
          (margin >= 9 means 100000); without it this is lazy8 and the script says so.
  backdrop         the Glass style's page: two columns of tiles scrolling over a gradient under three
                   stretched glow images (#1703); --rows tiles
  backdrop_cached  the same with `cache` on the backdrop, which then blits (UI-94)

The render binary scrolls the list from 0 to the end, --step px per 33 ms frame (12 = 360 px/s, a
slow drag; 40 = 1200 px/s), and callgrind counts Ir inside `sweep_step` (scroll_to plus the frames
after it), so the first build is not in the figure. Build counts are virt_build_item's calls in that
profile, window moves the frames on which the realised window changed; the host's flush_cb is subtracted. Flushed px are what LVGL asked the panel to repaint. --fling instead presses, drags and
releases through the indev and counts the coast (`bench_gesture`).

Host tier, x86-64, LVGL at the target's CONFIG_LV_* block, -O1: Ir are not Xtensa instructions.
The share of --mhz assumes one instruction a cycle, the optimistic end (UI-34). Not glass.
"""
import argparse, base64, json, math, re, struct, subprocess, sys, tempfile
from pathlib import Path

from rate import ROOT, clock_faces_render_binary, ir_minus_flush
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import pick, read  # noqa: E402

FRAME_MS = 33
ALL_PATCH = """# lab tree only, never committed: realise every row when overscan >= 9
sed -i 's|    if (margin < 0) margin = 0;|&\\n    if (margin >= 9) return 100000;|' lumilang/engine/lumilang_virt.inc
sed -i 's|            : (\\*paged ? 0 : LUMILANG_LAZY_MARGIN_ROWS);|&\\n    if (*margin >= 9) *margin = 100000;|' lumilang/engine/lumilang_virt.inc
touch lumilang/engine/lumilang.c   # the harness does not track the .inc files"""


def row(i, literal, ids):
    """One list row. In an `each` it reads its item; literal it carries item i's values. `ids`: the button is named."""
    def v(field, lit):
        return lit if literal else read("." + field)
    cls = ["row", "lit" if i % 2 else "dim"] if literal else ["row", pick(read(".on", eq=1), "lit", "dim")]
    row = {"type": "button", "width": "fill", "height": "hug", "min-height": "7mm", "class": cls,
         "on": {"tap": {"emit": v("verb", f"pick_{i}")}},
         "children": [{"type": "row", "width": "fill", "align": "center", "gap": "2mm", "children": [
             {"type": "label", "width": "fill", "text": v("name", f"Room {i}")},
             {"type": "label", "class": "muted", "text": v("temp", f"{18 + i % 9}.5")}]}]}
    if ids:
        row["id"] = f"room_{i}" if literal else "room"
    return row


def glow(n=64):
    """A soft disc, A8 (the panel's image header, then a byte a pixel): alpha 0 well inside its box."""
    px = bytes(int(255 / (1 + math.exp((math.hypot(x - n / 2 + .5, y - n / 2 + .5) - n * .22) / (n * .05))))
               for y in range(n) for x in range(n))
    return {"data": base64.b64encode(struct.pack("<BBHHHHH", 0x19, 0x0E, 0, n, n, n, 0) + px).decode()}


def backdrop_doc(tiles, cached):
    """The Glass style's page as round 2 drew it: tiles over a backdrop `cache` may hold."""
    disc = glow()
    wall = {"type": "box", "class": "wall", "width": "100%", "height": "100%", "at": [50, 50], "padding": 0,
            "children": [{"type": "image", "src": disc, "alt": "glow", "tint": t, "fit": "fill", "width": f"{d}%",
                          "height": f"{d}%", "at": [x, y]} for t, x, y, d in
                         (("accent", 12, 15, 90), ("shade", 88, 30, 80), ("water", 40, 100, 100))]}
    if cached:
        wall["cache"] = True
    tile = lambda i: {"type": "row", "class": "tile", "children": [
        {"type": "row", "class": "ico", "children": [{"type": "image", "src": "mdi:lightbulb", "alt": "icon", "tint": "fg"}]},
        {"type": "col", "width": "fill", "gap": 0, "justify": "center", "children": [
            {"type": "label", "style": {"font": "label"}, "text": f"Kitchen light {i}"}, {"type": "label", "style": {"font": "caption"}, "text": "Off"}]}]}
    grid = {"type": "row", "id": "rooms", "width": "fill", "height": "fill", "columns": 2, "gap": "2mm", "scroll": "y",
            "padding": "1.5mm", "children": [tile(i) for i in range(tiles)]}
    return {"lumilang": 1, "id": "scroll_backdrop",
            "classes": {"wall": {"background-color": "accent-container", "gradient-to": "bg", "gradient-direction": "to-bottom"},
                        "tile": {"background-color": "surface-3", "gradient-to": "surface-1", "gradient-direction": "to-bottom",
                                 "background-opacity": 55, "border-width": 1, "border-color": "outline", "border-radius": "4mm",
                                 "padding": "1.25mm", "gap": "1.25mm", "width": "fill", "min-height": "12mm", "align": "center"},
                        "ico": {"width": "6mm", "height": "6mm", "border-radius": "3mm", "align": "center", "justify": "center",
                                "background-color": "surface-3", "background-opacity": 70}},
            "root": {"type": "box", "width": "fill", "height": "fill", "padding": 0, "children": [
                wall, {"type": "col", "padding": 0, "width": "100%", "height": "100%", "at": [50, 50], "children": [grid]}]}}


def doc(kind, rows, overscan=1, snap=False, ids=False):
    """`ids`: name each row's button (an `each` numbers them from a 64-name arena, #187)."""
    if kind.startswith("backdrop"):
        return backdrop_doc(rows, kind.endswith("cached"))
    lst = {"type": "col", "id": "rooms", "width": "fill", "height": "fill", "gap": "2mm", "scroll": "y"}
    if snap:
        lst["scroll-snap"] = "child"
    if kind == "plain":
        lst["children"] = [row(i, True, ids) for i in range(rows)]
    else:
        lst["each"] = {"$": "rooms", "limit": rows, "overscan": overscan}   # write-back: each
        lst["children"] = [row(0, False, ids)]
    return {"lumilang": 1, "id": f"scroll_{kind}",
            "classes": {"row": {"background-color": "surface-1", "border-radius": "1mm", "padding": "1mm", "font": "body", "color": "fg"},
                        "lit": {"background-color": "accent", "color": "bg"}, "dim": {"background-color": "surface-1", "color": "muted"},
                        "muted": {"font": "label", "color": "muted"}},
            "root": {"type": "col", "width": "fill", "height": "fill", "padding": "1mm", "gap": "2mm",
                     "children": [{"type": "label", "text": read("title")}, lst]}}


def state(rows):
    return {"title": "Rooms", "rooms": [{"name": f"Room {i}", "temp": f"{18 + i % 9}.5", "on": i % 2, "verb": f"pick_{i}"}
                                         for i in range(rows)]}


CASES = {"plain": ("plain", 0), "lazy": ("each", 1), "lazy0": ("each", 0), "lazy8": ("each", 8), "all": ("each", 9),
         "backdrop": ("backdrop", 0), "backdrop_cached": ("backdrop_cached", 0)}


def calls(txt, fn):
    """Calls to `fn` in a callgrind profile, every call site summed; -1 when the compiler inlined it away."""
    ids = set(re.findall(r"^c?fn=\((\d+)\) " + re.escape(fn) + r"$", txt, re.M))
    if not ids:
        return -1
    return sum(int(m.group(2)) for m in re.finditer(r"^cfn=\((\d+)\)(?: .*)?\ncalls=(\d+)", txt, re.M) if m.group(1) in ids)


def run(exe, size, docfile, st, mode, tmp, collect, dpi=150):
    """One render of `docfile` in `st` with `mode` ([flag, value]); under callgrind collecting `collect`."""
    out = Path(tmp) / "cg.out"
    argv = [str(exe), "--size", size, "--dpi", str(dpi), "--doc", str(docfile), "--state", json.dumps(st), "--tick", "200",
            "--partial", "--board-loop", "--redraw", "--no-tree"] + mode
    if collect:
        argv = ["valgrind", "--tool=callgrind", f"--callgrind-out-file={out}", f"--toggle-collect={collect}"] + argv
    r = subprocess.run(argv, capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"render failed ({r.returncode}): {r.stdout[-300:]} {r.stderr[-600:]}")
    m = re.search(r"^@@SWEEP (\{.*\})$", r.stdout, re.M)
    res = json.loads(m.group(1)) if m else {}
    if collect:
        txt = out.read_text()
        res["ir"] = ir_minus_flush(out, "scroll")   # the host's RGB565 -> RGB888 copy is not a board's DMA
        res["builds"] = calls(txt, "virt_build_item")
    return res


def measure(exe, name, rows, step, size, mhz, fling=False, span=-1, dpi=150):
    kind, overscan = CASES[name]
    with tempfile.TemporaryDirectory() as tmp:
        f = Path(tmp) / "doc.lumi.json"
        f.write_text(json.dumps(doc(kind, rows, overscan)))
        st = state(rows)
        if fling:   # a 10-frame drag up the list at 40 px a frame, released, 1.5 s of coast
            gutter = int(size.split("x")[0]) - 12   # right of the rows: a press on a row is lost at the first rebuild
            go = ["--drag", f"{gutter},200,-400,10,1500"]
            mode, collect, frames = ["--sweep", "rooms=0:0:12"] + go, "bench_gesture", (10 * FRAME_MS + 1500) // FRAME_MS
        else:
            mode, collect, frames = ["--sweep", f"rooms=0:{span}:{step}"], "sweep_step", None
        res = run(exe, size, f, st, mode, tmp, collect, dpi)
        base = {"ir": 0, "builds": 0} if fling else run(exe, size, f, st, ["--sweep", "rooms=0:0:12"], tmp, collect, dpi)
    steps = frames or max(res["steps"], 1)
    ir = res["ir"] - base["ir"]
    ok = lambda k: res[k] - base[k] if res[k] >= 0 else -1
    res.update(case=name, rows=rows, step_px=step, steps=steps, ir_total=ir, ir_per_step=ir // steps, builds=ok("builds"),
               moves=res.get("moves"), pct_of_core=round(100 * (ir // steps) * (1000 / FRAME_MS) / (mhz * 1e6), 2))
    return res


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("case", nargs="*", default=list(CASES))
    ap.add_argument("--rows", type=int, default=30)
    ap.add_argument("--step", type=int, default=12, help="px per 33 ms frame (12 = 360 px/s, a slow drag)")
    ap.add_argument("--size", default="320x240")
    ap.add_argument("--dpi", type=int, default=150)
    ap.add_argument("--mhz", type=float, default=160.0)
    ap.add_argument("--span", type=int, default=-1, help="scroll only this many px from the top (default: to the end)")
    ap.add_argument("--fling", action="store_true", help="a thrown drag and its coast instead of the steady sweep")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--all-patch", action="store_true", help="print the lab edit the `all` case needs and exit")
    a = ap.parse_args()
    if a.all_patch:
        print(ALL_PATCH)
        return
    exe = clock_faces_render_binary(ROOT, a.size)
    for c in a.case:
        r = measure(exe, c, a.rows, a.step, a.size, a.mhz, a.fling, a.span, a.dpi)
        if c == "all" and r["builds"] > 0:
            print("all: rows were rebuilt while scrolling, so the window is not every row - apply --all-patch first", file=sys.stderr)
        print(json.dumps(r) if a.json else
              f"{c:6} {r['rows']} rows, {r['steps']} frames: {r['ir_per_step']:,} Ir/frame "
              f"({r['pct_of_core']}% of {a.mhz:.0f} MHz at 30 fps), total {r['ir_total']:,}, builds {r['builds']} "
              f"in {r['moves']} window moves, peak nodes {r.get('peak_nodes')}, pool max {r.get('pool_max_used')} of "
              f"{r.get('pool_total')}, {r.get('px', 0) // max(r['steps'], 1):,} px flushed/frame")


if __name__ == "__main__":
    main()
