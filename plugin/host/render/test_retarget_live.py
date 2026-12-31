#!/usr/bin/env python3
"""@req UI-30 - a needle retargeted mid-sweep continues from where it
visibly IS, not from where the previous sweep was headed.

    python3 plugin/host/render/test_retarget_live.py

Same tier and fixtures as test_needle_anim.py (real lumilang.c, real LVGL,
`--raw` framebuffers, no PNG decoder). greenglow.lumi.json's minute needle
(`mm_n`, a `line.needle` node - UI-30 - on a closed 0..60 loop; a flat
`scale.scale_needles` sibling before that mechanism was removed 2026-09-20,
same fixture, same bridge either way since both kinds retarget through the
one shared `anim_apply()`/`shortest_target()` bridge in lumilang.c) is
retargeted 0 -> 40 - the short way round, so it sweeps backwards through 59
- and 120 ms into that 300 ms sweep (the value role, UI-35) it is
retargeted again, to 20. Where the hand stands one frame later (`--tick
116`) is read off the framebuffer by matching it against a static render at
every integer position; the frame captured at the moment of the second
retarget (`--tick 100`) says where it visibly was. A correct bridge
continues from there. The pre-fix bridge seeded the second sweep from the
entry's `anim_target` (40, the FIRST sweep's destination), so the hand
jumped to ~39 and swept from there - the defect the pre-fix animate-to
function's own comment admitted to ("sound only as long as a bound value
does not retarget faster than LUMILANG_ARC_ANIM_MS").
"""
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, render_raw  # noqa: E402

GREENGLOW = ROOT / "plugin" / "host" / "render" / "docs" / "greenglow.lumi.json"
W, H = 320, 240
DEGREES = 6         # a minute of greenglow's 0..60 loop, in degrees of the turn
DIAL = 60 * DEGREES   # the loop the needle wraps on, in degrees
STALE_TARGET = 40 * DEGREES   # the first sweep's destination
SLACK = 4 * DEGREES   # one 16 ms frame at the start of a 300 ms ease-out sweep
                      # over a 30-unit hop moves ~3.2 units (UI-35 value role)


def state(mm):
    return ('{"time":"10:20","note":"","lost":0,"ss":0,"h60":50,'
            f'"mm_n":{mm},"hh_n":10,"h12m":620}}')


def glow(exe, tmp, name, args):
    return render_raw(exe, tmp, name, GREENGLOW, W, H, args)


def position_of(frame, statics):
    """The whole degree whose static render matches `frame` byte-for-byte; None when none does."""
    for v, s in statics.items():
        if frame == s:
            return v
    return None


def loop_distance(a, b):
    d = abs(a - b) % DIAL
    return min(d, DIAL - d)


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    sweep = ["--state", state(0), "--again", "--again-state", state(STALE_TARGET // DEGREES)]
    with tempfile.TemporaryDirectory() as tmp:
        statics = {degree: glow(exe, tmp, f"s{degree}", ["--state", state((degree + 0.5) / DEGREES), "--tick", "1"])
                   for degree in range(DIAL)}   # the middle of each degree, clear of a rounding at its edge
        at_retarget = glow(exe, tmp, "at100", sweep + ["--tick", "100"])
        after = glow(exe, tmp, "at416", sweep + [
            "--again2-state", state(20), "--again2-ms", "100", "--tick", "116"])

    fails = 0
    live = position_of(at_retarget, statics)
    if live is None or live == 0 or live == STALE_TARGET:
        print(f"FAIL: 100 ms into the 0 -> {STALE_TARGET // DEGREES} sweep the needle "
              f"matches static degree {live!r} - the fixture is not "
              f"catching the hand mid-flight")
        fails += 1

    now = position_of(after, statics)
    if now is None:
        print("FAIL: one frame after the mid-sweep retarget the needle matches "
              "no static degree at all")
        fails += 1
    elif live is not None and loop_distance(now, live) > SLACK:
        print(f"FAIL: one frame after a retarget issued while the hand stood at "
              f"{live}, it is at {now} - it restarted from the previous "
              f"sweep's target ({STALE_TARGET}) instead of continuing from "
              f"where it visibly was")
        fails += 1

    total = 2
    if fails:
        print(f"retarget-live: {total - fails}/{total} checks, {fails} failures")
        sys.exit(1)
    print(f"retarget-live: {total}/{total} checks, 0 failures (live {live}, "
          f"after {now})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
