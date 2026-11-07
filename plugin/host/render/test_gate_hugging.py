"""@req UI-15 @req UI-92 - a label its `hidden` flips inside a row its children size is built or removed alone.

    python3 plugin/host/render/test_gate_hugging.py

Real LVGL, tier 2. Six cards in a grid, each with a row as tall as its labels; a light at 0 shows "off" in place of
its level. Switching one light off flips two labels in that row: the row is laid out again around them, the grid is
not built again, so what the patch redraws stays inside that card. In a column that hugs its width and holds a row
stretched across it, captions that flip leave the column the width a build gives it. The glass equals a fresh build
of the new state, after the flip and after a second flip back.
"""
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, patch_step, read_rgb, render_at, render_binary  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import calc, read  # noqa: E402

W, H = 480, 320


def card(k):
    lvl = f"l{k}"
    return {"type": "col", "id": f"c{k}", "width": "fill", "height": "fill", "padding": 6, "gap": 4,
            "style": {"background-color": "surface-1"}, "children": [
                {"type": "row", "width": "fill", "gap": 4, "children": [
                    {"type": "label", "width": "fill", "text": f"Lamp {k}"},
                    {"type": "label", "id": f"off{k}", "text": "off", "hidden": read(lvl, gt=0)},
                    {"type": "label", "id": f"v{k}", "text": read(lvl), "hidden": read(lvl, eq=0)}]},
                {"type": "box", "width": calc(f"{lvl} * 1%"), "height": 6, "style": {"background-color": "accent"}}]}


DOC = {"lumilang": 1, "id": "hug", "root": {"type": "col", "width": "fill", "height": "fill", "padding": 8, "gap": 8, "children": [
    {"type": "label", "text": "Lights"},
    {"type": "row", "width": "fill", "height": "fill", "columns": 3, "gap": 8, "children": [card(k) for k in range(6)]}]}}
ON = {f"l{k}": 20 + 10 * k for k in range(6)}
STRETCH = {"lumilang": 1, "id": "stretch", "root": {"type": "box", "width": "fill", "height": "fill", "children": [
    {"type": "col", "at": [70, 50], "align": "center", "children": [
        {"type": "row", "gap": 12, "children": [
            {"type": "row", "gap": 4, "hidden": read("kw", eq=0), "children": [{"type": "label", "text": read("kw")}, {"type": "label", "text": "kW"}]},
            {"type": "label", "text": "58 %"}]},
        {"type": "label", "text": "Car charging", "hidden": read("kw", eq=0)},
        {"type": "label", "text": "Car not plugged in at all", "hidden": read("kw", gt=0)}]}]}}
OFF = dict(ON, l4=0)
CARD_PX = 160 * 150   # a card is about 150 x 140 px here; the grid is 464 x 280


def main():
    exe = render_binary(ROOT, "lumilang-remote", f"{W}x{H}")
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        doc = Path(tmp) / "hug.lumi.json"
        doc.write_text(json.dumps(DOC))
        ph, px, _ = patch_step(exe, doc, W, H, ON, OFF, tmp, "off")
        if ph.get("patch_rebuilt"):
            fails.append("switching a light off patches the screen, it does not rebuild it")
        if not 0 < px <= CARD_PX:
            fails.append(f"the flip redraws inside its card ({px} px, a card is {CARD_PX})")
        stretch = Path(tmp) / "stretch.lumi.json"
        stretch.write_text(json.dumps(STRETCH))
        for d, first, other in ((doc, ON, OFF), (stretch, {"kw": 3.7}, {"kw": 0})):
            for name, states in (("there", [other]), ("back", [other, first])):
                flags = ["--partial", "--ticks", "60", "--state", json.dumps(first), "--again-state", json.dumps(states[0])]
                if len(states) > 1:
                    flags += ["--again2-state", json.dumps(states[1]), "--again2-ms", "500"]
                render_at(exe, d, W, H, flags + ["--raw", f"{tmp}/{d.stem}-{name}"])
                render_at(exe, d, W, H, ["--partial", "--ticks", "60", "--state", json.dumps(states[-1]), "--raw", f"{tmp}/{d.stem}-{name}-fresh"])
                if read_rgb(Path(f"{tmp}/{d.stem}-{name}-{W}x{H}.rgb"), W, H) != read_rgb(Path(f"{tmp}/{d.stem}-{name}-fresh-{W}x{H}.rgb"), W, H):
                    fails.append(f"{d.stem} patched ({name}): the glass equals a fresh build of that state")
    for f in fails:
        print(f"FAIL {f}")
    print(f"test_gate_hugging: {'FAIL' if fails else 'ok'} ({len(fails)} failure(s))")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
