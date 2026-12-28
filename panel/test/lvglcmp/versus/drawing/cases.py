"""The LumiLang documents and the states of the drawing cases, written into a directory. arm_draw.c reads the same state files.
One function a case; each returns {name: document} and the four states (README.md beside this file). @req MEA-24"""
import json

BG, S2, S3, FG, MUTED, LINE, ACC = "#181008", "#312821", "#423831", "#F7EFEF", "#CEB2A5", "#5A4942", "#E8A05A"
ROOMS = ["Hall", "Kitchen", "Study", "Attic", "Bath", "Bedroom", "Garage", "Garden"]
LEVELS = [20, 45, 70, 95, 33, 110]
VALUES = [12, 34, 56, 78, 41, 63]
ENDS = [("#7A2E1D", "#D9822B"), ("#14363F", "#2F8F83"), ("#2B2350", "#8E5BB5"), ("#3C4A17", "#9DB13A")]


def page(children, style=None, **root):
    look = dict({"background-color": BG, "border-width": 0, "border-radius": 0, "color": FG}, **(style or {}))
    return dict({"type": "row", "width": "fill", "height": "fill", "wrap": True, "padding": 6, "gap": 6, "align": "start",
                 "style": look, "children": children}, **root)


def doc(name, root, classes, **more):
    return dict({"lumilang": 1, "id": name, "classes": classes, "root": root}, **more)


def label(text, cls):
    return {"type": "label", "text": text, "class": cls}


def plain(colour, radius=0, **more):
    return dict({"background-color": colour, "border-radius": radius, "border-width": 0}, **more)


def card(name, temp, value):
    return {"type": "col", "class": "card", "padding": 8, "gap": 8, "children": [
        label(name, "name"), label(temp, "temp"),
        {"type": "bar", "class": "level", "width": "fill", "height": 10, "value": {"$": value, "min": 0, "max": 100}}]}


def rooms(one=None, step=0, every=False):
    state = {}
    for i in range(8):
        state[f"c{i}.temp"] = f"{19 + i * 0.5 + (1.5 if every else 0):.1f}"
        state[f"c{i}.v"] = 20 + i * 8 + (10 if every else 0)
    if one is not None:
        state[f"c{one}.temp"], state[f"c{one}.v"] = "24.5", 90
    state["c2.v"] += step
    return state


def reuse():
    """Eight room cards as one component, and the same cards written out (reuseflat)."""
    classes = {"card": {"background-color": S2, "border-radius": 10, "border-width": 1, "border-color": LINE},
               "name": {"font": "label", "color": MUTED}, "temp": {"font": "title", "color": FG}, "level": plain(S3, 5)}
    uses = [{"type": "card", "id": f"c{i}", "name": name, "width": 112, "height": 151} for i, name in enumerate(ROOMS)]
    component = {"card": {"params": {"name": None}, "root": card({"param": "name"}, "{temp}", "v")}}
    written = [dict(card(name, "{c%d.temp}" % i, "c%d.v" % i), id=f"c{i}", width=112, height=151) for i, name in enumerate(ROOMS)]
    states = {"a": rooms(), "one": rooms(one=2), "all": rooms(every=True), "frame": rooms(step=2)}
    return {"reuse": doc("reuse", page(uses), classes, components=component),
            "reuseflat": doc("reuse", page(written), classes)}, states


def quad(height, cls):
    return {"type": "polygon", "width": "fill", "height": height, "class": cls, "points": [[0, 0], [100, 0], [100, 100], [0, 100]]}


def levels(one=False, step=0, every=False):
    state = {f"h{i}": value + (8 if every else 0) for i, value in enumerate(LEVELS)}
    if one:
        state["h2"] = 20
    state["h1"] += step
    return state


def clip():
    """Six rounded tiles whose header and fill the corners cut. The clip cuts lines and polygons, so both are polygons."""
    tiles = [{"type": "col", "width": 152, "height": 151, "justify": "space-between", "gap": 0, "class": "tile",
              "children": [quad(30, "head"), quad("{h%d}" % i, "fill")]} for i in range(6)]
    classes = {"tile": plain(S2, 24, clip=True), "head": {"fill-color": S3}, "fill": {"fill-color": ACC}}
    states = {"a": levels(), "one": levels(one=True), "all": levels(every=True), "frame": levels(step=2)}
    return {"clip": doc("clip", page(tiles), classes)}, states


