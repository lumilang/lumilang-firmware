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

HALO = ROOT / "plugin" / "host" / "render" / "docs" / "halo.lumi.json"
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


REVEAL = ('{"lumilang":1,"id":"rv","root":{"type":"col","children":['
          '{"type":"label","text":"one","motion":{"kind":"reveal"}},'
          '{"type":"label","text":"two","motion":{"kind":"reveal"}}]}}')


def reveal_frames(exe, tmp, display):
    """The entrance at 10 ms (the first label barely in, the second not yet
    started - its stagger is 40 ms) against the settled screen at 999 ms."""
    os.environ["LUMILANG_THEME_DISPLAY"] = display
    doc = Path(tmp) / f"reveal-{display}.lumi.json"
    doc.write_text(REVEAL)
    early = render_raw(exe, tmp, f"{display}-rv10", doc, W, H, ["--tick", "10"])
    settled = render_raw(exe, tmp, f"{display}-rv999", doc, W, H, ["--tick", "999"])
    return early, settled


FLOW = ('{"lumilang":1,"id":"fl","root":{"type":"col","padding":"3mm","children":['
        '{"type":"line","id":"link","width":"45mm","height":"12mm","stroke-color":"accent","stroke-width":"0.4mm",'
        '"points":[[0,50],[100,50]],"motion":{"kind":"flow","count":3}}]}}')


def flow_frames(exe, tmp, display):
    """Two ticks a fifth of the 1000 ms loop apart, and the settled frame."""
    os.environ["LUMILANG_THEME_DISPLAY"] = display
    doc = Path(tmp) / f"flow-{display}.lumi.json"
    doc.write_text(FLOW)
    a = render_raw(exe, tmp, f"{display}-fl300", doc, W, H, ["--tick", "300"])
    b = render_raw(exe, tmp, f"{display}-fl500", doc, W, H, ["--tick", "500"])
    settled = render_raw(exe, tmp, f"{display}-fl999", doc, W, H, ["--tick", "999"])
    return a, b, settled


FLOW_BOUND = ('{"lumilang":1,"id":"fb","root":{"type":"col","width":"fill","height":"fill","padding":"3mm","children":['
              '{"type":"line","id":"link","width":"45mm","height":"12mm","stroke-color":"accent","stroke-width":"0.4mm",'
              '"points":[[0,50],[100,50]],'
              '"motion":{"kind":"flow","count":3,"value":{"$":"w","min":0,"max":100}}}]}}')


def flow_retune(exe, tmp, display):
    """The same tick, the same document, two magnitudes: slow at the value's
    min and fast at its max. The second frame is reached by a PATCH, which is
    the path a device actually takes when a reading arrives."""
    os.environ["LUMILANG_THEME_DISPLAY"] = display
    doc = Path(tmp) / f"flowb-{display}.lumi.json"
    doc.write_text(FLOW_BOUND)
    slow = render_raw(exe, tmp, f"{display}-slow", doc, W, H,
                      ["--state", '{"w":0}', "--tick", "400"])
    fast = render_raw(exe, tmp, f"{display}-fast", doc, W, H,
                      ["--state", '{"w":0}', "--again", "--again-state", '{"w":100}',
                       "--tick", "400"])
    return slow, fast


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    fails, total = 0, 7
    with tempfile.TemporaryDirectory() as tmp:
        slow, fast = flow_retune(exe, tmp, "colour")
        if slow == fast:
            print("FAIL: colour - a flow bound to a magnitude did not retune on a patch; "
                  "the dots are in the same place at the same tick for min and max")
            fails += 1
        a, b, _ = flow_frames(exe, tmp, "colour")
        if a == b:
            print("FAIL: colour - a flow's dots are in the same place at 300 and 500 ms")
            fails += 1
        a, b, settled = flow_frames(exe, tmp, "grey")
        if not (a == b == settled):
            print("FAIL: grey - a flow is not drawn still (no dots) on an e-paper class")
            fails += 1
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
        early, settled = reveal_frames(exe, tmp, "colour")
        if early == settled:
            print("FAIL: colour - two revealed labels look settled 10 ms in; "
                  "nothing faded, nothing was staggered")
            fails += 1
        early, settled = reveal_frames(exe, tmp, "grey")
        if early != settled:
            print("FAIL: grey - a reveal is not drawn settled on its first frame")
            fails += 1
    os.environ.pop("LUMILANG_THEME_DISPLAY", None)
    print(f"motion-policy: {total - fails}/{total} checks, {fails} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
