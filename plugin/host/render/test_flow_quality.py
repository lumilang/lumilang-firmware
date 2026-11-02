#!/usr/bin/env python3
"""@req UI-36 - the flow properties that only real pixels can show.

    python3 plugin/host/render/test_flow_quality.py

Rest: a bound magnitude of exactly `min` paints no particle, so two
different ticks are byte-identical and both differ from the same document at
`max`. Size: a particle is the line's own stroke, so the same document with
a heavier stroke paints a strictly larger particle - the property a device-
pixel constant cannot have. Unreadable: a stated `value` that does not read
as a number is rest, not full - it used to be full, so a dashboard sending
"2.4 kW" where a number was expected drew every link at peak forever and
said nothing.

All of them run against tier 2's real-LVGL binary, the same one
test_motion_policy.py builds; the mock tier cannot see any of it, because
lv_draw_rect() there is a no-op.
"""
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import (ROOT, clock_faces_render_binary,  # noqa: E402
                              differing_pixels, render_raw)

W, H = 320, 240


def doc_text(line_w):
    """`stroke-width` and `stroke-color` reach a line through a STYLE CLASS and
    through nothing else - apply_line_style() is only ever called with a
    class, so the same keys written onto the node are silently the default
    width. Written onto the node here first, and the two stroke widths then
    painted identical particles because both lines were the same width."""
    return ('{"lumilang":1,"id":"fq",'
            f'"classes":{{"rail":{{"stroke-color":"accent","stroke-width":"{line_w}"}}}},'
            '"root":{"type":"col","width":"fill","height":"fill","padding":"3mm",'
            '"children":[{"type":"line","id":"link","class":"rail","width":"45mm","height":"12mm",'
            '"points":[[0,50],[100,50]],'
            '"motion":{"kind":"flow","count":1,'
            '"value":{"$":"w","min":0,"max":100}}}]}}')


def frames(exe, tmp, line_w, tag):
    """A renderer bound to one stroke width: at(value, tick, name) is that
    document's frame with `w` set to `value`. `name` keeps the raw file's
    path free of whatever JSON the value happens to be."""
    doc = Path(tmp) / f"fq-{tag}.lumi.json"
    doc.write_text(doc_text(line_w))

    def at(value, tick, name):
        return render_raw(exe, tmp, f"{tag}-{name}-{tick}", doc, W, H,
                          ["--state", '{"w":%s}' % value, "--tick", str(tick)])
    return at


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    fails, total = 0, 5
    with tempfile.TemporaryDirectory() as tmp:
        thin = frames(exe, tmp, "0.4mm", "thin")
        rest_a, rest_b = thin(0, 300, "rest"), thin(0, 900, "rest")
        if thin('"2.4 kW"', 300, "string") != rest_a:
            print("FAIL: a flow whose bound value is a string did not render at rest; "
                  "an unreadable magnitude must not animate, least of all at full")
            fails += 1
        if rest_a != rest_b:
            print("FAIL: a flow at its magnitude's min moved between tick 300 and "
                  "tick 900; zero transfer must draw a still track")
            fails += 1
        flowing = thin(100, 300, "full")
        moved = differing_pixels(rest_a, flowing, W, H)
        if not moved:
            print("FAIL: a flow at its magnitude's max painted the same frame as "
                  "one at its min; the particles are not drawn at all")
            fails += 1

        fat = frames(exe, tmp, "1.2mm", "fat")
        fat_rest = fat(0, 300, "rest")
        fat_moved = differing_pixels(fat_rest, fat(100, 300, "full"), W, H)
        if not fat_moved:
            print("FAIL: the heavier-stroked flow painted no particle")
            fails += 1
        elif len(fat_moved) <= len(moved):
            print(f"FAIL: a 1.2mm stroke painted {len(fat_moved)} particle pixels and a "
                  f"0.4mm stroke painted {len(moved)}; the particle is not derived "
                  "from the stroke it rides")
            fails += 1

    print(f"flow quality: {total - fails}/{total} ok")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
