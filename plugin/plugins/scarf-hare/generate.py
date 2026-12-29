#!/usr/bin/env python3
"""generate - Scarf Hare, a Python app: a LumiLang document whose `script` owns the run, the jumps and the score.

    python3 plugin/plugins/scarf-hare/generate.py           write scarf-hare.lumi.json, the app's document
    python3 plugin/plugins/scarf-hare/generate.py --check   fail if scarf-hare.lumi.json is stale

The script is scarf_hare.py; plugc.py's python_app_bytes() puts it into the document as `script` when the app is
pushed, so the committed document is one lumilangcheck reads.

One `shapes` widget draws the scene, its moving points read from state the script writes each frame; its `kx` and
`ky` come from the widget's own size, so one document keeps the hare's proportions on a wide, tall or round glass.
A tap is the emit `jump`, which the script hears through lumilang.on() and which still goes upstream. Nobody
tapping, it plays itself; a crash shows the score, emits `hare_score` and goes back to playing itself. The script
uses `lumilang` and `math` only; document and script are the whole app, pushed to a panel and never composed into an
image. @req PLG-103
"""
import argparse
import json
import math
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import calc, read  # noqa: E402

HERE = Path(__file__).resolve().parent
OUT = HERE / "scarf-hare.lumi.json"
GROUND = 76     # the snow line, % of the height
HARE = 30       # the hare's middle, % of the width


def number(value: float):
    return int(value) if value == int(value) else value


def across(dx: float, moved: str = ""):
    """`dx` short-side hundredths right of the hare, plus the state read `moved`."""
    return calc(f"{HARE} + ({moved} + {number(dx)}) * kx" if moved else f"{HARE} + {number(dx)} * kx")


def above(dy, moved: str = ""):
    """`dy` (a number or an expression) short-side hundredths above the snow line."""
    return calc(f"{GROUND} - ({moved} + {dy}) * ky" if moved else f"{GROUND} - ({dy}) * ky")


def shape(look: str, points: list) -> dict:
    return {"type": "polygon", "class": look, "width": "100%", "height": "100%", "points": points}


def plain(look: str, points: list) -> dict:
    return shape(look, [{"x": x, "y": y} for x, y in points])


def hare(look: str, points: list) -> dict:
    """A part of the hare from (dx, dy) pairs; a text is an expression of the stride `lg` or the flutter `fl`."""
    return shape(look, [{"x": across(x) if not isinstance(x, str) else calc(f"{HARE} + ({x}) * kx"),
                         "y": above(y, "jy")} for x, y in points])


def oval(x: float, y: float, wide: float, tall: float) -> list:
    """Eight corners of an oval."""
    ring = ((1, 0), (0.7, 0.7), (0, 1), (-0.7, 0.7), (-1, 0), (-0.7, -0.7), (0, -1), (0.7, -0.7))
    return [(round(x + wide * right, 1), round(y + tall * up, 1)) for right, up in ring]


def standing(slot: int, look: str, points: list) -> dict:
    """A part of obstacle `slot`; a height is a number, or (share, add) of the obstacle's own height."""
    def height(y):
        return above(f"oh{slot} * {number(y[0])} + {number(y[1])}" if isinstance(y, tuple) else number(y))
    return shape(look, [{"x": across(x, f"ox{slot}"), "y": height(y)} for x, y in points])


def ring12(radius: float) -> list:
    return [(round(radius * math.cos(corner * math.pi / 6), 1), round(radius * math.sin(corner * math.pi / 6), 1))
            for corner in range(12)]


def moon() -> dict:
    return shape("moon", [{"x": calc(f"72 + {number(dx)} * kx"), "y": calc(f"27 + {number(dy)} * ky")}
                          for dx, dy in ring12(7)])


def obstacles() -> list:
    return [
        standing(0, "wood", [(-4, 0), (-3.2, (1, 0)), (3.2, (1, 0)), (4, 0)]),
        standing(0, "cut", [(-3.2, (1, 0)), (-1.6, (1, 1.2)), (1.6, (1, 1.2)), (3.2, (1, 0)), (1.6, (1, -1.2)),
                            (-1.6, (1, -1.2))]),
        standing(1, "rock", [(-5, 0), (-4.2, (0.7, 0)), (-1, (1, 0)), (3, (0.85, 0)), (5, 0)]),
        standing(1, "snow", [(-4.2, (0.7, 0)), (-1, (1, 0)), (3, (0.85, 0)), (1, (0.65, 0)), (-1, (0.75, 0))]),
        standing(2, "wood", [(-1, 0), (-1, 3), (1, 3), (1, 0)]),
        standing(2, "fir", [(-4.5, 2.5), (0, (1, 1)), (4.5, 2.5)]),
        standing(2, "snow", [(-1.6, (0.65, 1.5)), (0, (1, 1)), (1.6, (0.65, 1.5))]),
    ]


