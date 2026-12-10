"""@req UI-104 - a 3D scene through the real renderer: what the parser packs, and a point that moves with state.

    python3 plugin/host/render/test_scene3d_render.py

PACKED   an extrusion whose profile is small positive pairs (which the parser packs as a `points` list) draws the
         same pixels as the same solid written with a profile it does not pack.
MOVING   a box bound to a key that rises past a cuboid: patched from one state to the next, the glass equals that
         state built fresh, so its bounds and its place in the order follow the key.
KEYED    25 faces, each reading its own key: patches of early and later keys equal the state built fresh and place only
         the faces whose keys share a mask bit, not every face past the sixth key.
AXES     faces and a line with a coordinate bound on one axis, on two, and on different axes of different corners, the
         others literals that are no whole 1/256: a patch equals the state built fresh, places only what reads the key,
         and a read of every axis right after a placing on the noted axes alone moves nothing (`@@S3STALE` stays away).
PICKED   a face whose class is a value string takes the class it picks: a ramp's shades (`wall`) at one state, a plain
         class (`slab`) at another, a second face beside it its own ramp (`tone`), and a patch equals the state built fresh.
FACES    a slab face written before the cuboid under it still draws over it, and a pane written after a cuboid is
         covered when turned behind it, and a pane under a tilted slab stays under it though its centroid is nearer:
         top-level faces join the sort, a face's own plane decides; two faces in one plane keep document order.
CAMERA   pitch, scale, at and position read state: patched to a new value the glass equals it built fresh, and moves;
         with a literal pitch, scale and at only the position is read again, and reading them again changes nothing.
LAYER    a scene's `hidden` and its camera `position` (a floor raised) patched equal built fresh.
APART    a wall's outer face stays over its inner face though a corner cap between them, above one and beside the
         other, makes a cycle of screen-box overlaps: planes that disagree mean a pair never overlaps, so no order.
SEAMS    two cuboids stacked, or a row of them on a long one, draw with no more seam pixels than one solid of
         their shape: a side lying wholly against other cuboids is inside them and not drawn.
TEE      a short wall in a T against a long one, frames on the long one far along it, and 40 far items between them
         in depth: the long wall shows as much as with the 8 items alone (each pair then ordered by its plane).
CAP      a decal covering a cuboid's whole top, seen from above, shows none of the top's own colour at its edge.
DEEP     past S3_RUN items, a slab beside the foot of a 16-unit wall face, nearer by centroid but behind it, stays
         under it although whole windows of items lie between their centroids.
ROOF     NeonPlan's gable roof past S3_RUN faces: the panels by the eave stay over their slope though a lid beside
         the gable, which must follow them, lies beyond the gable in x, which must precede the slope.
WHOLE    a scene drawn moving (`--scene-moving 1`) has only whole pixels of its faces' colour, drawn at rest it has edge
         blends, drawn with cheap edges (`2`) only quarter steps between them; a drag's frames turning turntable_house_3d are drawn whole, and once it rests the glass is full quality.
FINAL    a first draw, one patch and patches 300 ms apart without a finger are full quality with no settle repaint; a
         drag moves on a colour panel and settles, an e-paper panel draws it final and never settles.
"""
import json
import math
import re
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, patch_step, read_rgb, render_at  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import calc, read  # noqa: E402

W, H = 480, 320
CAMERA = {"angle": read("yaw"), "pitch": 30, "scale": [6, 8], "at": [50, 70], "light": [-0.3, 0.55, 0.78], "levels": [0.4]}
STATE_CAMERA = {"angle": read("yaw"), "pitch": read("pitch"), "scale": [read("sx"), calc("sx * 4 / 3")],
                "at": [50, read("ay")], "position": [0, 0, read("lift")], "light": [-0.3, 0.55, 0.78], "levels": [0.4]}
RED = lambda px, o: px[o] > 150 and px[o + 1] < 60 and px[o + 2] < 60   # #c02020 in RGB565
GREEN = lambda px, o: px[o + 1] > 150 and px[o] < 60 and px[o + 2] < 60
BLUE = lambda px, o: px[o + 2] > 150 and px[o] < 60 and px[o + 1] < 60


