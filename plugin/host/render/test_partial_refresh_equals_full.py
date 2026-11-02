"""@req UI-39 - a partial refresh draws what a full refresh would - the gate a dirty-rect
animation needs.

    python3 plugin/host/render/test_partial_refresh_equals_full.py

RENDER_MODE_FULL repaints the whole screen whenever anything is invalid, so
its frame does not depend on the invalidation being right. RENDER_MODE_PARTIAL
- what a real LCD links (`panel_display.c`) - repaints only the areas a widget
marked, over whatever the panel already held. An animation that marks too
small an area therefore leaves the old pixels behind: a trail that no full-mode
render, and no host suite that only compares one render against another of the
same mode, can see. It shows on glass.

So: the same document, the same clock, both modes, byte-for-byte equal. The
full-mode frame is the oracle because it cannot be wrong about invalidation;
the partial-mode frame is the one a board would show.

`lumilang/examples/energy-flow` is the carrier because `flow` is the one primitive
that moves a small thing over a large static one, which is the case that makes
a dirty-rect scheme worth having and is also the one it can get wrong.
"""
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, render_raw  # noqa: E402

EX = ROOT / "lumilang" / "examples" / "energy-flow"
DOC = EX / "energy-flow.lumi.json"
STATE = (EX / "energy-flow.state.json").read_text()

SIZES = [(320, 240), (480, 320)]
# Inside one flow loop and across its wrap, at no particular phase - a dot
# part-way over a bend is where an under-sized dirty rect shows first.
TICKS = [117, 283, 449, 616, 782, 948, 1115, 1281, 1447, 1614, 1780, 1946]


# A second reading, so the retune path is covered too: a `flow` keeps its
# dots where they are and changes their rate, which moves the phase they are
# expressed in - and an erase rectangle read in the old phase points at the
# wrong place on the path.
STATE2 = STATE.replace("2.4 kW", "0.4 kW").replace("0.9 kW", "6.1 kW")


def frame(exe, tmp, name, w, h, tick, partial, retune=False):
    args = ["--state", STATE, "--tick", str(tick), "--dpi", "150"]
    if retune:
        # Mid-flight, 240 ms in, with dots already painted - not at t=0,
        # where the next full paint would cover any mistake.
        args += ["--again", "--again2-state", STATE2, "--again2-ms", "240"]
    if partial:
        args.append("--partial")
    return render_raw(exe, tmp, name, DOC, w, h, args)


# Twelve px round-capped lines 12 px apart: whatever the band edges, one line's points lie in one band and only its
# width and caps in the next, which a band that culls a segment by its points alone leaves undrawn. @req UI-93
STROKES = {"lumilang": 1, "id": "stroke_bands", "classes": {"s": {"stroke-color": "danger", "stroke-width": 12}},
           "root": {"type": "shapes", "width": 100, "height": 100, "children": [
               {"type": "line", "class": "s", "points": [[10, y], [90, y]]} for y in range(8, 92, 12)]}}


def stroke_bands(tmp):
    doc = Path(tmp) / "stroke_bands.lumi.json"
    doc.write_text(json.dumps(STROKES))
    exe = clock_faces_render_binary(ROOT, "320x240")
    full, part = (render_raw(exe, tmp, f"strokes{p}", doc, 320, 240, ["--dpi", "150"] + p) for p in ([], ["--partial"]))
    if full == part:
        return 0
    print("FAIL: twelve px strokes drawn in 40-line bands differ from the same strokes drawn in one pass")
    return 1


def main():
    fails = checks = 0
    with tempfile.TemporaryDirectory() as tmp:
        checks += 1
        fails += stroke_bands(tmp)
        for w, h in SIZES:
            exe = clock_faces_render_binary(ROOT, f"{w}x{h}")
            seen = {}
            for tick in TICKS:
              for rt in (False, True):
                full = frame(exe, tmp, f"f{w}-{tick}-{rt}", w, h, tick, False, rt)
                part = frame(exe, tmp, f"p{w}-{tick}-{rt}", w, h, tick, True, rt)
                checks += 1
                if full != part:
                    n = sum(1 for i in range(0, len(full), 3)
                            if full[i:i + 3] != part[i:i + 3])
                    print(f"FAIL: {w}x{h} --tick {tick}"
                          f"{' (retuned)' if rt else ''}: the partial-refresh frame "
                          f"differs from the full-refresh frame in {n} pixels - "
                          f"something animated marked too small an area")
                    fails += 1
                if not rt:
                    seen[tick] = full
            # The checks above pass trivially on a still picture. This one
            # refuses that reading: the frames have to be genuinely moving.
            checks += 1
            if len(set(seen.values())) < 3:
                print(f"FAIL: {w}x{h}: {len(set(seen.values()))} distinct frames over "
                      f"{len(TICKS)} ticks - nothing was animating, so the equality "
                      f"above proved nothing")
                fails += 1
    print(f"partial-equals-full: {checks - fails}/{checks} checks, {fails} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
