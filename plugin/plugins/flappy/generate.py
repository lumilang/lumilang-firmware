#!/usr/bin/env python3
"""generate - Flappy, a Python app: a LumiLang document whose `script` owns physics, pipes, collision and score.

    python3 plugin/plugins/flappy/generate.py           write flappy.lumi.json, the app's document
    python3 plugin/plugins/flappy/generate.py --check   fail if flappy.lumi.json is stale

The script is flappy.py; plugc.py's python_app_bytes() puts it into the document as `script` when the app is
pushed, so the committed document is one lumilangcheck reads.

One `shapes` widget draws the scene, every point read from state the script writes each frame;
a tap is the emit `flap`, which the script hears through lumilang.on() and which still goes
upstream. Nobody tapping, it plays itself; a crash shows the score, emits `flappy_score` and
goes back to playing itself. The script uses `lumilang` and `math` only; document and script are the whole
app, pushed to a panel and never composed into an image. @req PLG-103
"""
import argparse
import ast
import json
import math
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE / "flappy.lumi.json"
SCRIPT = HERE / "flappy.py"
SIZE = (320, 240)   # the bench glass; the bird is drawn in pixels of this one


def constants() -> dict:
    """The script's top-level UPPER_CASE numbers: the world both the script and the scene are drawn in."""
    found = {}
    for node in ast.parse(SCRIPT.read_text()).body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            name = node.targets[0].id
            if name.isupper():
                found[name] = ast.literal_eval(node.value)
    return found


WORLD = constants()
GROUND, BIRD_X, PIPE_W, GAP, PIPES = (WORLD[name] for name in ("GROUND", "BIRD_X", "PIPE_WIDTH", "GAP", "PIPES"))


