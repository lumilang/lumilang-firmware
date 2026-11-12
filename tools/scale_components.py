#!/usr/bin/env python3
"""Write the std library's `ticks`, `hand`, `scale_dial`, `scale_horizontal` and `scale_vertical` components, and the
shadowed pair over them (lumilang/lib/std/components/*.json), and keep library.json's export list.

    python3 tools/scale_components.py lumilang/lib/std/components

Each is what the engine's C scale, ticks and needle drew for the same parameters, as a document: the arithmetic is
written once here and reviewed as Python. lumilanglib lowers a `scale`, `line.ticks` and `line.needle` to these
(lumilang-tools lower.js). @req UI-31 @req UI-30 @req UI-32

Written for the template path (std 2.3): every repeat holds one child, reads its index as `i` (an `as` repeat takes one
of a group's 255 repeat entries an instance), picks no class by the index, and a tick's points read nothing: tick 0 is
drawn once in its own box and instance i is placed by a polar `at` and turned by an affine `rotate`. A dial's majors and
numbers are runs of `majors` instances, a count the sender writes as floor((ticks - 1) / major_every) + 1 (a repeat
count is a literal); tools/std_specialise.mjs writes it as it folds an instance's literal params.
"""
import copy
import json
import re
import sys
from pathlib import Path

# A dial's sweep, as the C's line_tick_angle()/line_sweep_angle(): `to` equal to `from` is the full circle.
SWEEP = "(wrap(to - from, 360) || 360)"


def polar(radius, angle):
    """x and y of a polar point, as the C's line_polar_point() placed it: the radius in whole pixels of half the shorter
    side (doubled and rounded, 50 the edge), the box's centre in whole pixels, each offset cut toward zero; in percent
    of the box."""
    radius_px = f"floor(floor(min(w, h) / 2) * round(2 * {radius}) / 100)"
    return [f"{{(floor(w / 2) + {radius_px} * cos({angle}) - {radius_px} * cos({angle}) % 1) * 100 / w}}",
            f"{{(floor(h / 2) + {radius_px} * sin({angle}) - {radius_px} * sin({angle}) % 1) * 100 / h}}"]


TICKS = {
    "params": {"count": 12, "from": 0, "to": 360, "inner": 0, "outer": 0, "class": [], "style": {}},
    # whole degrees a step, the full circle spaced with no seam
    "root": {"type": "shapes", "binding": {"st": "{floor(" + SWEEP + " / (wrap(to - from, 360) ? count - 1 : count))}"},
             "children": [
        {"type": "repeat", "count": {"param": "count"}, "as": "k", "children": [
            {"type": "line", "class": {"param": "class"}, "style": {"param": "style"},
             "points": [polar("inner", "from + k * st"), polar("outer", "from + k * st")]}]}]},
    "example": {"instance": {"width": 200, "height": 200, "count": 12, "from": 270, "to": 270, "inner": 35, "outer": 46,
                             "style": {"stroke-color": "fg", "stroke-width": 3}}},
}

# the value's min..max onto from..to in whole degrees, held to the sweep; a full circle wraps
HAND_ANGLE = ("from + (wrap(to - from, 360) ? clamp(floor(wrap(to - from, 360) * (value - min) / (max - min)), 0, wrap(to - from, 360))"
              " : floor(360 * wrap(value - min, max - min) / (max - min)))")
HAND = {
    "params": {"value": 0, "min": 0, "max": 100, "length": 0, "from": 0, "to": 360, "class": [], "style": {}},
    "root": {"type": "shapes",
             # the angle eased, round the short way on a full circle; whole degrees where it is drawn
             "binding": {"a": {"expr": HAND_ANGLE, "ease": "follow", "min": {"param": "from"},
                               "cyclic": "{wrap(to - from, 360) ? 0 : 360}"}},
             "children": [
                 {"type": "line", "class": {"param": "class"}, "style": {"param": "style"},
                  "points": [["{floor(w / 2) * 100 / w}", "{floor(h / 2) * 100 / h}"], polar("length", "floor(a)")]}]},
    "example": {"instance": {"width": 200, "height": 200, "value": "{second}", "min": 0, "max": 59, "length": 40,
                             "from": 270, "to": 270, "style": {"stroke-color": "accent", "stroke-width": 3}},
                "state": {"second": 15}},
}


