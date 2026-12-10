#!/usr/bin/env python3
"""rotbench.py - what an icon spinning while it is on costs, per frame at the
board's cadence: an icon-font glyph turned by a transform layer, beside the
same shape turned by its points and a picture turned by its own transform.

    python3 panel/test/lvglcmp/rotbench.py [case ...] [--json] [--shots DIR]
    python3 panel/test/lvglcmp/rotbench.py --list

Every case turns once a second, until the run ends, by a `while` look of its
document (SPEC.md §9) that SPIN_STATE holds: no flag of the render turns it.

  glyph   the `icon` role's fan (Phosphor U+E9F2, the only icon face there
          is: 24 px, 4 bpp) in a box whose look turns it through a layer. A
          glyph has no points, so the layer is its only way to turn. 32 and
          48 are the same 24 px layer drawn scaled (the look's `scale`),
          because no bigger face exists; `48box` turns a 48 px box around
          the 24 px glyph - the layer a native 48 px face would need. The
          records-only build refuses a box's or a group's turn (while:rotate):
          such a case prints its refusal and is not measured.
  points  a 3-blade fan polygon (18 points) in a `shapes` group whose
          `rotate` reads `tick`: every frame re-projects and refills it.
          Outside a group a `tick` rotate never redraws (SPEC.md).
  layer   the same polygons, still, in a box turned as the glyph is.
  image   the mdi fan (24 px A8) turned by the picture's own transform, with
          `fit: none`.
  dip     an icon swap's scale, 100% -> 92% -> 100% in 300 ms, looped.
  ctl-*   negative controls: a still box and a `tick` polygon outside a
          group. Each must redraw nothing and be refused; one that moves
          fails the run, as does a measured case that does not.

Per case: Ir per second from rate.py's ir() (callgrind inside
lv_timer_handler and lumilang_load, flush_cb subtracted, --partial
--board-loop, two runs a second apart) as a share of --mhz and per 33 ms
frame; the LVGL pool's high-water mark against the same document standing
still (a transform layer is allocated from that pool whole, never banded:
lv_refr.c's LV_LAYER_TYPE_TRANSFORM, ARGB8888 when the area needs alpha);
and the pixels flushed per frame. --shots writes each case's whole
480x320 frame as PNG at +0, +42 and +83 ms.

Host tier, rate.py's caveats: x86-64 Ir are not Xtensa cycles and the share
assumes one a cycle; the pool is the target's CONFIG_LV_MEM_SIZE, but where
it lives (internal RAM or PSRAM) and a panel's bus and DMA are not seen here.
"""
import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rate  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import calc  # noqa: E402

TURN_MS, DIP_MS, FRAME_MS = 1000, 300, 33
T0, T1 = 2000, 3000
SPIN_STATE = {"spin": 1}   # holds every look; {"spin": true} holds none on the records build
FAN_GLYPH, FACE_PX = "\ue9f2", 24
SPIN = calc(f"tick * {360 / TURN_MS}")   # one turn a TURN_MS, read off the clock
BLADE = ((8, -12), (40, -30), (46, -14), (45, 2), (34, 14), (8, 12))


def _blades(turn):
    return [{"type": "polygon", "style": {"fill-color": "#6ea8ff"}, "rotate": turn,
             "points": [{"radius": radius, "angle": angle + 120 * blade} for radius, angle in BLADE]}
            for blade in range(3)]


def _look(spin):
    """The `while` entry a case's spin is: ("turn", SCALE%) one turn a TURN_MS, ("dip", 0) an icon swap's
    100% -> 92% -> 100% in DIP_MS; None for none."""
    if spin is None:
        return None
    move, percent = spin
    if move == "dip":
        return {"state": "{spin}", "scale": {"from": 100, "to": 92}, "duration": DIP_MS // 2,
                "timing-function": "ease-in-out", "repeat": -1, "alternate": True}
    look = {"state": "{spin}", "rotate": {"from": 0, "to": 360}, "duration": TURN_MS,
            "timing-function": "linear", "repeat": -1, "alternate": False}
    if percent != 100:   # a turn at a size the face lacks: the same layer, drawn scaled
        look["scale"] = {"from": percent, "to": percent}
    return look


