#!/usr/bin/env python3
"""rotbench.py - what an icon spinning while it is on costs, per frame at the
board's cadence: an icon-font glyph turned by LVGL's transform layer, beside
the same shape turned by its points.

    python3 panel/test/lvglcmp/rotbench.py [case ...] [--json] [--shots DIR]
    python3 panel/test/lvglcmp/rotbench.py --list

Every case turns once a second, until the run ends.

  glyph   the `icon` role's fan (Phosphor U+E9F2, the only icon face there
          is: 24 px, 4 bpp) in a box LVGL turns with `transform_rotation`
          (host_render --xform ID=rot:MS). A glyph has no points, so the
          layer is its only way to turn. 32 and 48 are the same 24 px layer
          drawn scaled (`:SCALE%`), because no bigger face exists; `48box`
          turns a 48 px box around the 24 px glyph - the layer a native
          48 px face would need.
  points  a 3-blade fan polygon (18 points) in a `shapes` group whose
          `rotate` reads `tick`: every frame re-projects and refills it.
          Outside a group a `tick` rotate never redraws (SPEC.md).
  layer   the same polygons, still, in a box turned as the glyph is.
  image   the mdi fan (24 px A8) turned by lv_image's own rotation, with
          `fit: none` - LumiLang's default `contain` makes lv_image ignore a
          rotation (lv_image_set_rotation: align > AUTO_TRANSFORM).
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
FAN_GLYPH, FACE_PX = "\ue9f2", 24
SPIN = calc(f"tick * {360 / TURN_MS}")   # one turn a TURN_MS, read off the clock
BLADE = ((8, -12), (40, -30), (46, -14), (45, 2), (34, 14), (8, 12))


def _blades(turn):
    return [{"type": "polygon", "style": {"fill-color": "#6ea8ff"}, "rotate": turn,
             "points": [{"radius": r, "angle": deg + 120 * k} for r, deg in BLADE]}
            for k in range(3)]


def _item(k, kind, size):
    node = {"id": f"sp{k}", "width": size, "height": size}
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


def document(n, kind, size, drawn=None):
    """`drawn` is the px an item covers once scaled; its row and gaps leave
    room for that turned by 45 degrees, so no parent clips the layer."""
    reach = (drawn or size) * 1415 // 1000 + 3
    items = [_item(k, kind, size) for k in range(n)]
    col = {"type": "col", "width": "fill", "height": "fill", "gap": 8, "align": "center",
           "justify": "center", "children": []}
    while items:
        col["children"].append({"type": "row", "height": reach, "gap": reach - size + 8,
                                "justify": "center", "align": "center", "children": items[:4]})
        items = items[4:]
    return {"lumilang": 1, "id": "rotbench", "root": col}


# name: (count, kind, box px, --xform or None, the case's still twin's kind)
def _cases():
    out = {}
    for n in (1, 3, 8):
        out[f"glyph-24-x{n}"] = (n, "glyph", FACE_PX, "rot:1000", "glyph")
        for px in (32, 48):
            out[f"glyph-{px}-x{n}"] = (n, "glyph", FACE_PX, f"rot:1000:{100 * px // FACE_PX}", "glyph")
    out["glyph-48box-x1"] = (1, "glyph", 48, "rot:1000", "glyph")
    out["fan18-48-x1-points"] = (1, "points", 48, None, "layer")
    out["fan18-48-x1-layer"] = (1, "layer", 48, "rot:1000", "layer")
    out["mdi-24-x1-image"] = (1, "image", FACE_PX, "imgrot:1000", "image")
    out["glyph-24-x1-dip"] = (1, "glyph", FACE_PX, f"scale:{DIP_MS}", "glyph")
    # Negative controls: nothing moves, so each must be refused, not measured.
    out["ctl-still-48"] = (1, "layer", 48, None, "layer")
    out["ctl-polygon-tick-48"] = (1, "polygon", 48, None, "polygon")
    return out


CASES = _cases()


def drawn(name):
    """The px a case's item covers: its box, or a `rot:MS:SCALE%` xform's."""
    size, xform = CASES[name][2], CASES[name][3] or ""
    pct = xform.split(":")[2:]
    return size * int(pct[0]) // 100 if pct else size


def _xform(name):
    xform = CASES[name][3]
    return ["--xform", f"sp={xform}"] if xform else []


def _render(exe, doc, tick, extra, *more):
    """render's stdout, or the run ends saying why."""
    argv = rate.render_argv(exe, doc, {}, tick) + [*extra, *more]
    done = subprocess.run(argv, capture_output=True, text=True)
    if done.returncode:
        sys.exit(f"{doc.name} at {tick} ms: render exited {done.returncode}\n{done.stderr[-1200:]}")
    return done.stdout


def _frame(exe, doc, tick, extra):
    """(pool high-water once drawn, px flushed so far, bands flushed so far)."""
    out = _render(exe, doc, tick, extra, "--partial", "--board-loop", "--redraw")
    pool = re.search(r'^@@MEM \{"tag":"drawn".*"max_used":(\d+)', out, re.M)
    drew = re.search(r'^@@REDRAW \{"px":(\d+),"flushes":(\d+)', out, re.M)
    if not pool or not drew:
        sys.exit(f"{doc.name}: render printed no @@MEM drawn or no @@REDRAW")
    return int(pool.group(1)), int(drew.group(1)), int(drew.group(2))


def measure(exe, name, mhz, tmp, shots):
    n, kind, size, _, still_kind = CASES[name]
    covers = drawn(name)
    doc = Path(tmp) / f"{name}.lumi.json"
    doc.write_text(json.dumps(document(n, kind, size, covers)))
    still = doc
    if still_kind != kind:
        still = Path(tmp) / f"{name}.still.lumi.json"
        still.write_text(json.dumps(document(n, still_kind, size, covers)))
    extra = _xform(name)
    peak, px0, fl0 = _frame(exe, doc, T0, extra)
    _, px1, fl1 = _frame(exe, doc, T1, extra)
    control = name.startswith("ctl-")
    if (px1 == px0) != control:
        sys.exit(f"{name}: {'a negative control redrew' if control else 'nothing was redrawn'}"
                 f" between {T0} and {T1} ms - a still case's cost would read as zero")
    if control:
        return {"case": name, "refused": True}
    per_s = rate.ir(exe, doc, [{}] * 3, T1, None, tmp, extra) \
        - rate.ir(exe, doc, [{}] * 3, T0, None, tmp, extra)
    at_rest = _frame(exe, still, T1, [])[0]
    frames = T1 // FRAME_MS - T0 // FRAME_MS
    for dt in (0, 42, 83) if shots else ():
        _render(exe, doc, T0 + dt, extra, "--png", str(Path(shots) / f"{name}-t{dt}"))
    return {"case": name, "n": n, "kind": kind, "box": size, "drawn": covers,
            "ir_per_s": per_s, "pct": round(100 * per_s / (mhz * 1e6), 2),
            "ir_per_frame": per_s // frames, "pool_peak": peak, "pool_still": at_rest,
            "pool_extra": peak - at_rest, "px_per_frame": (px1 - px0) // frames,
            "flushes_per_frame": round((fl1 - fl0) / frames, 1)}


def _summary(r):
    if r.get("refused"):
        return f"{r['case']:20} refused: redraws nothing, as a negative control must"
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
    exe = rate.clock_faces_render_binary(rate.ROOT, rate.SIZE)
    with tempfile.TemporaryDirectory() as tmp:
        for name in wanted:
            r = measure(exe, name, opts.mhz, tmp, opts.shots)
            print(json.dumps(r) if opts.json else _summary(r), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
