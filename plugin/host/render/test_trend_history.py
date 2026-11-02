"""@req UI-38 - a trend keeps history: one state change appends a sample at
the right edge and leaves the older ones where they were, through the
ordinary bound-value patch path.

    python3 plugin/host/render/test_trend_history.py

Tier 2 (host LVGL). Frames are compared by pixel: after a single patch the
right-hand end of the trace has moved and the left-hand end has not. The
same document on an e-paper class draws the same trace - a trend never
eases, on any display, because SPEC 9's `history` role is a step.
"""
import os
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, render_raw  # noqa: E402

W, H = 320, 240
DOC = ('{"lumilang":1,"id":"tr","classes":{"trace":{"stroke-color":"accent","stroke-width":2}},'
       '"root":{"type":"col","width":"fill","height":"fill","padding":"2mm","children":['
       '{"type":"line","id":"t","class":"trace","width":"fill","height":"20mm",'
       '"poc-trend":{"value":{"$":"v"},"count":8,"min":0,"max":100}}]}}')


def pair(exe, tmp, doc, display):
    """The same document twice on one display class: settled at the first
    reading, and after ONE more reading arrives as a patch."""
    os.environ["LUMILANG_THEME_DISPLAY"] = display
    first = ["--state", '{"v":0}']
    flat = render_raw(exe, tmp, f"{display}-flat", doc, W, H, first)
    patched = render_raw(exe, tmp, f"{display}-patched", doc, W, H,
                         first + ["--again", "--again-state", '{"v":100}'])
    return flat, patched


def half(frame, left):
    """One half of the frame, as bytes - the trace's own box spans the width."""
    out = bytearray()
    for y in range(H):
        row = frame[(y * W) * 3:(y * W + W) * 3]
        out += row[:W // 2 * 3] if left else row[W // 2 * 3:]
    return bytes(out)


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    fails = 0
    with tempfile.TemporaryDirectory() as tmp:
        doc = Path(tmp) / "trend.lumi.json"
        doc.write_text(DOC)
        flat, patched = pair(exe, tmp, doc, "colour")
        if patched == flat:
            print("FAIL: one new reading changed nothing - the sample was not appended")
            fails += 1
        if half(patched, left=True) != half(flat, left=True):
            print("FAIL: the OLD end of the trace moved - a patch should shift by one sample")
            fails += 1
        if half(patched, left=False) == half(flat, left=False):
            print("FAIL: the new end of the trace did not move")
            fails += 1
        grey_flat, grey_patched = pair(exe, tmp, doc, "grey")
        if grey_patched == grey_flat:
            print("FAIL: e-paper - the trend did not take the new reading at all")
            fails += 1
        os.environ.pop("LUMILANG_THEME_DISPLAY", None)
    print(f"trend-history: {4 - fails}/4 checks, {fails} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