def shadowed(kind, own, defaults, example):
    """shadowed_ticks / shadowed_needle: the part drawn twice, a shade offset under the face."""
    params = {**{key: value for key, value in own["params"].items() if key not in ("class", "style")}, **defaults}
    passed = {key: {"param": key} for key in own["params"] if key not in ("class", "style")}
    return {
        "params": params,
        "root": {"type": "box", "children": [
            {"type": kind, "id": "shade", "width": "100%", "height": "100%", "at": {"param": "shadow_at"}, **passed,
             "style": {"stroke-color": {"param": "shade"}, "stroke-width": {"param": "stroke"}, "opacity": {"param": "shadow_opacity"}}},
            {"type": kind, "id": "face", "width": "100%", "height": "100%", "at": [50, 50], **passed,
             "style": {"stroke-color": {"param": "color"}, "stroke-width": {"param": "stroke"}}}]},
        "example": example,
    }


SHADOWED_TICKS = shadowed("ticks", TICKS, {"stroke": 3, "color": "fg", "shade": "bg", "shadow_opacity": 45, "shadow_at": [50.6, 51]},
                          {"instance": {"width": 200, "height": 200, "count": 11, "from": 135, "to": 45, "inner": 37.5, "outer": 41.6}})
SHADOWED_NEEDLE = shadowed("hand", HAND, {"stroke": 5, "color": "accent", "shade": "bg", "shadow_opacity": 40, "shadow_at": [50.7, 51.1]},
                           {"instance": {"width": 200, "height": 200, "value": "{value}", "min": 0, "max": 100, "length": 43,
                                         "from": 135, "to": 45}, "state": {"value": 60}})


def default_length(parameter, display_points):
    """A length parameter: a stated one rounded as a size is, 0 the C scale's theme default of `display_points` dp, which
    is lv_dpx() at LV_DPI_DEF (130) on every panel: 2 dp is 2 px and 6 dp 5 px."""
    return f"{{{parameter} > 0 ? ceil({parameter} - 0.05) : {max(1, (130 * display_points + 80) // 160)}}}"


RING_RADIUS = "floor(min(w, h) / 2)"          # the ring's outer radius: half the shorter side, from the top left
CENTRE = "(floor(min(w, h) / 2) - 0.5)"      # its centre, on the pixel edge: a stroke's point names a pixel's middle
TICK_ANGLE = "(wrap(from, 360) + k * st)"     # tick k's angle


def dial_point(radius, angle=TICK_ANGLE):
    """A point `radius` px past the ring's outer edge on `angle`, in percent of the group."""
    return [f"{{({CENTRE} + ({RING_RADIUS} + {radius}) * cos({angle})) * 100 / w}}",
            f"{{({CENTRE} + ({RING_RADIUS} + {radius}) * sin({angle})) * 100 / h}}"]