def document(width: int, height: int) -> dict:
    """The game for a glass of `width` x `height` pixels: the bird is drawn in pixels, so it stays round."""
    scale_x, scale_y = 100 / width, 100 / height

    def bird(dx: int, dy: int) -> dict:
        return {"x": {"expr": f"{BIRD_X} + ({dx} * cos(ba) - {dy} * sin(ba)) * {scale_x:.4f}"},
                "y": {"expr": f"by + ({dx} * sin(ba) + {dy} * cos(ba)) * {scale_y:.4f}"}}

    radius = round(min(width, height) * 0.04) + 4

    def ring(count: int, across: int, down: int, left: int = 0, top: int = 0) -> list:
        return [bird(round(left + across * math.cos(corner * 2 * math.pi / count)),
                     round(top + down * math.sin(corner * 2 * math.pi / count))) for corner in range(count)]

    def shape(look: str, points: list) -> dict:
        return {"type": "polygon", "class": look, "width": "100%", "height": "100%", "points": points}

    def value(v):
        return v if isinstance(v, (int, float)) else {"expr": v}

    def rect(look: str, left, top, right, bottom) -> dict:
        corners = [(left, top), (right, top), (right, bottom), (left, bottom)]
        return shape(look, [{"x": value(x), "y": value(y)} for x, y in corners])

    def plain(points: list) -> list:
        return [{"x": x, "y": y} for x, y in points]

    pipes = []
    for pipe in range(PIPES):
        across, gap = f"px{pipe}", f"gy{pipe}"
        pipes += [rect("pipe", across, 0, f"{across} + {PIPE_W}", f"{gap} - {GAP + 5}"),
                  rect("lip", f"{across} - 1", f"{gap} - {GAP + 5}", f"{across} + {PIPE_W + 1}", f"{gap} - {GAP}"),
                  rect("pipe", across, f"{gap} + {GAP + 5}", f"{across} + {PIPE_W}", GROUND),
                  rect("lip", f"{across} - 1", f"{gap} + {GAP}", f"{across} + {PIPE_W + 1}", f"{gap} + {GAP + 5}")]
    stripes = [shape("stripe", [{"x": {"expr": f"{left} - gx"}, "y": y} for left, y in
                                [(stripe * 9, GROUND), (stripe * 9 + 4, GROUND), (stripe * 9 + 2.5, GROUND + 3),
                                 (stripe * 9 - 1.5, GROUND + 3)]]) for stripe in range(13)]
    part = round(radius * 0.3), round(radius * 0.15), round(radius * 0.6), round(radius * 0.5)
    return {
        "lumilang": 1,
        "id": "flappy",
        "classes": {
            "sky": {"background_color": "#4ec0ca", "gradient_to": "#c4f0f2", "gradient_direction": "to_bottom"},
            "cloud": {"fill_color": "#eafbfc"},
            "city": {"fill_color": "#a5e3c8"},
            "pipe": {"fill_color": "#74bf2e", "stroke_color": "#3f6b17", "stroke_width": 2},
            "lip": {"fill_color": "#8fd93f", "stroke_color": "#3f6b17", "stroke_width": 2},
            "ground": {"fill_color": "#ded895"},
            "grass": {"fill_color": "#73bf2e"},
            "stripe": {"fill_color": "#9ee04f"},
            "body": {"fill_color": "#f8d02c", "stroke_color": "#5a3a12", "stroke_width": 2},
            "wing": {"fill_color": "#fff6c2", "stroke_color": "#5a3a12", "stroke_width": 1},
            "eye": {"fill_color": "#ffffff", "stroke_color": "#5a3a12", "stroke_width": 1},
            "pupil": {"fill_color": "#202020"},
            "beak": {"fill_color": "#f2701f", "stroke_color": "#5a3a12", "stroke_width": 1},
            "score": {"color": "#ffffff", "font": "display"},
            "hint": {"color": "#ffffff", "font": "title"},
        },
        "root": {
            "type": "box", "id": "game", "class": "sky", "width": "fill", "height": "fill",
            "on": {"tap": "flap"},
            "children": [
                {"type": "shapes", "id": "scene", "width": "fill", "height": "fill", "children": [
                    shape("cloud", plain([[6, 64], [12, 58], [19, 60], [24, 55], [31, 59], [36, 64]])),
                    shape("cloud", plain([[58, 66], [64, 60], [71, 61], [77, 56], [86, 60], [92, 66]])),
                    shape("city", plain([[0, 86], [0, 72], [8, 72], [8, 66], [16, 66], [16, 75], [27, 75], [27, 63],
                                         [36, 63], [36, 74], [52, 74], [52, 67], [63, 67], [63, 76], [100, 76],
                                         [100, 86]])),
                    *pipes,
                    rect("ground", 0, GROUND, 100, 100),
                    rect("grass", 0, GROUND, 100, GROUND + 3),
                    *stripes,
                    shape("body", ring(10, radius, round(radius * 0.82))),
                    shape("wing", [bird(-radius, -part[0]), bird(-part[1], 0), bird(-part[2], part[3])]),
                    shape("eye", ring(8, round(radius * 0.36), round(radius * 0.36), round(radius * 0.38),
                                      -round(radius * 0.32))),
                    shape("pupil", ring(4, max(2, round(radius * 0.12)), max(2, round(radius * 0.12)),
                                        round(radius * 0.52), -round(radius * 0.3))),
                    shape("beak", [bird(round(radius * 0.6), round(radius * 0.05)),
                                   bird(round(radius * 1.45), round(radius * 0.25)), bird(part[2], part[3])]),
                ]},
                {"type": "label", "id": "score", "class": "score", "text": {"$": "score"}, "at": [50, 13]},
                {"type": "label", "id": "hint", "class": "hint", "text": {"$": "hint"}, "at": [50, 38],
                 "hidden": {"$": "show_hint", "eq": 0}},
            ],
        },
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--check", action="store_true", help="fail if flappy.lumi.json is stale")
    text = json.dumps(document(*SIZE), separators=(",", ":")) + "\n"
    if parser.parse_args().check:
        if not OUT.exists() or OUT.read_text() != text:
            print("generate: plugin/plugins/flappy/flappy.lumi.json is stale: run generate.py", file=sys.stderr)
            return 1
        return 0
    OUT.write_text(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
