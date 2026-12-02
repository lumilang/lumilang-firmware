#!/usr/bin/env python3
"""A turning globe as a 3D scene, for tools/webgl-poc: tiles of a sphere, land or sea, shaded along ramps, with the labels
and a ring over it. The 2D globe the polygon proof of concept drew is not a scene (its corners are expressions); this one is,
so the engine's scene code and the WebGL path (`run.py --scene`) can be compared on it.

    globe3d.py DOCUMENT_OUT STATE_OUT    then: run.py --scene globe3d=DOCUMENT_OUT --state-of globe3d=STATE_OUT --turn globe3d=yaw:4
"""
import json
import math
import sys

RADIUS = 12   # world units: the engine's narrow arithmetic holds a scene to 64 px a unit, so a unit is 15.7 px here
CELL = 6   # degrees a tile spans; 1,800 tiles, under the 4,096 items a scene holds
# land (1) or sea (0) of the tile whose centre is at row (north to south), column (west to east): 60 bits a row, from Natural Earth's land
LAND = [
    "000000000000000",
    "0003fff00000000",
    "00158fe0010f860",
    "1fd267c070fffff",
    "1ffe2201bffffff",
    "00fe7005bffff88",
    "007ff807fffff80",
    "007ff003edfff80",
    "007f800c7dffc40",
    "003f80070fffc00",
    "000c800ffdffc00",
    "000d001ff73f000",
    "0001001ffc23000",
    "0000700ffc13000",
    "00007c00fc02400",
    "00007e00f801940",
    "00007f00f800460",
    "00007f00f800180",
    "00003e00f4007e4",
    "00003c0060007f0",
    "0000380060006e0",
    "000030000000001",
    "000020000000002",
    "000040000000000",
    "000000000000000",
    "000000000000000",
    "0000000007dfff0",
    "01ffe01fffffffc",
    "07ffc4ffffffff8",
    "fffffffffffffff",
]
LAND_RAMP = ["#0a2a1c", "#124a30", "#1d7048", "#3aa36b"]
SEA_RAMP = ["#06142e", "#0c2a5c", "#14438a", "#2a6fd6"]


def corner(latitude, longitude):
    north, east = math.radians(latitude), math.radians(longitude)
    return [round(RADIUS * math.cos(north) * math.cos(east), 3), round(RADIUS * math.cos(north) * math.sin(east), 3), round(RADIUS * math.sin(north), 3)]


def tiles():
    rows, columns = 180 // CELL, 360 // CELL
    for row in range(rows):
        north, south = 90 - CELL * row, 90 - CELL * (row + 1)
        for column in range(columns):
            west, east = -180 + CELL * column, -180 + CELL * (column + 1)
            land = bool(int(LAND[row], 16) >> (columns - 1 - column) & 1)
            points = [corner(south, west), corner(south, east), corner(north, east), corner(north, west)]   # counter-clockwise from outside
            if row == 0:
                points = points[:3]   # a cap: the pole's two corners are one point
            if row == rows - 1:
                points = [points[0], points[2], points[3]]
            yield {"type": "face", "class": "land" if land else "sea", "points": points}


def document():
    classes = {f"{name}{step}": {"fill-color": colour} for name, ramp in (("land", LAND_RAMP), ("sea", SEA_RAMP)) for step, colour in enumerate(ramp)}
    classes["ring"] = {"border-color": "#e8a33d", "border-width": 3, "border-radius": 100}
    label = lambda text, font, colour: {"type": "label", "text": text, "style": {"color": colour, "font": font}}
    scene = {"type": "shapes", "id": "scene", "width": "100%", "height": "100%", "at": [50, 50],
             "camera": {"angle": "{yaw}", "pitch": 25, "scale": [3.83, 1.84], "at": [50, 50], "light": [-0.5, 0.5, 0.7], "levels": [-0.2, 0.2, 0.55]},
             "children": list(tiles())}
    status = {"type": "col", "id": "status", "width": "90%", "gap": 1, "at": [50, 6.6], "children": [label("load 0.52", "label", "#b9c4c9"), label("disk 41 %", "label", "#b9c4c9")]}
    ring = {"type": "box", "width": 56, "height": 56, "at": [50, 44], "class": "ring"}
    return {"lumilang": 1, "id": "globe3d", "classes": classes,
            "root": {"type": "box", "width": "fill", "height": "fill", "padding": 0, "style": {"background-color": "#000000"}, "children": [scene, status, ring]}}


if __name__ == "__main__":
    document_out, state_out = sys.argv[1:3]
    json.dump(document(), open(document_out, "w"), separators=(",", ":"))
    json.dump({"yaw": 0}, open(state_out, "w"))