def scene(children, camera=CAMERA, hidden=None):
    group = {"type": "shapes", "width": "100%", "height": "100%", "camera": camera, "children": children}
    if hidden is not None:
        group["hidden"] = hidden
    return {"lumilang": 1, "id": "scene3d_render",
            "classes": {"tone0": {"fill-color": "#802020"}, "tone1": {"fill-color": "#f0d0d0"}, "wall0": {"fill-color": "#c02020"}, "wall1": {"fill-color": "#c02020"}, "dot": {"background-color": "#20c020"},
                        "slab": {"fill-color": "#20e020"}, "pane": {"fill-color": "#2020e0"}},
            "root": {"type": "box", "width": "fill", "height": "fill", "style": {"background-color": "#000000", "padding": 0},
                     "children": [group]}}


def frame(exe, tmp, name, doc, state):
    path = Path(tmp) / f"{name}.json"
    path.write_text(json.dumps(doc))
    render_at(exe, path, W, H, ["--state", json.dumps(state), "--raw", f"{tmp}/{name}"])
    return read_rgb(Path(f"{tmp}/{name}-{W}x{H}.rgb"), W, H)


def pixels(exe, tmp, name, doc, state, colour=RED):
    px = frame(exe, tmp, name, doc, state)
    return sum(1 for o in range(0, len(px), 3) if colour(px, o))


def red_pixels(exe, tmp, name, doc, state):
    return pixels(exe, tmp, name, doc, state)


def check(fails, ok, label):
    print(f"{'ok  ' if ok else 'FAIL'} {label}")
    if not ok:
        fails.append(label.split(":")[0])


