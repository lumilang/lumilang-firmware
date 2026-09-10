#!/usr/bin/env python3
"""@req UI-30 - a closed-loop line needle (a clock hand whose `from`==`to`,
SPEC.md's own "equal values are the full circle starting there" convention)
retargets the SHORT way around, the same question test_arc_anim.py already
answers for an arc.

    python3 plugin/host/render/test_needle_anim.py

Regression test for a real bug found against a physical board (UI-28's own
"still ticking once a second" report): recede.lumi.json's `sechand` needle
(`from`:270,`to`:270 - a closed loop) had no wraparound handling at all, so
a minute rollover (`ss` 59 -> 0, the ordinary case every single minute) swept
the value DOWN from 59 to 0 in a straight line - the second hand visibly
swinging through 6 o'clock before settling back at 12, every minute, on the
shipped face - instead of the ~6-degree forward step through 12 that
arc_animate_to()/scale_needle_animate_to() already take for the identical
case (UI-28/UI-31's own shortest_target()).

Same tier as test_arc_anim.py and for the same reason (Tier 1 has no LVGL to
retarget at all), but this needs the actual swept POSITION, not just a
running-animation count - `lv_anim_count_running()` is silent on which way
an animation went. `--raw` (host_render.c, added for this test) dumps the
render's own w*h*3 RGB888 framebuffer uninterpreted, so this reads it back
with plain file I/O - no PNG decoder, no new dependency (verified: no PIL in
a tinylab's python3, CLAUDE.md's "prefer mature tools" tooling note).

No pivot/angle geometry is assumed (the widget's on-screen box is not
re-derived from the document here). Instead: a `lost:1` render hides all
three hands (their own `hidden` binding), giving a clean background; XOR-ing
it against the ss=59 and ss=0 ground-truth renders gives the exact pixel
envelope the second hand legitimately occupies at either resting position,
dilated a few pixels for anti-aliasing slack. The corrected sweep only ever
shows the hand somewhere between those two positions, so its mid-sweep
pixels must fall inside that envelope; the pre-fix bug put them at 6
o'clock, nowhere near it.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import clock_faces_render_binary  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent.parent.parent
RECEDE = ROOT / "plugin" / "plugins" / "clock-faces" / "recede.lumi.json"
W, H = 320, 240
MARGIN = 3  # px of anti-aliasing slack around the envelope

BEFORE_STATE = ('{"time":"10:20","note":"","lost":0,"ss":59,"mm_n":20,'
                '"hh_n":10,"h12m":620}')
AFTER_STATE = ('{"time":"10:21","note":"","lost":0,"ss":0,"mm_n":21,'
               '"hh_n":10,"h12m":621}')
BLANK_STATE = ('{"time":"10:20","note":"","lost":1,"ss":59,"mm_n":20,'
               '"hh_n":10,"h12m":620}')


def read_rgb(path):
    data = path.read_bytes()
    expect = W * H * 3
    if len(data) != expect:
        sys.exit(f"{path}: {len(data)} bytes, expected {expect}")
    return data


def render_raw(exe, tmp, name, state, again_state=None, tick=1):
    prefix = Path(tmp) / name
    args = [str(exe), "--size", f"{W}x{H}", "--doc", str(RECEDE),
            "--state", state]
    if again_state is not None:
        args += ["--again", "--again-state", again_state]
    args += ["--tick", str(tick), "--raw", str(prefix), "--no-tree"]
    r = subprocess.run(args, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"render --raw ({name}): exit {r.returncode}\n{r.stdout}\n{r.stderr}")
    return read_rgb(Path(f"{prefix}-{W}x{H}.rgb"))


def differing_pixels(a, b):
    """(x,y) set where two same-size RGB888 buffers disagree."""
    out = set()
    for y in range(H):
        row = y * W * 3
        for x in range(W):
            o = row + x * 3
            if a[o:o + 3] != b[o:o + 3]:
                out.add((x, y))
    return out


def dilate(pts, margin):
    if margin <= 0:
        return set(pts)
    out = set()
    for (x, y) in pts:
        for dx in range(-margin, margin + 1):
            for dy in range(-margin, margin + 1):
                out.add((x + dx, y + dy))
    return out


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")

    with tempfile.TemporaryDirectory() as tmp:
        blank = render_raw(exe, tmp, "blank", BLANK_STATE)
        before = render_raw(exe, tmp, "before", BEFORE_STATE)
        after = render_raw(exe, tmp, "after", AFTER_STATE)
        # The thing under test: the SAME transition, but reached by
        # retargeting the running sweep, sampled mid-flight and near the end.
        mid = render_raw(exe, tmp, "mid", BEFORE_STATE, again_state=AFTER_STATE, tick=500)
        settled = render_raw(exe, tmp, "settled", BEFORE_STATE, again_state=AFTER_STATE, tick=999)

    fails = 0

    before_needle = differing_pixels(blank, before)
    after_needle = differing_pixels(blank, after)
    if not before_needle or not after_needle:
        print("FAIL: hiding the hands (lost=1) changed nothing, or neither "
              "resting state drew a needle - this test's own fixtures are "
              "not exercising the sechand needle at all")
        fails += 1

    envelope = dilate(before_needle | after_needle, MARGIN)

    sweep_frames = (("mid (t=500ms)", mid), ("settled (t=999ms)", settled))
    for label, frame in sweep_frames:
        needle_now = differing_pixels(blank, frame)
        outside = needle_now - envelope
        if outside:
            print(f"FAIL: the {label} frame draws the sechand needle at "
                  f"{len(outside)} pixel(s) outside the ss=59/ss=0 envelope "
                  f"(e.g. {sorted(outside)[:5]}) - it swept somewhere other "
                  f"than the short path between those two positions "
                  f"(the pre-fix bug put it at 6 o'clock, the long way "
                  f"around from ss=59 down to ss=0)")
            fails += 1

    total = 1 + len(sweep_frames)  # the fixture-sanity check, plus one per sweep frame
    if fails:
        print(f"needle-anim: {total - fails}/{total} checks, {fails} failures")
        sys.exit(1)
    print(f"needle-anim: {total}/{total} checks, 0 failures")
    return 0


if __name__ == "__main__":
    sys.exit(main())
