"""@req UI-35 - timing is the role's on this glass: a bound value sweeps on
a colour panel and snaps on an e-paper class, and nobody wrote a duration.

    python3 plugin/host/render/test_motion_policy.py

Tier 2: halo.lumi.json's seconds arc retargeted 0 -> 30, sampled at
--tick 200 (inside the value role's 300 ms). Colour: mid-sweep, so the
frame matches neither resting position. Grey (LUMILANG_THEME_DISPLAY, the
same env the harness's --display sets): already at 30, byte-identical to a
plain render at 30, because lumilang_motion_for() answers 0 ms for every
reflective class - a refresh there holds BUSY for seconds (HW-23).
"""
import os
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, render_raw  # noqa: E402

HALO = ROOT / "plugin" / "plugins" / "clock-faces" / "halo.lumi.json"
W, H = 320, 240


def state(ss):
    return f'{{"time":"10:20","note":"","lost":0,"ss":{ss},"mm_n":20,"hh_n":10,"h12m":620}}'


def frames(exe, tmp, display):
    os.environ["LUMILANG_THEME_DISPLAY"] = display
    at30 = render_raw(exe, tmp, f"{display}-30", HALO, W, H,
                      ["--state", state(30), "--tick", "1"])
    mid = render_raw(exe, tmp, f"{display}-mid", HALO, W, H,
                     ["--state", state(0), "--again", "--again-state", state(30),
                      "--tick", "200"])
    return at30, mid


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    fails, total = 0, 2
    with tempfile.TemporaryDirectory() as tmp:
        at30, mid = frames(exe, tmp, "colour")
        if mid == at30:
            print("FAIL: colour - the arc retargeted 0 -> 30 is already at 30 at "
                  "200 ms; the value role did not sweep")
            fails += 1
        at30, mid = frames(exe, tmp, "grey")
        if mid != at30:
            print("FAIL: grey - the arc retargeted 0 -> 30 is still moving at "
                  "200 ms; the display-class rule did not snap it")
            fails += 1
    os.environ.pop("LUMILANG_THEME_DISPLAY", None)
    print(f"motion-policy: {total - fails}/{total} checks, {fails} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