def dial_run():
    """Every tick but the ends of a part ring (drawn below, stopping at the ring's edge) and a whole ring's last (on its
    first), a major or the minor between, and a major's number: one repeat, so 121 ticks stay within a group's 255
    repeat instances; round at the free end, the ring's end under the ring."""
    major = "k % major_every == 0"
    return {"type": "repeat", "count": {"param": "ticks"}, "as": "k", "children": [
        {"type": "line", "class": [f"{{{major} ? 'major' : 'minor'}}", {"param": "look"}, {"param": "look_if"}],
         "style": {"stroke-width": {"param": "sw"}, "stroke-color": {"param": "tint"}},
         "hidden": f"{{k == ticks - 1 || k == 0 && part || !({major} ? shown_major : shown_minor)}}",
         "points": [dial_point("jo"), dial_point(f"({major} ? major_end : minor_end)")]},
        {"type": "label", "class": {"param": "class"}, "style": {"param": "label_style"}, "hidden": "{!labels || k % major_every != 0}",
         "text": "{fixed(min + k * (max - min) / (ticks - 1), dec)}",
         "anchor": [50, 50],
         "at": [f"{{({RING_RADIUS} + abs({RING_RADIUS} + lr) * cos({TICK_ANGLE} + ({RING_RADIUS} + lr < 0) * 180)) * 100 / w}}",
                f"{{({RING_RADIUS} + abs({RING_RADIUS} + lr) * sin({TICK_ANGLE} + ({RING_RADIUS} + lr < 0) * 180)) * 100 / h}}"]}]}


def dial_end(last, major):
    """A part ring's first or last tick, which stops at the ring's edge: tick 0 is a major, the last a major or a minor."""
    angle = "(wrap(from, 360) + (ticks - 1) * st)" if last else "wrap(from, 360)"
    shown = "part" + ((" && (ticks - 1) % major_every " + ("==" if major else "!=") + " 0") if last else "")
    shown += " && shown_major" if major else " && shown_minor"
    return {"type": "line", "class": ["major" if major else "minor", {"param": "look"}, {"param": "look_if"}],
            "style": {"stroke-width": {"param": "sw"}, "stroke-color": {"param": "tint"}},
            "hidden": "{!(" + shown + ")}", "points": [dial_point("je", angle), dial_point("major_end" if major else "minor_end", angle)]}


def exact_at(value, decimals):
    return f"abs({value} * {10 ** decimals} - round({value} * {10 ** decimals})) < 0.001"


def decimals_of(value):
    """The fewest decimals (0-4) that write `value` exactly, else 5."""
    return "{" + " : ".join(f"{exact_at(value, decimals)} ? {decimals}" for decimals in range(5)) + " : 5}"


# Derived values, as params a definition computes from the others: an instance does not state them.
DERIVED = {
    "sw": default_length("stroke", 2),          # the ring's and every tick's width
    "tl": default_length("tick_length", 6),     # a major tick's length
    "ml": "{tick_length > 0 ? floor(tl * 3 / 5) : tl}",   # a minor's: three fifths of a stated length, else as long
    "into": "{min(sw, 2) / 2}",                  # how far a tick reaches into the ring: half its width, at most a px
    "jo": "{outer ? -into : into - sw}",         # the joint, px past the ring's outer edge
    "je": "{outer ? 0 : -sw}",                   # a part ring's end tick's joint: at the ring's edge
    "major_end": "{outer ? max(tl - sw * 1.5, -into) : min(sw / 2 - sw - tl, into - sw)}",   # a major's free end's centre
    "minor_end": "{outer ? max(ml - sw * 1.5, -into) : min(sw / 2 - sw - ml, into - sw)}",
    "shown_major": "{outer ? tl > sw : tl > 0}",   # a tick that does not leave the ring is not drawn
    "shown_minor": "{outer ? ml > sw : ml > 0}",
    "part": "{wrap(to - from, 360) != 0}",
    "st": "{(wrap(to - from, 360) || 360) / (ticks - 1)}",
    # the fewest decimals (at most four) that write each major number exactly, else two figures to the step between majors
    "q": "{major_every * (max - min) / (ticks - 1)}",
    "dm": decimals_of("min"),
    "dq": decimals_of("q"),
    "dec": "{max(dm, dq) < 5 ? max(dm, dq) : clamp(ceil(1 - log10(abs(q)) - 0.00001), 1, 4)}",
    "lr": "{outer ? tl + 15 : -tl - 15}",        # the numbers' circle, px past the ring (lv_scale's gap of 15)
}