def gauge(i):
    arc = {"type": "arc", "motion": {"kind": "none"}, "width": 140, "height": 140, "at": [50, 50], "class": "ring",
           "value": {"$": "v%d" % i, "min": 0, "max": 100}, "children": [label("{v%d}" % i, "num")]}
    return {"type": "box", "width": 152, "height": 151, "children": [arc]}


def gauges(one=False, step=0, every=False):
    state = {f"v{i}": value + (17 if every else 0) for i, value in enumerate(VALUES)}
    if one:
        state["v2"] = 91
    state["v1"] += step
    return state


def arcs():
    """Six gauges with a number each, their ease off: a value change lands at once on both sides."""
    classes = {"ring": {"arc-color": ACC, "track-color": S3, "arc-width": 12, "from": 135, "to": 45, "arc-knob": False, "border-width": 0},
               "num": {"font": "title", "color": FG}}
    states = {"a": gauges(), "one": gauges(one=True), "all": gauges(every=True), "frame": gauges(step=1)}
    return {"arcs": doc("arcs", page([gauge(i) for i in range(6)]), classes)}, states


def meter():
    """A 16 x 10 meter, 160 cells from one nested repeat, with one marked cell."""
    cell = {"type": "box", "width": 26, "height": 26,
            "class": "{sel == c * 10 + i ? 'mark' : (10 - i <= (c * 7 + t) % 11 ? 'lit' : 'dim')}",
            "at": {"x": "{(c * 30 + 15) * 100 / 480}", "y": "{(i * 30 + 25) * 100 / 320}"}}
    columns = {"type": "repeat", "count": 16, "as": "c", "children": [{"type": "repeat", "count": 10, "children": [cell]}]}
    root = {"type": "shapes", "width": "fill", "height": "fill", "style": plain(BG), "children": [columns]}
    classes = {"lit": plain(ACC, 4), "dim": plain(S2, 4), "mark": plain(FG, 4)}
    states = {"a": {"t": 3, "sel": 42}, "one": {"t": 3, "sel": 77}, "all": {"t": 8, "sel": 42}, "frame": {"t": 4, "sel": 42}}
    return {"meter": doc("meter", root, classes)}, states


def readings(count):
    """The four states of `count` cards with a reading each: one card changes, all do, one steps by a tenth."""
    a = {f"t{i}": f"{20 + i}.0" for i in range(count)}
    return {"a": a, "one": dict(a, t2="27.5"), "all": {f"t{i}": f"{30 + i}.5" for i in range(count)}, "frame": dict(a, t1="21.1")}


def reading_card(i, cls, width, height):
    return {"type": "col", "width": width, "height": height, "justify": "center", "align": "center", "class": cls,
            "children": [label("{t%d}" % i, "big")]}


def grad():
    """A ramp ground and four ramp cards with a reading."""
    classes = {"big": {"font": "title", "color": FG}}
    for i, (near, far) in enumerate(ENDS):
        classes["g%d" % i] = plain(near, 16, **{"gradient-to": far, "gradient-direction": "to-right", "fill-dither": False})
    ground = {"background-color": BG, "gradient-to": S3, "gradient-direction": "to-bottom", "fill-dither": False}
    root = page([reading_card(i, "g%d" % i, 231, 151) for i in range(4)], style=ground)
    return {"grad": doc("grad", root, classes)}, readings(4)


def shadow():
    """Six cards with a soft shadow."""
    soft = {"shadow-blur": 12, "shadow-y": 6, "shadow-color": "#000000", "shadow-opacity": 50}
    classes = {"big": {"font": "title", "color": FG}, "sh": plain(S2, 12, **soft)}
    root = page([reading_card(i, "sh", 132, 126) for i in range(6)], style={"background-color": MUTED}, padding=21, gap=21)
    return {"shadow": doc("shadow", root, classes)}, readings(6)


def write(out):
    for make in (reuse, clip, arcs, meter, grad, shadow):
        documents, states = make()
        for case, document in documents.items():
            (out / f"{case}.lumi.json").write_text(json.dumps(document, separators=(",", ":")))
            for name, state in states.items():
                (out / f"{case}.{name}.json").write_text(json.dumps(state, separators=(",", ":")))
