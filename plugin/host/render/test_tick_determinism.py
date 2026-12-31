"""@req UI-9, UI-35 - the same inputs at the same tick give the same pixels,
with a sweep in flight.

    python3 plugin/host/render/test_tick_determinism.py

SPEC 9's oracle claim, checked where it is hardest: halo.lumi.json's
seconds arc retargeted 0 -> 30, sampled at --tick 150 and --tick 299 (both
inside the value role's 300 ms), twice each, byte-for-byte equal - and the
two ticks differ from each other, so the frames are genuinely in flight
rather than a settled picture rendered twice.
"""
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, render_raw  # noqa: E402

HALO = ROOT / "plugin" / "host" / "render" / "docs" / "halo.lumi.json"
W, H = 320, 240


def state(ss):
    return f'{{"time":"10:20","note":"","lost":0,"ss":{ss},"mm_n":20,"hh_n":10,"h12m":620}}'


def at(exe, tmp, tick, n):
    return render_raw(exe, tmp, f"t{tick}-{n}", HALO, W, H,
                      ["--state", state(0), "--again", "--again-state", state(30),
                       "--tick", str(tick)])


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    fails, total = 0, 3
    with tempfile.TemporaryDirectory() as tmp:
        a1, a2 = at(exe, tmp, 150, 1), at(exe, tmp, 150, 2)
        b1, b2 = at(exe, tmp, 299, 1), at(exe, tmp, 299, 2)
    if a1 != a2:
        print("FAIL: two renders at --tick 150 differ")
        fails += 1
    if b1 != b2:
        print("FAIL: two renders at --tick 299 differ")
        fails += 1
    if a1 == b1:
        print("FAIL: --tick 150 and --tick 299 give the same frame - nothing was "
              "in flight, so the check proved nothing")
        fails += 1
    print(f"tick-determinism: {total - fails}/{total} checks, {fails} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