SCALE_DIAL = {
    "params": {"outer": 0, "labels": 1, "min": 0, "max": 100, "ticks": 6, "major_every": 1, "from": 270, "to": 270,
               "stroke": 0, "tick_length": 0, "tint": "", "look": "none", "look_if": "none", "label_style": {},
               "class": [], "style": {}, **DERIVED},
    # the C scale's look: the ring dim like an unswept arc, majors readable, minors quieter; a scale's colour (the
    # document's class `look`, one a condition picks `look_if`) paints all three
    "classes": {"major": {"stroke-color": "fg"}, "minor": {"stroke-color": "muted"},
                "ring": {"arc-color": "surface-3", "track-color": "surface-3"}, "none": {}},
    "root": {"type": "box", "class": {"param": "class"}, "style": {"param": "style"}, "children": [
        {"type": "shapes", "width": "100%", "height": "100%",
         "children": [dial_run(), dial_end(False, True), dial_end(True, True), dial_end(True, False)]},
        {"type": "arc", "width": "100%", "height": "100%", "value": 0,
         "class": ["ring", {"param": "look"}, {"param": "look_if"}],
         "style": {"arc-width": {"param": "sw"}, "arc-color": {"param": "tint"}, "track-color": {"param": "tint"},
                   "arc-knob": False, "from": {"param": "from"}, "to": {"param": "to"}}}]},
    "example": {"instance": {"width": 200, "height": 200, "min": 0, "max": 60, "ticks": 61, "major_every": 5, "labels": 0}},
}


# A graduated bar (lv_scale's linear modes): ticks of the bar's width stepped along its line, each its whole share of
# the span and the last at the far end; flat-ended rectangles. `flip`: the ticks and numbers on the line's other side
# (horizontal-top, vertical-right).
BAR_DERIVED = {key: DERIVED[key] for key in ("sw", "tl", "ml", "q", "dm", "dq", "dec")}
BAR_DERIVED.update({
    "half": "{floor(sw / 2)}",                       # half the line's width, as lv_scale took it
    "high": "{ceil((sw - 1) / 2)}",                  # lv_draw_line()'s rectangle: this far before the tick's place
    "sl": "{flip ? -tl : tl}",                       # a major's length, signed: ticks below or right of the line
    "slm": "{flip ? -ml : ml}",
})