def _item(index, kind, size, spin):
    # @lv-obj-del RH2 xform_walk: lv_obj_get_child_count lv_obj_get_child -> _look
    node = {"id": f"sp{index}", "width": size, "height": size}
    if spin:
        # @lv-obj-del RH2 xf_rot,xf_scale,xform_start: lv_obj_set_style_transform_rotation lv_obj_set_style_transform_scale*2 -> _look
        node["while"] = [_look(spin)]
    if kind == "glyph":
        node.update(type="box", children=[{"type": "label", "text": FAN_GLYPH, "at": [50, 50],
                                           "style": {"font": "icon", "color": "#6ea8ff"}}])
    elif kind == "image":
        node.update(type="image", src="mdi:fan", alt="fan", fit="none", tint="accent")
    elif kind == "polygon":   # outside a `shapes` group a `tick` rotate never redraws
        node.update(type="box", children=[dict(b, width="100%", height="100%")
                                          for b in _blades(SPIN)])
    else:
        node.update(type="shapes", children=_blades(SPIN if kind == "points" else 0))
    return node


def document(count, kind, size, drawn=None, spin=None):
    """`drawn` is the px an item covers once scaled; its row and gaps leave
    room for that turned by 45 degrees, so no parent clips the layer."""
    reach = (drawn or size) * 1415 // 1000 + 3
    items = [_item(index, kind, size, spin) for index in range(count)]
    col = {"type": "col", "width": "fill", "height": "fill", "gap": 8, "align": "center",
           "justify": "center", "children": []}
    while items:
        col["children"].append({"type": "row", "height": reach, "gap": reach - size + 8,
                                "justify": "center", "align": "center", "children": items[:4]})
        items = items[4:]
    return {"lumilang": 1, "id": "rotbench", "root": col}


