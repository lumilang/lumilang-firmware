#!/usr/bin/env python3
"""@req CAP-15: the WebGL proof of concept draws what the CPU draws, in its order, with its caps, and answers a press from what it drew.
In a tinylab (wasi-sdk, $CHROME, puppeteer-core, numpy, Pillow); about three minutes:

    tools/webgl-poc/test_faults.py [--out DIR] [--keep]

Four small documents, each isolating one fault, are drawn by the CPU and by WebGL and compared:
  order2d   a polygon the CPU draws a ring and a label over, and a polygon over the ring   interior pixels that differ
  order3d   a 3D scene whose box and flow dots lie among its solids                       interior pixels that differ
  lines     round-capped lines of 1 to 12 px at slants                                    pixels off by over 64 levels, MSAA
  hits      three solids and a floor, a tap on a grid                                     taps that reach what the picture shows
An interior pixel is one no neighbour of which differs from it in either picture (an edge's antialiasing is not a fault).
"""
import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy
from classify import edges, load

HERE = Path(__file__).resolve().parent
CLASSES = {"land": {"fill-color": "#0a3a28"}, "tri": {"fill-color": "#d03030"}, "cap": {"fill-color": "#3050d0"}, "ring": {"border-color": "#e8a33d", "border-width": 6, "border-radius": 100},
           "red": {"fill-color": "#c02020"}, "green": {"fill-color": "#20b040"}, "blue": {"fill-color": "#2050d0"}, "floor": {"fill-color": "#406080"},
           "wire": {"stroke-color": "#f0f000", "stroke-width": 2}, "flowing": {"stroke-color": "#ffffff", "stroke-width": 3}}
FLAT_COLOURS = {"tall": (192, 32, 32), "wide": (32, 176, 64), "low": (32, 80, 208), "floor": (64, 96, 128)}
LIMITS = {"order2d": 0, "order3d": 0, "lines": 0.01, "hits": 0}   # interior pixels over 32 levels; the share of drawn pixels off by over 64 levels; taps off the picture


def order2d():
    """Polygons the CPU draws late things over: a concave land, a triangle, a ring (a CPU border) and a label over them, then a polygon over the ring."""
    land = {"type": "polygon", "class": "land", "width": "100%", "height": "100%", "points": [[5, 20], [95, 20], [95, 55], [60, 55], [60, 90], [5, 90]]}
    triangle = {"type": "polygon", "class": "tri", "width": "100%", "height": "100%", "points": [[30, 35], [70, 35], [50, 75]]}
    over = {"type": "polygon", "class": "cap", "width": "100%", "height": "100%", "points": [[50, 40], [90, 40], [90, 48], [50, 48]]}
    ring = {"type": "box", "class": "ring", "width": 220, "height": 220, "at": [50, 50]}
    label = {"type": "label", "text": "ORDER", "at": [30, 30], "style": {"color": "#ffffff", "font": "label"}}
    shapes = lambda *children: {"type": "shapes", "width": "100%", "height": "100%", "at": [50, 50], "children": list(children)}
    return {"lumilang": 1, "id": "order2d", "classes": CLASSES, "root": {"type": "box", "width": "fill", "height": "fill", "style": {"background-color": "#000000"},
            "children": [shapes(land, triangle), ring, label, shapes(over)]}}


def camera_of(angle, pitch, scale):
    return {"angle": angle, "pitch": pitch, "scale": scale, "at": [50, 50], "light": [-0.5, 0.5, 0.7], "levels": [0.3]}


def scene_document(identifier, children, extra=(), view=None):
    stage = {"type": "shapes", "id": "stage", "width": "100%", "height": "100%", "camera": view or camera_of("{yaw}", 35, [4.5, 2.2]), "children": children}
    return {"lumilang": 1, "id": identifier, "classes": CLASSES,
            "root": {"type": "box", "width": "fill", "height": "fill", "style": {"background-color": "#000000"}, "children": [stage, *extra]}}


def solids():
    solid = lambda name, class_name, position, size: {"type": "cuboid", "id": name, "class": class_name, "position": position, "size": size}
    return [solid("floor", "floor", [0, 0, 0], [14, 14, 0.5]), solid("tall", "red", [-3, -1, 0.5], [4, 4, 6]),
            solid("wide", "green", [2, 1, 0.5], [6, 3, 3]), solid("low", "blue", [0, -4, 0.5], [5, 2, 2])]


def order3d():
    """A box (CPU) between solids in the order, one a later solid covers, and a flow line (rail and CPU dots) under a later solid."""
    sign = {"type": "box", "id": "sign", "class": "tall", "position": [0, 0, 7], "width": 90, "height": 60}
    flow = {"type": "polyline", "id": "pipe", "class": "flowing", "points": [[-6, 4, 1], [6, 4, 1]], "motion": {"kind": "flow", "speed": 40}}
    return scene_document("order3d", [*solids()[:2], sign, flow, *solids()[2:]], view=camera_of("{yaw}", 35, [4.5, 2.2]))