def bar(vertical):
    if vertical:   # tick 0 at the bottom; the line at the right (vertical-left) or the left
        across = "(flip ? half - 1 : w - 2 + half)"
        place = "(k == ticks - 1 ? 0 : h - 1 - floor(k * h / (ticks - 1)))"

        def tick(length):
            return {"width": f"{{abs({length})}}", "height": {"param": "sw"}, "anchor": [0, 0],
                    "at": [f"{{({across} - max({length}, 0)) * 100 / w}}", f"{{({place} - high) * 100 / h}}"]}
        line = {"width": {"param": "sw"}, "height": "{100% + half - 1}", "anchor": [0, 0],
                "at": [f"{{({across} - high) * 100 / w}}", 0]}
        label = {"anchor": ["{flip ? 0 : 100}", 50], "at": [f"{{({across} - sl) * 100 / w}}", f"{{{place} * 100 / h}}"]}
    else:          # tick 0 at the left; the line at the top (horizontal-bottom) or the bottom
        across = "(flip ? h - 1 + half : half)"
        place = "(k == ticks - 1 ? w - 1 : floor(k * w / (ticks - 1)))"

        def tick(length):
            return {"width": {"param": "sw"}, "height": f"{{abs({length})}}", "anchor": [0, 0],
                    "at": [f"{{({place} - high) * 100 / w}}", f"{{({across} + min({length}, 0)) * 100 / h}}"]}
        line = {"width": "{100% + half - 1}", "height": {"param": "sw"}, "anchor": [0, 0],
                "at": ["{-half * 100 / w}", f"{{({across} - high) * 100 / h}}"]}
        label = {"anchor": [50, "{flip ? 100 : 0}"], "at": [f"{{{place} * 100 / w}}", f"{{({across} + sl) * 100 / h}}"]}
    text = "{fixed(min + k * (max - min) / (ticks - 1), dec)}"
    return {
        "params": {"flip": 0, "labels": 1, "min": 0, "max": 100, "ticks": 6, "major_every": 1, "stroke": 0,
                   "tick_length": 0, "tint": "", "look": "none", "look_if": "none", "label_style": {}, "class": [], "style": {}, **BAR_DERIVED},
        "classes": {"major": {"background-color": "fg"}, "minor": {"background-color": "muted"},
                    "ring": {"background-color": "surface-3"}, "none": {}},
        # the C bar painted past its box by its longest tick, widest number and line: numbers are not measured here
        "root": {"type": "shapes", "class": {"param": "class"}, "style": {"param": "style"},
                 "overflow": "{tl + 2 * sw + 48}", "children": [
            # one repeat, a tick (major or minor) and a major's number: 121 ticks within a group's 255 repeat instances
            {"type": "repeat", "count": {"param": "ticks"}, "as": "k", "children": [
                {"type": "box", "class": ["{k % major_every ? 'minor' : 'major'}", {"param": "look"}, {"param": "look_if"}],
                 "style": {"background-color": {"param": "tint"}},
                 "hidden": "{k % major_every ? ml <= 0 : tl <= 0}", **tick("(k % major_every ? slm : sl)")},
                {"type": "label", "class": {"param": "class"}, "style": {"param": "label_style"}, "text": text,
                 "hidden": "{!labels || k % major_every != 0}", **label}]},
            {"type": "box", "class": ["ring", {"param": "look"}, {"param": "look_if"}], "style": {"background-color": {"param": "tint"}}, **line}]},
        "example": {"instance": {"width": 40 if vertical else 200, "height": 200 if vertical else 40, "ticks": 11,
                                 "major_every": 5}},
    }


# ------------------------------------------------------------------------------------------- the template forms
# The forms above, rewritten for the template path: the arithmetic of radii, lengths and angles stays theirs.

def box_local_ticks():
    """std.ticks: tick 0 a literal line across its own box, the box `width` the tick's length and 1 high, placed on its
    radius by a polar `at` and turned about its centre by from + i x st."""
    ticks = copy.deepcopy(TICKS)
    tick = ticks["root"]["children"][0]["children"][0]
    tick["points"] = [[0, 50], [100, 50]]
    tick["width"] = "{(round(2 * outer) - round(2 * inner)) / 2 * 1%}"   # of a square group's side: no w/h in a size
    tick["height"] = 1
    tick["at"] = {"radius": "{(round(2 * inner) + round(2 * outer)) / 4}", "angle": "{from + k * st}"}
    tick["rotate"] = "{from + k * st}"
    return ticks


def dial_ticks(major):
    """A dial's minor or major ticks as their own run: one line of a literal class, hidden by a cycle of the index,
    tick 0 across its own box placed by a polar `at` and turned by k x st."""
    cycle = "k % major_every != 0" if major else "k % major_every == 0"
    shown = "shown_major" if major else "shown_minor"
    end = "major_end" if major else "minor_end"
    return {"type": "repeat", "count": {"param": "ticks"}, "as": "k", "children": [
        {"type": "line", "class": ["major" if major else "minor", {"param": "look"}, {"param": "look_if"}],
         "style": {"stroke-width": {"param": "sw"}, "stroke-color": {"param": "tint"}},
         "hidden": f"{{{cycle} || k == ticks - 1 || k == 0 && part || !{shown}}}",
         "points": [[0, 50], [100, 50]], "width": f"{{abs({end} - jo)}}", "height": 1,
         "at": {"radius": f"{{({RING_RADIUS} + ({end} + jo) / 2) * 50 / {RING_RADIUS}}}",
                "angle": "{wrap(from, 360) + k * st}"},
         "rotate": "{wrap(from, 360) + k * st}"}]}