def faces(exe, tmp, fails):
    """A slab over a cuboid and a pane behind it, both written first; two panes in one plane, the later on top."""
    slab = {"type": "face", "class": "slab", "points": [[-2, -2, 3], [2, -2, 3], [2, 2, 3], [-2, 2, 3]]}
    pane = {"type": "face", "class": "pane", "points": [[-1, 4, 0.5], [1, 4, 0.5], [1, 4, 2], [-1, 4, 2]]}
    cube = {"type": "cuboid", "class": "wall", "position": [0, 0, 0], "size": [4, 4, 3]}
    alone = pixels(exe, tmp, "slab_alone", scene([slab]), {"yaw": 30}, GREEN)
    for yaw in (30, 150, 250):
        on = pixels(exe, tmp, f"slab{yaw}", scene([slab, cube]), {"yaw": yaw}, GREEN)
        check(fails, on >= alone * 0.97 and on > 500, f"FACES: yaw {yaw} slab written first shows {on} of {alone} px over its cuboid")
    front, back = (pixels(exe, tmp, f"pane{yaw}", scene([cube, pane]), {"yaw": yaw}, BLUE) for yaw in (0, 180))
    shown = pixels(exe, tmp, "pane_alone", scene([pane]), {"yaw": 0}, BLUE)   # +y faces the camera at yaw 0
    check(fails, front >= shown * 0.97 and back < shown // 4,
          f"FACES: a pane written last, in front of the cuboid {front} px of {shown}, behind it {back}")
    tilted = {"type": "face", "class": "slab", "points": [[-4, -8, -0.8], [4, -8, -0.8], [4, 8, 0.8], [-4, 8, 0.8]]}
    beneath = {"type": "face", "class": "pane", "points": [[-1, 2, 0], [1, 2, 0], [1, 4, 0], [-1, 4, 0]]}   # under its plane
    for yaw in (0, 20):
        on = pixels(exe, tmp, f"tilted{yaw}", scene([tilted, beneath]), {"yaw": yaw}, BLUE)
        check(fails, on == 0, f"FACES: yaw {yaw} a pane under a tilted slab, nearer by centroid, shows {on} px")
    under = {"type": "face", "class": "slab", "points": [[-3, -3, 0], [3, -3, 0], [3, 3, 0], [-3, 3, 0]]}
    over = {"type": "face", "class": "pane", "points": [[-1, -1, 0], [1, -1, 0], [1, 1, 0], [-1, 1, 0]]}
    for yaw in (0, 90, 200):
        lone = pixels(exe, tmp, f"plane_alone{yaw}", scene([over]), {"yaw": yaw}, BLUE)
        on = pixels(exe, tmp, f"plane{yaw}", scene([under, over]), {"yaw": yaw}, BLUE)
        check(fails, abs(on - lone) <= lone // 20 and on > 100, f"FACES: yaw {yaw} coplanar later face {on} px of {lone}")


def picked(exe, tmp, fails):
    """A face's class picked by a value string: `wall` is a ramp (wall0, wall1), `slab` a plain class. @req FMT-29"""
    face = {"type": "face", "class": "{sel == 1 ? 'slab' : 'wall'}", "points": [[-2, -2, 3], [2, -2, 3], [2, 2, 3], [-2, 2, 3]]}
    doc = scene([face])
    red, green = (pixels(exe, tmp, f"picked{sel}", doc, {"yaw": 30, "sel": sel}, colour) for sel, colour in ((0, RED), (1, GREEN)))
    check(fails, red > 500 and green > 500, f"PICKED: the picked ramp shows {red} red px at sel 0, the picked class {green} green px at sel 1")
    other = {"type": "face", "class": "{sel == 0 ? 'tone' : 'wall'}", "points": [[3, -2, 3], [6, -2, 3], [6, 2, 3], [3, 2, 3]]}
    both = pixels(exe, tmp, "picked_two", scene([face, other]), {"yaw": 30, "sel": 0})
    check(fails, abs(both - red) <= red // 20, f"PICKED: two faces picking two ramps, only the `wall` one is red: {both} px of {red}")
    path = Path(tmp) / "picked.json"
    path.write_text(json.dumps(doc))
    _, _, same = patch_step(exe, path, W, H, {"yaw": 30, "sel": 0}, {"yaw": 30, "sel": 1}, tmp, "picked_patch")
    check(fails, same, f"PICKED: sel 0 -> 1 patched {'=' if same else '!='} built")


def places(renderer, doc, was, now=None, stale=None):
    """The live items a render of state `was`, patched to `now` where given, placed again (`@@S3PLACES`); `stale` gains
    those a read of every axis then moved (`@@S3STALE`)."""
    extra = ["--again-state", json.dumps(now)] if now else []
    rendered = render_at(renderer, doc, W, H, ["--partial", "--scene-counts", "--state", json.dumps(was), *extra])
    found = re.search(r"^@@S3PLACES (\d+)$", rendered.stdout, re.M)
    missed = re.search(r"^@@S3STALE (\d+)$", rendered.stdout, re.M)
    if not found or not missed:
        sys.exit(f"--scene-counts printed no @@S3PLACES/@@S3STALE:\n{rendered.stdout[-400:]}{rendered.stderr[-400:]}")
    if stale is not None and int(missed.group(1)):
        stale.append(int(missed.group(1)))
    return int(found.group(1))


def axes(binary, scratch, fails):
    """Coordinates bound on some axes of some corners: a patch reads those axes alone and equals the state built."""
    along = {"type": "face", "class": "slab", "points": [[read("ax"), -4.37, 0.21], [1.13, -4.37, 0.21], [1.13, -2.9, 1.77], [-0.41, -2.9, 1.77]]}
    across = {"type": "face", "class": "pane", "points": [[-3.3, read("ay"), 0.33], [-1.7, calc("ay + 0.3"), 0.33], [-1.7, 2.61, 1.19], [-3.3, 2.61, 1.19]]}
    mixed = {"type": "face", "class": "wall", "points": [[2.07, 0.13, read("az")], [calc("ax + 4.5"), 0.13, 0.4], [3.9, 1.83, calc("az / 2")], [2.07, 1.83, 0.4]]}
    path_line = {"type": "polyline", "class": "pane", "points": [[-4.21, -1.3, 0.07], [-2.6, read("ay"), 0.07], [-0.9, -1.3, 0.93]]}
    path = Path(scratch) / "axes.json"
    path.write_text(json.dumps(scene([along, across, mixed, path_line])))
    base = {"yaw": 30, "ax": -0.4, "ay": 0.6, "az": 2.2}
    for change, most in (({"ax": -1.37}, 2), ({"ay": 1.91}, 2), ({"az": 0.83}, 1), ({"ax": 0.29, "ay": -0.77, "az": 3.01}, 4)):
        stale = []
        _, _, same = patch_step(binary, path, W, H, base, {**base, **change}, scratch, f"axes{len(change)}{sorted(change)[0]}")
        again = places(binary, path, base, {**base, **change}, stale)
        check(fails, same and 0 < again <= most and not stale,
              f"AXES: {change} patched {'=' if same else '!='} built, {again} items placed again (at most {most}), stale {stale or 0}")


def keyed(exe, tmp, fails):
    """A corner reads `h`, 24 faces read k0..k23, 26 keys with the camera's: each has its own bit of a scene's mask. The
    build places each face once, the first layout none again, and a patch draws the state built and places only the faces
    that read a moved key."""
    tiles = [{"type": "face", "class": "slab", "points": [[left, -4, 0], [left + 0.25, -4, 0], [left + 0.25, -4, read(f"k{x}")], [left, -4, read(f"k{x}")]]}
             for x, left in ((x, x * 0.3 - 3.6) for x in range(24))]
    lifted = {"type": "face", "class": "pane", "points": [[-3, 0, 0], [-1, 0, 0], [-1, 0, read("h")], [-3, 0, 0.5]]}
    path = Path(tmp) / "keyed.json"
    path.write_text(json.dumps(scene(tiles + [lifted])))
    base = {"yaw": 30, "h": 1, **{f"k{x}": 1 for x in range(24)}}
    built = places(exe, path, base)
    check(fails, built == 0, f"KEYED: the first layout places {built} faces again (none: the build read them)")
    for name, change, most in (("an early key", {"k2": 2}, 1), ("a later key", {"k11": 2}, 1), ("the last key", {"h": 3}, 1),
                               ("two later keys", {"k23": 0.5, "h": 0.5}, 2)):
        _, _, same = patch_step(exe, path, W, H, base, {**base, **change}, tmp, f"keyed{len(change)}{name[4]}{most}")
        again = places(exe, path, base, {**base, **change}) - built
        check(fails, same and 0 < again <= most,
              f"KEYED: {name} {change} patched {'=' if same else '!='} built, {again} faces placed again (at most {most})")


def camera_state(exe, tmp, fails):
    """Pitch, scale, at and position from state: a patch equals the same state built, and the picture moves."""
    cube = {"type": "cuboid", "class": "wall", "position": [0, 0, 0], "size": [3, 3, 3]}
    doc = scene([cube], STATE_CAMERA)
    path = Path(tmp) / "camstate.json"
    path.write_text(json.dumps(doc))
    base = {"yaw": 20, "pitch": 30, "sx": 6, "ay": 70, "lift": 0}
    steps = [{"pitch": 60}, {"sx": 9}, {"ay": 50}, {"lift": 2}, {"pitch": 10, "sx": 4, "lift": -1}]
    for k, change in enumerate(steps):
        now = {**base, **change}
        _, _, same = patch_step(exe, path, W, H, base, now, tmp, f"cam{k}")
        moved = frame(exe, tmp, f"cam_a{k}", doc, base) != frame(exe, tmp, f"cam_b{k}", doc, now)
        check(fails, same and moved, f"CAMERA: {change} patched {'=' if same else '!='} built")
    path = Path(tmp) / "camfixed.json"   # pitch, scale and at literals: only the position is read again
    path.write_text(json.dumps(scene([cube], {**CAMERA, "position": [0, 0, read("lift")]})))
    stale = []
    _, _, same = patch_step(exe, path, W, H, {"yaw": 20, "lift": 0}, {"yaw": 20, "lift": 1.5}, tmp, "camfixed")
    places(exe, path, {"yaw": 20, "lift": 0}, {"yaw": 20, "lift": 1.5}, stale)
    check(fails, same and not stale, f"CAMERA: a lift under a literal pitch, scale and at patched {'=' if same else '!='} built, stale {stale or 0}")
    layer = scene([cube], STATE_CAMERA, hidden=calc("floor > 0"))
    path = Path(tmp) / "layer.json"
    path.write_text(json.dumps(layer))
    for was, now in (({"floor": 0}, {"floor": 1}), ({"floor": 1}, {"floor": 0})):
        _, _, same = patch_step(exe, path, W, H, {**base, **was}, {**base, **now}, tmp, f"layer{now['floor']}")
        shown = pixels(exe, tmp, f"layer_s{now['floor']}", layer, {**base, **now})
        check(fails, same and (shown == 0) == (now["floor"] > 0), f"LAYER: floor {was['floor']} -> {now['floor']} patched equals built, {shown} px")


def whole(exe, tmp, fails):
    doc = scene([{"type": "cuboid", "class": "wall", "position": [0, 0, 0], "size": [3, 3, 3]}])
    path = Path(tmp) / "whole.json"
    path.write_text(json.dumps(doc))
    blends = {}
    for moving in (1, 0):
        render_at(exe, path, W, H, ["--state", json.dumps({"yaw": 30}), "--scene-moving", str(moving), "--raw", f"{tmp}/w{moving}"])
        px = read_rgb(Path(f"{tmp}/w{moving}-{W}x{H}.rgb"), W, H)
        flat = {(0, 0, 0)} | {tuple(px[o:o + 3]) for o in range(0, len(px), 3) if RED(px, o)}
        blends[moving] = sum(1 for o in range(0, len(px), 3) if tuple(px[o:o + 3]) not in flat and not RED(px, o))
    check(fails, blends[1] == 0 and blends[0] > 50, f"WHOLE: moving {blends[1]} blended px, at rest {blends[0]}")
    render_at(exe, path, W, H, ["--state", json.dumps({"yaw": 30}), "--scene-moving", "2", "--raw", f"{tmp}/w2"])
    px = read_rgb(Path(f"{tmp}/w2-{W}x{H}.rgb"), W, H)
    shades = {tuple(px[o:o + 3]) for o in range(0, len(px), 3)}
    check(fails, 3 <= len(shades) <= 5, f"WHOLE: cheap edges paint {len(shades)} shades: black, red and its quarter steps")
    house = ROOT / "lumilang/examples/turntable_house_3d/turntable_house_3d.lumi.json"
    frames, last = {}, {}
    for moving in (-1, 0):   # a finger turning the house: its frames, then the glass once it rests
        render_at(exe, house, W, H, ["--partial", "--board-loop", "--scene-moving", str(moving), "--drag-xy",
                                     f"{W // 2},{H // 2},{W // 2 + W // 4},{H // 2},8,400", "--raw", f"{tmp}/drag{moving}"])
        frames[moving] = Path(f"{tmp}/drag{moving}-drag.rgb").read_bytes()
        last[moving] = read_rgb(Path(f"{tmp}/drag{moving}-{W}x{H}.rgb"), W, H)
    check(fails, frames[-1] != frames[0] and last[-1] == last[0],
          f"WHOLE: a drag's frames {'differ' if frames[-1] != frames[0] else 'equal'}, at rest {'=' if last[-1] == last[0] else '!='} full quality")


def s3_stats(r):
    """A render's 3D settle repaints and faces filled below full quality (`@@S3`, printed under --scene-counts)."""
    m = re.search(r"^@@S3 (\{.*\})$", r.stdout, re.M)
    if not m:
        sys.exit(f"--scene-counts printed no @@S3:\n{r.stdout[-400:]}{r.stderr[-400:]}")
    return json.loads(m.group(1))


def final(exe, tmp, fails):
    house = ROOT / "lumilang/examples/turntable_house_3d/turntable_house_3d.lumi.json"
    drag = ["--partial", "--scene-counts", "--board-loop", "--drag-xy", f"{W // 2},{H // 2},{W // 2 + W // 4},{H // 2},8,400"]
    first = s3_stats(render_at(exe, house, W, H, ["--scene-counts", "--raw", f"{tmp}/first"]))
    render_at(exe, house, W, H, ["--scene-moving", "0", "--raw", f"{tmp}/first0"])
    same = read_rgb(Path(f"{tmp}/first-{W}x{H}.rgb"), W, H) == read_rgb(Path(f"{tmp}/first0-{W}x{H}.rgb"), W, H)
    check(fails, same and first == {"settles": 0, "moving_fills": 0}, f"FINAL: a first draw is full quality ({first})")
    st = json.dumps({"yaw": 30})
    for label, extra in (("one patch", ["--again-state", json.dumps({"yaw": 31})]),
                         ("patches 300 ms apart", ["--again-state", json.dumps({"yaw": 31}), "--again2-state",
                                                   json.dumps({"yaw": 32}), "--again2-ms", "300"])):
        got = s3_stats(render_at(exe, house, W, H, ["--partial", "--scene-counts", "--board-loop", "--state", st] + extra))
        check(fails, got == {"settles": 0, "moving_fills": 0}, f"FINAL: {label} without a finger is full quality ({got})")
    rgb = s3_stats(render_at(exe, house, W, H, drag))
    epd = s3_stats(render_at(exe, house, W, H, ["--color", "epd"] + drag))
    check(fails, rgb["moving_fills"] > 0 and rgb["settles"] >= 1 and epd == {"settles": 0, "moving_fills": 0},
          f"FINAL: a drag moves on a colour panel ({rgb}), an e-paper panel paints it final with no settle ({epd})")


SLANT = {"angle": read("yaw"), "pitch": 41.3, "scale": [3, 4], "at": [50, 50], "light": [-0.3, 0.55, 0.78], "levels": [0.4]}


def wall_order(exe, tmp, fails):
    """A wall's two faces and the cap of its corner; a long face and a slab with a run of items between them."""
    outer = {"type": "face", "class": "pane", "points": [[-0.25, -0.4, 0], [-0.25, 2, 0], [-0.25, 2, 1.4], [-0.25, -0.4, 1.4]]}
    inner = {"type": "face", "class": "slab", "points": [[0, 0, 0], [0, 8, 0], [0, 8, 2.8], [0, 0, 2.8]]}
    cap = {"type": "face", "class": "wall0", "points": [[-0.25, -0.4, 1.4], [0, 0, 1.4], [0, 0, 2.8], [-0.25, -0.4, 2.8]]}
    for yaw in (34, 40):
        alone = pixels(exe, tmp, f"outer{yaw}", scene([outer], SLANT), {"yaw": yaw}, BLUE)
        shown = pixels(exe, tmp, f"apart{yaw}", scene([outer, cap, inner], SLANT), {"yaw": yaw}, BLUE)
        check(fails, shown >= alone * 0.97 and alone > 150, f"APART: yaw {yaw} the outer face shows {shown} of {alone} px")
    face = {"type": "face", "class": "pane", "points": [[-0.25, -8, 0], [-0.25, 8, 0], [-0.25, 8, 1.4], [-0.25, -8, 1.4]]}
    slab = {"type": "face", "class": "slab", "points": [[0, 4, 0.2], [3.4, 4, 0.2], [3.4, 8, 0.2], [0, 8, 0.2]]}
    between = [{"type": "cuboid", "class": "wall", "position": [30, (depth / 0.751 + 30 * 0.565) / 0.825, 0], "size": [0.2, 0.2, 0.2]}
               for depth in [0.7 + 0.06 * step for step in range(40)]]   # centroid depths between the face's and the slab's
    alone = pixels(exe, tmp, "deep_alone", scene([face], SLANT), {"yaw": 34}, BLUE)
    shown = pixels(exe, tmp, "deep", scene([face, *between, slab], SLANT), {"yaw": 34}, BLUE)
    check(fails, shown >= alone * 0.97 and alone > 300, f"DEEP: a 16-unit face shows {shown} of {alone} px over a slab 40 items away")


ROOF_CAMERA = {"angle": read("yaw"), "pitch": 41.3, "scale": [3, 4], "at": [50, 50], "position": [-5, -4, -10.5],
               "light": [-0.3, 0.55, 0.78], "levels": [0.4]}


def roof_house():
    """A gable roof as NeonPlan's converter writes it: eaves, gables, undersides and slopes as faces, two rows of seven
    panels 0.09 above the north slope (the upper written twice), two panels on the south slope and a lid by the gable."""
    face = lambda style, points: {"type": "face", "class": style, "points": points}   # noqa: E731
    row = lambda y0, z0, y1, z1, columns, style="tone0": [   # noqa: E731
        face(style, [[x, y0, z0], [x + 1.13, y0, z0], [x + 1.13, y1, z1], [x, y1, z1]]) for x in columns]
    columns = [0.76 + 1.155 * column for column in range(7)]
    shell = [face("wall0", [[-0.64, y, 9.04], [10.64, y, 9.04], [10.64, y, 9.18], [-0.64, y, 9.18]]) for y in (-0.64, 8.64)]
    shell += [face("wall0", [[x, a, 9.04], [x, b, 9.04], [x, 4.0, 12.01]]) for x in (-0.24, 10.24) for a, b in ((-0.24, 8.24), (8.24, -0.24))]
    lid = face("slab", [[9.36, 8.08, 10.4], [10.14, 8.08, 10.4], [10.14, 6.9, 10.5], [9.36, 6.9, 10.5]])
    under = [face("slab", [[-0.64, y, 9.04], [-0.64, 4.0, 12.29], [10.64, 4.0, 12.29], [10.64, y, 9.04]]) for y in (-0.64, 8.64)]
    verge = [face("wall0", [[x, y, 9.04], [x, y, 9.18], [x, 4.0, 12.43], [x, 4.0, 12.29]]) for y in (-0.64, 8.64) for x in (-0.64, 10.64)]
    slopes = [face("slab", [[-0.64, y, 9.18], [10.64, y, 9.18], [10.64, 4.0, 12.43], [-0.64, 4.0, 12.43]]) for y in (-0.64, 8.64)]
    lower = row(8.07, 9.67, 6.66, 10.66, columns, "pane")
    south = row(-0.07, 9.67, 1.34, 10.66, columns[:2])
    upper = row(6.64, 10.67, 5.23, 11.66, columns) + row(6.64, 10.68, 5.23, 11.66, columns)
    return lower, shell + lower + south + [lid] + under + verge + slopes + upper


def roof(exe, tmp, fails):
    """The panels by the eave stay over the slope they lie on at every yaw."""
    lower, house = roof_house()
    for yaw in (334, 339, 344):
        alone = pixels(exe, tmp, f"roof_alone{yaw}", scene(lower, ROOF_CAMERA), {"yaw": yaw}, BLUE)
        shown = pixels(exe, tmp, f"roof{yaw}", scene(house, ROOF_CAMERA), {"yaw": yaw}, BLUE)
        check(fails, shown >= alone * 0.9 and alone > 1000, f"ROOF: yaw {yaw} the panels by the eave show {shown} of {alone} px")


def seam_pixels(px):
    """Pixels unlike their two equal, coloured neighbours (left and right, or above and below): a crack or a seam."""
    at = lambda x, y: tuple(px[(y * W + x) * 3:(y * W + x) * 3 + 3])   # noqa: E731
    count = 0
    for y in range(1, H - 1):
        for x in range(1, W - 1):
            here = at(x, y)
            for before, after in ((at(x - 1, y), at(x + 1, y)), (at(x, y - 1), at(x, y + 1))):
                if before == after and before != (0, 0, 0) and max(abs(p - q) for p, q in zip(here, before)) > 12:
                    count += 1
                    break
    return count


def joins(exe, tmp, fails):
    """Cuboids that meet drawn as one solid; a decal over a whole face."""
    wall = lambda x, z, w, h: {"type": "cuboid", "class": "tone", "position": [x, 0, z], "size": [w, 0.3, h]}   # noqa: E731
    shapes = {"stacked": [wall(0, 0, 6.1, 1), wall(0, 1, 6.1, 1)],
              "row": [wall(0, 0, 6.1, 1)] + [wall(-3.05 + 0.61 * step + 0.305, 1, 0.61, 1) for step in range(10)]}
    for yaw in (20, 33, 200):
        solid = seam_pixels(frame(exe, tmp, f"solid{yaw}", scene([wall(0, 0, 6.1, 2)]), {"yaw": yaw}))
        for name, kids in shapes.items():
            seams = seam_pixels(frame(exe, tmp, f"{name}{yaw}", scene(kids), {"yaw": yaw}))
            check(fails, seams <= solid + 2, f"SEAMS: yaw {yaw} {name} shows {seams} seam pixels, one solid {solid}")
    above = dict(CAMERA, pitch=90)
    capped = {"type": "cuboid", "class": "wall", "position": [0, 0, 0], "size": [3, 1, 1], "children": [
        {"type": "face", "class": "slab", "on-face": 4, "points": [[-1.5, -0.5, 1], [1.5, -0.5, 1], [1.5, 0.5, 1], [-1.5, 0.5, 1]]}]}
    for yaw in (0, 17):
        px = frame(exe, tmp, f"cap{yaw}", scene([capped], above), {"yaw": yaw})
        fringe = sum(1 for o in range(0, len(px), 3) if px[o] > 48)   # the top is red, the decal green (#20e020)
        check(fails, fringe == 0, f"CAP: yaw {yaw} the covered top's own colour shows at {fringe} px")


def tee(exe, tmp, fails):
    """A long wall placed after a short one abutting it and before frames on it, though the windows put those first."""
    def block(cls, low, high):
        return {"type": "cuboid", "class": cls, "position": [(low[0] + high[0]) / 2, (low[1] + high[1]) / 2, low[2]],
                "size": [high[0] - low[0], high[1] - low[1], high[2] - low[2]]}
    walls = [block("pane", (-0.24, 8, -0.2), (10.24, 8.24, 1.1)), block("slab", (3.34, 6.1, 0.3), (3.42, 8, 1.35))]
    walls += [block("wall", (x, 8.03, 1.1), (x + 0.06, 8.15, 2.4)) for x in (6.4, 6.46, 7.48, 7.54)]
    walls += [block("wall", (7.6, 8, 1.1), (10.24, 8.24, 2.0)), block("wall", (9.9, 8, 2.0), (10.24, 8.24, 2.4))]   # stacked
    for yaw in (20, 34, 46):
        turn = math.radians(yaw)
        far = [block("wall", (60 * math.cos(turn) - depth * math.sin(turn), 60 * math.sin(turn) + depth * math.cos(turn), 0),
                     (60 * math.cos(turn) - depth * math.sin(turn) + 0.1, 60 * math.sin(turn) + depth * math.cos(turn) + 0.1, 0.1))
               for depth in [-2 + 0.35 * step for step in range(40)]]   # off to the side, centroid depths between theirs
        alone = pixels(exe, tmp, f"tee_alone{yaw}", scene(walls, SLANT), {"yaw": yaw}, BLUE)
        shown = pixels(exe, tmp, f"tee{yaw}", scene(walls + far, SLANT), {"yaw": yaw}, BLUE)
        check(fails, shown == alone, f"TEE: yaw {yaw} the long wall shows {shown} of {alone} px")


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        profile = [[0, 0], [2, 0], [2, 1.5], [1, 2.5], [0, 1.5]]
        packed = scene([{"type": "extrusion", "class": "wall", "position": [0, -1, 0], "size": [4], "points": profile}])
        plain = scene([{"type": "extrusion", "class": "wall", "position": [0, 9, 0], "size": [4],
                        "points": [[y - 10, z] for y, z in profile]}])
        a, b = (red_pixels(exe, tmp, n, d, {"yaw": 30}) for n, d in (("packed", packed), ("plain", plain)))
        print(f"{'ok  ' if a == b and a > 500 else 'FAIL'} PACKED: {a} red pixels packed, {b} unpacked")
        if not (a == b and a > 500):
            fails.append("PACKED")
        moving = scene([{"type": "cuboid", "class": "wall", "position": [0, 0, 0], "size": [3, 3, 3]},
                        {"type": "box", "class": "dot", "position": [0, 2.5, read("h")], "width": 30, "height": 30}])
        path = Path(tmp) / "moving.json"
        path.write_text(json.dumps(moving))
        for was, now in ((0.5, 2.5), (2.5, 5.0), (5.0, 0.5)):
            _, _, same = patch_step(exe, path, W, H, {"yaw": 200, "h": was}, {"yaw": 200, "h": now}, tmp, f"m{was}")
            print(f"{'ok  ' if same else 'FAIL'} MOVING: h {was} -> {now} patched equals built")
            if not same:
                fails.append(f"MOVING {was}->{now}")
        keyed(exe, tmp, fails)
        axes(exe, tmp, fails)
        picked(exe, tmp, fails)
        faces(exe, tmp, fails)
        camera_state(exe, tmp, fails)
        wall_order(exe, tmp, fails)
        joins(exe, tmp, fails)
        tee(exe, tmp, fails)
        roof(exe, tmp, fails)
        whole(exe, tmp, fails)
        final(exe, tmp, fails)
    if fails:
        sys.exit(f"test_scene3d_render: {len(fails)} failed: {', '.join(fails)}")
    print("test_scene3d_render: ok")


if __name__ == "__main__":
    main()