def lines():
    """Polylines of width 1 to 12 px, each a bend at another slant: caps and ends meet where the CPU's round caps put them."""
    wires = []
    for width in range(1, 13):
        class_name = f"w{width}"
        CLASSES[class_name] = {"stroke-color": "#f0f000", "stroke-width": width}
        row = -13 + width * 2.2
        wires.append({"type": "polyline", "class": class_name, "points": [[-9, row, 0], [-2 + width * 0.3, row - 1.2 + width * 0.2, 0], [8, row + 0.8, 0]]})
    return scene_document("lines", wires, view=camera_of("{yaw}", 90, [4.5, 2.2]))


def hits():
    targets = ["floor", "tall", "wide", "low"]
    over = [{"type": "box", "id": f"hit_{name}", "hit-items": name, "at": [50, 50], "width": "100%", "height": "100%", "on": {"tap": f"{name}.tap"}} for name in targets]
    return scene_document("hits", solids(), over)


def run(out, documents):
    for name, document in documents.items():
        (out / f"{name}.lumi.json").write_text(json.dumps(document))
        (out / f"{name}.state.json").write_text(json.dumps({"yaw": 20}))
    arguments = [sys.executable, str(HERE / "run.py"), "--out", str(out / "run"), "--document", f"order2d={out}/order2d.lumi.json"]
    for name in ("order3d", "lines", "hits"):
        arguments += ["--scene", f"{name}={out}/{name}.lumi.json", "--state-of", f"{name}={out}/{name}.state.json"]
    arguments += ["--turn", "order3d=yaw:4", "--turn", "lines=yaw:0", "--taps", "hits=30:14:webgl3d", "--state", "{}"]
    subprocess.run(arguments, check=True, env={**__import__("os").environ, "SHOT_FRAMES": "30,60", "NO_INSTRUCTIONS": "1"})
    return json.loads((out / "run" / "report.json").read_text())


def compare(out, name, frame, antialias="aliased"):
    cpu = load(out / "run" / f"{name}-frame{frame}-cpu.png")
    gpu = load(out / "run" / f"{name}-{antialias}-frame{frame}-webgl.png")
    difference = numpy.abs(cpu - gpu).max(axis=2)
    near = edges(cpu) | edges(gpu)
    drawn = numpy.any(cpu != cpu[0, 0], axis=2).sum()
    return {"differing": int((difference > 0).sum()), "over_64": int((difference > 64).sum()), "interior_over_32": int(((difference > 32) & ~near).sum()), "drawn": int(drawn)}


def tap_misses(report):
    """Taps whose reach differs from what the picture drew there: a tap must reach the item whose colour lies under it, none on the black."""
    misses = checked = 0
    for point in report["documents"]["hits"]["taps"]:
        if not point["flat"]:
            continue
        colour = point["colour"]
        shown = min(FLAT_COLOURS, key=lambda name: sum((colour[at] - FLAT_COLOURS[name][at]) ** 2 for at in range(3)))
        if sum((colour[at] - FLAT_COLOURS[shown][at]) ** 2 for at in range(3)) > 40 ** 2:
            shown = None
        wanted = {"tall": {"tall"}, "wide": {"wide"}, "low": {"low"}, "floor": {"floor"}}.get(shown, set())
        checked += 1
        misses += set(point["reached"]) != wanted
    return misses, checked


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--keep", action="store_true", help="keep the pictures")
    args = parser.parse_args()
    out = args.out or Path(tempfile.mkdtemp(prefix="webgl-faults-"))
    out.mkdir(parents=True, exist_ok=True)
    report = run(out, {"order2d": order2d(), "order3d": order3d(), "lines": lines(), "hits": hits()})
    results = {"order2d": compare(out, "order2d", 30), "order3d": {frame: compare(out, "order3d", frame) for frame in (30, 60)},
               "lines": compare(out, "lines", 30, "msaa")}
    misses, checked = tap_misses(report)
    results["hits"] = {"misses": misses, "checked": checked}
    failed = []
    for name in ("order2d", "lines"):
        results_here = results[name]
        value = results_here["interior_over_32"] if name == "order2d" else results_here["over_64"] / max(1, results_here["drawn"])
        print(f"{name}: {results_here}   limit {LIMITS[name]}")
        if value > LIMITS[name]:
            failed.append(name)
    for frame, measured in results["order3d"].items():
        print(f"order3d frame {frame}: {measured}   limit {LIMITS['order3d']}")
        if measured["interior_over_32"] > LIMITS["order3d"]:
            failed.append(f"order3d frame {frame}")
    print(f"hits: {misses} of {checked} flat taps reach other than the item the picture shows   limit {LIMITS['hits']}")
    if misses > LIMITS["hits"]:
        failed.append("hits")
    if failed:
        sys.exit(f"FAIL: {', '.join(failed)} (pictures in {out})")
    print("ok")


if __name__ == "__main__":
    main()