def dial_majors(numbers):
    """The major ticks or the numbers as a run of `majors` instances, instance k at tick k x major_every."""
    if numbers:
        text = json.dumps(dial_run()["children"][1]).replace("k % major_every != 0", "0").replace("k * st", "k * major_every * st")
        text = text.replace("min + k * (max - min)", "min + k * major_every * (max - min)")
        return {"type": "repeat", "count": {"param": "majors"}, "as": "k", "children": [json.loads(text)]}
    run = dial_ticks(True)
    line = run["children"][0]
    line["hidden"] = "{k * major_every == ticks - 1 || k == 0 && part || !shown_major}"
    line["at"]["angle"] = line["rotate"] = "{wrap(from, 360) + k * major_every * st}"
    run["count"] = {"param": "majors"}
    return run


def template_dial():
    dial = copy.deepcopy(SCALE_DIAL)
    dial["params"]["majors"] = 6
    dial["root"]["children"][0]["children"] = [dial_ticks(False), dial_majors(False), dial_majors(True), dial_end(False, True),
                                               dial_end(True, True), dial_end(True, False)]
    return dial


def template_bar(vertical):
    """A bar's one repeat (a tick picking major or minor per instance, and a number) split into a minor run, a major run
    (each one box of a literal class and a constant length) and a number run; a computed anchor becomes a param."""
    b = bar(vertical)
    root = b["root"]
    tick, label = root["children"][0]["children"]

    def run(major):
        t = copy.deepcopy(tick)
        t["class"] = ["major" if major else "minor", {"param": "look"}, {"param": "look_if"}]
        t["hidden"] = "{k % major_every ? 1 : tl <= 0}" if major else "{k % major_every ? ml <= 0 : 1}"
        text = json.dumps(t).replace("(k % major_every ? slm : sl)", "sl" if major else "slm")
        return {"type": "repeat", "count": {"param": "ticks"}, "as": "k", "children": [json.loads(text)]}

    label = copy.deepcopy(label)
    for n, a in enumerate(label["anchor"]):
        if isinstance(a, str) and "{" in a:
            key = "anchor_x" if n == 0 else "anchor_y"
            b["params"][key] = a
            label["anchor"][n] = {"param": key}
    root["children"] = [run(False), run(True), {"type": "repeat", "count": {"param": "ticks"}, "as": "k", "children": [label]},
                        *root["children"][1:]]
    return b


def no_as(repeat):
    """A run without `as`, its index read as `i`."""
    if repeat.get("type") != "repeat" or repeat.get("as") != "k":
        return repeat
    text = json.dumps({key: value for key, value in repeat.items() if key != "as"})
    return json.loads(re.sub(r'("[^"]*\{[^"]*")', lambda m: re.sub(r"\bk\b", "i", m.group(1)), text))


def strip_as(component):
    root = component["root"]
    groups = [root] if root.get("type") == "shapes" else [c for c in root.get("children", []) if c.get("type") == "shapes"]
    for group in groups:
        group["children"] = [no_as(child) for child in group["children"]]
    return component


COMPONENTS = {"ticks": strip_as(box_local_ticks()), "hand": HAND, "shadowed_ticks": SHADOWED_TICKS,
              "shadowed_needle": SHADOWED_NEEDLE, "scale_dial": strip_as(template_dial()),
              "scale_horizontal": strip_as(template_bar(False)), "scale_vertical": strip_as(template_bar(True))}


def main(output):
    output = Path(output)
    library_path = output.parent / "library.json"
    library = json.loads(library_path.read_text())
    library["export"] = sorted(set(library["export"]) | set(COMPONENTS))
    library["version"] = "2.3.0"
    library_path.write_text(json.dumps(library, indent=2) + "\n")
    for name, component in COMPONENTS.items():
        (output / f"{name}.json").write_text(json.dumps(component, indent=2) + "\n")
    print("wrote", output)


if __name__ == "__main__":
    main(sys.argv[1])