# name: (count, kind, box px, its look's spin (_look) or None, the case's still twin's kind)
def _cases():
    out = {}
    for n in (1, 3, 8):
        out[f"glyph-24-x{n}"] = (n, "glyph", FACE_PX, ("turn", 100), "glyph")
        for px in (32, 48):
            out[f"glyph-{px}-x{n}"] = (n, "glyph", FACE_PX, ("turn", 100 * px // FACE_PX), "glyph")
    out["glyph-48box-x1"] = (1, "glyph", 48, ("turn", 100), "glyph")
    out["fan18-48-x1-points"] = (1, "points", 48, None, "layer")
    out["fan18-48-x1-layer"] = (1, "layer", 48, ("turn", 100), "layer")
    out["mdi-24-x1-image"] = (1, "image", FACE_PX, ("turn", 100), "image")
    out["glyph-24-x1-dip"] = (1, "glyph", FACE_PX, ("dip", 0), "glyph")
    # Negative controls: nothing moves, so each must be refused, not measured.
    out["ctl-still-48"] = (1, "layer", 48, None, "layer")
    out["ctl-polygon-tick-48"] = (1, "polygon", 48, None, "polygon")
    return out


CASES = _cases()


def drawn(name):
    """The px a case's item covers: its box, scaled by its turn's SCALE%."""
    size, spin = CASES[name][2], CASES[name][3]
    return size * spin[1] // 100 if spin and spin[0] == "turn" else size


class Refused(Exception):
    """The build refused the case's document; the reason it logged."""


def _render(render_binary, doc, tick, *more):
    """render's stdout; Refused when the build refuses the document, else the run ends saying why."""
    argv = rate.render_argv(render_binary, doc, SPIN_STATE, tick) + list(more)
    done = subprocess.run(argv, capture_output=True, text=True)
    refusal = re.search(r"refusing the document: (\S+) in this records-only build", done.stderr)
    if refusal:
        raise Refused(refusal.group(1))
    if done.returncode:
        sys.exit(f"{doc.name} at {tick} ms: render exited {done.returncode}\n{done.stderr[-1200:]}")
    return done.stdout


def _frame(render_binary, doc, tick):
    """(pool high-water once drawn, px flushed so far, bands flushed so far)."""
    out = _render(render_binary, doc, tick, "--partial", "--board-loop", "--redraw")
    pool = re.search(r'^@@MEM \{"tag":"drawn".*"max_used":(\d+)', out, re.M)
    drew = re.search(r'^@@REDRAW \{"px":(\d+),"flushes":(\d+)', out, re.M)
    if not pool or not drew:
        sys.exit(f"{doc.name}: render printed no @@MEM drawn or no @@REDRAW")
    return int(pool.group(1)), int(drew.group(1)), int(drew.group(2))


def measure(render_binary, name, mhz, scratch, shots):
    count, kind, size, spin, still_kind = CASES[name]
    covers = drawn(name)
    doc = Path(scratch) / f"{name}.lumi.json"
    # @lv-obj-del RH2 xform_start: lv_obj_set_style_transform_pivot_x lv_obj_set_style_transform_pivot_y -> document
    doc.write_text(json.dumps(document(count, kind, size, covers, spin)))
    still = Path(scratch) / f"{name}.still.lumi.json"
    still.write_text(json.dumps(document(count, still_kind, size, covers)))
    try:
        peak, pixels_before, flushes_before = _frame(render_binary, doc, T0)
    except Refused as refusal:
        return {"case": name, "not_drawn": str(refusal)}
    _, pixels_after, flushes_after = _frame(render_binary, doc, T1)
    control = name.startswith("ctl-")
    if (pixels_after == pixels_before) != control:
        sys.exit(f"{name}: {'a negative control redrew' if control else 'nothing was redrawn'}"
                 f" between {T0} and {T1} ms - a still case's cost would read as zero")
    if control:
        return {"case": name, "refused": True}
    ir_per_second = rate.ir(render_binary, doc, [SPIN_STATE] * 3, T1, None, scratch) - rate.ir(render_binary, doc, [SPIN_STATE] * 3, T0, None, scratch)
    at_rest = _frame(render_binary, still, T1)[0]
    frames = T1 // FRAME_MS - T0 // FRAME_MS
    for dt in (0, 42, 83) if shots else ():
        _render(render_binary, doc, T0 + dt, "--png", str(Path(shots) / f"{name}-t{dt}"))
    return {"case": name, "n": count, "kind": kind, "box": size, "drawn": covers,
            "ir_per_s": ir_per_second, "pct": round(100 * ir_per_second / (mhz * 1e6), 2),
            "ir_per_frame": ir_per_second // frames, "pool_peak": peak, "pool_still": at_rest,
            "pool_extra": peak - at_rest, "px_per_frame": (pixels_after - pixels_before) // frames,
            "flushes_per_frame": round((flushes_after - flushes_before) / frames, 1)}


def _summary(r):
    if r.get("refused"):
        return f"{r['case']:20} refused: redraws nothing, as a negative control must"
    if r.get("not_drawn"):
        return f"{r['case']:20} not drawn: the build refuses its document ({r['not_drawn']})"
    return (f"{r['case']:20} {r['pct']:6.2f}% of the clock  {r['ir_per_frame']:>9,} Ir a frame  "
            f"pool +{r['pool_extra']:>6,} B  {r['px_per_frame']:>6,} px a frame")


def main():
    ap = argparse.ArgumentParser(description="A spinning icon's cost per frame, by how it turns.")
    ap.add_argument("case", nargs="*", help="which cases (every one when none; --list names them)")
    ap.add_argument("--mhz", type=float, default=160.0, help="clock the share is taken of")
    ap.add_argument("--json", action="store_true", help="a JSON object a case, not a table")
    ap.add_argument("--shots", help="PNGs at +0/+42/+83 ms into this directory")
    ap.add_argument("--list", action="store_true", help="print the case names only")
    opts = ap.parse_args()
    if opts.list:
        print(*CASES, sep="\n")
        return 0
    wanted = opts.case or list(CASES)
    bad = sorted(set(wanted) - set(CASES))
    if bad:
        ap.error(f"no such case: {', '.join(bad)}")
    if opts.shots:
        Path(opts.shots).mkdir(parents=True, exist_ok=True)
    render_binary = rate.clock_faces_render_binary(rate.ROOT, rate.SIZE)
    with tempfile.TemporaryDirectory() as scratch:
        for name in wanted:
            r = measure(render_binary, name, opts.mhz, scratch, opts.shots)
            print(json.dumps(r) if opts.json else _summary(r), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