def tuft(index: int) -> dict:
    """A dash on the snow, 20 short-side hundredths apart, sliding left with the run `gx`."""
    y = 80 + index * 7 % 12
    corners = [(index * 20, y), (index * 20 + 5, y), (index * 20 + 3, y + 1.2)]
    return shape("tuft", [{"x": calc(f"({number(x)} - gx) * kx"), "y": number(height)} for x, height in corners])


def document() -> dict:
    loose = hare("scarf", [(-10.5, 14), (1.6, 11.4), (1.2, 9), (-9.5, 11)])
    for index, height in ((0, 14), (3, 11)):    # the loose end flutters
        loose["points"][index]["y"] = above(f"{height} + fl", "jy")
    return {
        "lumilang": 1,
        "id": "scarf-hare",
        "classes": {
            "sky": {"background-color": "#16224a", "gradient-to": "#4a5f99", "gradient-direction": "to-bottom"},
            "moon": {"fill-color": "#ffe9a8"},
            "far": {"fill-color": "#33467c"},
            "near": {"fill-color": "#2b3a69"},
            "ground": {"fill-color": "#e6edfb"},
            "tuft": {"fill-color": "#b9c8ea"},
            "wood": {"fill-color": "#8a5a3a"},
            "cut": {"fill-color": "#e0b37e"},
            "rock": {"fill-color": "#7d879f"},
            "fir": {"fill-color": "#2f7058"},
            "snow": {"fill-color": "#ffffff"},
            "fur": {"fill-color": "#ffffff", "stroke-color": "#3b3f5c", "stroke-width": 1},
            "shade": {"fill-color": "#cfd6ea", "stroke-color": "#3b3f5c", "stroke-width": 1},
            "scarf": {"fill-color": "#e4574a"},
            "eye": {"fill-color": "#1d1f30"},
            "nose": {"fill-color": "#e88a9a"},
            "score": {"color": "#ffffff", "font": "display"},
            "hint": {"color": "#2b3a69", "font": "title"},
        },
        "root": {
            "type": "box", "id": "game", "class": "sky", "width": "fill", "height": "fill",
            "on": {"tap": "jump"},
            "children": [
                {"type": "shapes", "id": "scene", "width": "fill", "height": "fill",
                 "binding": {"kx": "{min(1, h / w)}", "ky": "{min(1, w / h)}"}, "children": [
                     moon(),
                     plain("far", [(0, GROUND), (0, 62), (16, 52), (34, 66), (58, 49), (80, 65), (100, 56),
                                   (100, GROUND)]),
                     plain("near", [(0, GROUND), (0, 70), (12, 66), (28, 73), (46, 64), (66, 74), (84, 67),
                                    (100, 72), (100, GROUND)]),
                     plain("ground", [(0, GROUND), (100, GROUND), (100, 100), (0, 100)]),
                     *(tuft(index) for index in range(10)),
                     *obstacles(),
                     hare("shade", [(2.6, 15), (0.4, 21.5), (1.8, 23.2), (4.6, 16)]),
                     hare("shade", [("3.5 - lg", 6), ("5.5 - lg", 6), ("7.5 + lg", 0), ("4.5 + lg", 0)]),
                     hare("fur", oval(-8, 8.5, 2.4, 2.4)),
                     hare("fur", oval(-1, 7.5, 7, 4.8)),
                     hare("fur", [(-6, 6), (-1.5, 5), ("-2 - lg", 0), ("-7 - lg", 0)]),
                     hare("fur", [(4.4, 16), (4.2, 23), (6, 24.6), (7.2, 16)]),
                     loose,
                     hare("fur", oval(4.8, 13, 4.4, 4)),
                     hare("scarf", [(1.4, 11.2), (8, 10), (7.4, 8), (1, 8.6)]),
                     hare("eye", [(5.6, 14), (6.6, 15), (7.6, 14), (6.6, 13)]),
                     hare("nose", [(8.6, 13.2), (9.8, 12.6), (8.6, 11.8)]),
                 ]},
                {"type": "label", "id": "score", "class": "score", "text": read("score"), "at": [50, 13]},
                {"type": "label", "id": "hint", "class": "hint", "text": read("hint"), "at": [50, 87],
                 "hidden": read("show_hint", eq=0)},
            ],
        },
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--check", action="store_true", help="fail if scarf-hare.lumi.json is stale")
    text = json.dumps(document(), separators=(",", ":")) + "\n"
    if parser.parse_args().check:
        if not OUT.exists() or OUT.read_text() != text:
            print("generate: plugin/plugins/scarf-hare/scarf-hare.lumi.json is stale: run generate.py", file=sys.stderr)
            return 1
        return 0
    OUT.write_text(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
