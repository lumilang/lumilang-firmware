"""@req PLG-181 - the Sailboat app's document through the real renderer: the sea and the boat move on their own, and the boat turns.

    python3 plugin/host/render/test_sailboat_render.py

CLOCK    two frames 500 ms apart on a straight tack differ in the sea and in the boat: nothing is waiting for a touch or a state key.
TURN     the boat's sails span wide broadside (t=3 s, t=20 s) and narrow bow-on (t=10 s, t=30 s), so it turns through the viewer.
SMALL    on 320x240 the boat is drawn too.
GROUPS   no shapes group holds more than 8 bindings (the 9th is dropped silently, LUMILANG_SHAPES_BINDINGS) and the document
         reads no global or state key a bare panel lacks.
A panel without scene redraw on g.uptime (before display-fleet#5036) draws the sea and no boat: CLOCK's boat half and TURN fail there.
"""
import json
import re
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, differing_pixels, render_binary, render_raw  # noqa: E402

DOC = ROOT / "plugin" / "plugins" / "sailboat" / "sailboat.lumi.json"
BRIGHT = 235    # the boat's wire is the foreground colour at full opacity; the sea's foam is 80 %
failed = []


def check(name, ok, detail=""):
    print(("ok   " if ok else "FAIL ") + name + (f"  [{detail}]" if detail and not ok else ""))
    if not ok:
        failed.append(name)


def rig_pixels(buffer, width, height):
    """The bright pixels above the horizon, where only the boat's rig reaches."""
    return {(column, row) for row in range(int(height * 0.10), int(height * 0.47)) for column in range(width)
            if min(buffer[(row * width + column) * 3:(row * width + column) * 3 + 3]) >= BRIGHT}


def rig_width(buffer, width, height):
    columns = [column for column, _ in rig_pixels(buffer, width, height)]
    return max(columns) - min(columns) + 1 if columns else 0


def differing_in_rows(first, second, width, height, top, bottom):
    return len({(column, row) for column, row in differing_pixels(first, second, width, height) if top <= row < bottom})


def main():
    width = height = 480
    renderer = render_binary(ROOT, "launcher", f"{width}x{height}")
    with tempfile.TemporaryDirectory() as scratch:
        frame = {tick: render_raw(renderer, scratch, f"t{tick}", DOC, width, height, ["--tick", str(tick)])
                 for tick in (3000, 3500, 10000, 20000, 30000)}
        sea = differing_in_rows(frame[3000], frame[3500], width, height, int(height * 0.55), height)
        boat = len(rig_pixels(frame[3000], width, height) ^ rig_pixels(frame[3500], width, height))
        print(f"measured: sea {sea} px differ, boat {boat} bright px differ")
        check("CLOCK the sea moves in 500 ms", sea > 1000, f"{sea} px")
        check("CLOCK the boat moves in 500 ms", boat > 100, f"{boat} px")
        broadside = [rig_width(frame[tick], width, height) for tick in (3000, 20000)]
        bow_on = [rig_width(frame[tick], width, height) for tick in (10000, 30000)]
        check("TURN broadside the rig spans over 100 px", min(broadside) > 100, str(broadside))
        check("TURN bow-on it spans under 70 px", all(0 < span < 70 for span in bow_on), str(bow_on))
        small = render_raw(render_binary(ROOT, "launcher", "320x240"), scratch, "small", DOC, 320, 240, ["--tick", "3000"])
        check("SMALL the boat is drawn at 320x240", len(rig_pixels(small, 320, 240)) > 200, str(len(rig_pixels(small, 320, 240))))
    document = json.loads(DOC.read_text())
    groups = []

    def walk(node):
        if node.get("type") == "shapes":
            groups.append((node.get("id"), len(node.get("binding", {}))))
        for child in node.get("children", []):
            walk(child)
    walk(document["root"])
    check("GROUPS at most 8 bindings in a shapes group", all(count <= 8 for _, count in groups), str(groups))
    check("GROUPS no launcher global or state key", not re.search(r"g\.screen|\"globals\"", DOC.read_text()))
    sys.exit(1 if failed else 0)


main()
