#!/usr/bin/env python3
"""Write the std library's `ticks`, `hand` and `scale` components (lumilang/lib/std/components/*.json).

    stdgen.py OUT_DIR

Each is what the engine's C wrote for the same parameters (lumilang_dial.inc, lumilang_scale.inc), as a document.
"""
import json
import sys
from pathlib import Path

# A dial's sweep, as line_tick_angle()/line_sweep_angle(): `to` equal to `from` is the full circle.
SWEEP = "(wrap(to - from, 360) || 360)"
# x and y of a polar point, as line_polar_point() places it: the radius in whole pixels of half the shorter side
# (r doubled and rounded, 50 the edge), the box's centre in whole pixels, each offset cut toward zero; in percent of the box.
def polar(r, a):
    rp = f"floor(floor(min(w, h) / 2) * round(2 * {r}) / 100)"
    return [f"{{(floor(w / 2) + {rp} * cos({a}) - {rp} * cos({a}) % 1) * 100 / w}}",
            f"{{(floor(h / 2) + {rp} * sin({a}) - {rp} * sin({a}) % 1) * 100 / h}}"]


TICKS = {
    "params": {"count": 12, "from": 0, "to": 360, "inner": 0, "outer": 0, "class": [], "style": {}},
    # line_tick_angle(): whole degrees a step, the full circle spaced with no seam
    "root": {"type": "shapes", "binding": {"st": "{floor(" + SWEEP + " / (wrap(to - from, 360) ? count - 1 : count))}"},
             "children": [
        {"type": "repeat", "count": {"param": "count"}, "as": "k", "children": [
            {"type": "line", "class": {"param": "class"}, "style": {"param": "style"},
             "points": [polar("inner", "from + k * st"), polar("outer", "from + k * st")]}]}]},
    "example": {"instance": {"width": 200, "height": 200, "count": 12, "from": 270, "to": 270, "inner": 35, "outer": 46,
                             "style": {"stroke-color": "fg", "stroke-width": 3}}},
}

# line_sweep_angle(): the value's min..max onto from..to in whole degrees, held to the sweep; a full circle wraps.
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
    """shadowed_ticks / shadowed_needle: the part drawn twice, a shade offset under the face, as before."""
    params = {**{k: v for k, v in own["params"].items() if k not in ("class", "style")}, **defaults}
    passed = {k: {"param": k} for k in own["params"] if k not in ("class", "style")}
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


# lv_dpx(n) as the C scale's theme look took it: LVGL's dpi is LV_DPI_DEF (130) on every panel, no display sets its own,
# so 2 dp is 2 px and 6 dp 5 px. A length param of 0 takes it; a stated one is rounded as a size is.
def px_or_dp(param, dp):
    return f"{{{param} > 0 ? ceil({param} - 0.05) : {max(1, (130 * dp + 80) // 160)}}}"


RR = "floor(min(w, h) / 2)"       # the ring's outer radius: half the shorter side, from the top left
A = "(wrap(from, 360) + k * st)"   # tick k's angle


def dial_point(r, a=A):
    """A point `r` px past the ring's outer edge on angle `a`, in percent of the group."""
    return [f"{{({RR} + ({RR} + {r}) * cos({a})) * 100 / w}}", f"{{({RR} + ({RR} + {r}) * sin({a})) * 100 / h}}"]


def dial_run():
    """Every tick but the ends of a part ring (drawn below, stopping at the ring's edge) and a whole ring's last (on its
    first), a major or the minor between, and a major's number: one repeat, so 121 ticks stay within a group's 255
    repeat instances; round at the free end, the ring's end under the ring."""
    major = "k % major_every == 0"
    return {"type": "repeat", "count": {"param": "ticks"}, "as": "k", "children": [
        {"type": "line", "class": [f"{{{major} ? 'major' : 'minor'}}", {"param": "look"}, {"param": "look_if"}],
         "style": {"stroke-width": {"param": "sw"}, "stroke-color": {"param": "tint"}},
         "hidden": f"{{k == ticks - 1 || k == 0 && part || !({major} ? shown_major : shown_minor)}}",
         "points": [dial_point("jo"), dial_point(f"({major} ? cM : cm)")]},
        {"type": "label", "class": {"param": "class"}, "style": {"param": "label_style"}, "hidden": "{!labels || k % major_every != 0}",
         "text": "{fixed(min + k * (max - min) / (ticks - 1), dec)}",
         "anchor": [50, 50], "at": [f"{{({RR} + abs({RR} + lr) * cos({A} + ({RR} + lr < 0) * 180)) * 100 / w}}",
                f"{{({RR} + abs({RR} + lr) * sin({A} + ({RR} + lr < 0) * 180)) * 100 / h}}"]}]}


def dial_end(last, major):
    """A part ring's first or last tick, which stops at the ring's edge: tick 0 is a major, the last a major or a minor."""
    a = "(wrap(from, 360) + (ticks - 1) * st)" if last else "wrap(from, 360)"
    shown = "part" + ((" && (ticks - 1) % major_every " + ("==" if major else "!=") + " 0") if last else "")
    shown += " && shown_major" if major else " && shown_minor"
    return {"type": "line", "class": ["major" if major else "minor", {"param": "look"}, {"param": "look_if"}],
            "style": {"stroke-width": {"param": "sw"}, "stroke-color": {"param": "tint"}},
            "hidden": "{!(" + shown + ")}", "points": [dial_point("je", a), dial_point("cM" if major else "cm", a)]}


def exact(x, d):
    return f"abs({x} * {10 ** d} - round({x} * {10 ** d})) < 0.001"


def places(x):
    """The fewest decimals (0-4) that write x exactly, else 5."""
    return "{" + " : ".join(f"{exact(x, d)} ? {d}" for d in range(5)) + " : 5}"


# Derived values, as params a definition computes from the others: an instance does not state them.
DERIVED = {
    "sw": px_or_dp("stroke", 2),                # the ring's and every tick's width
    "tl": px_or_dp("tick_length", 6),           # a major tick's length
    "ml": "{tick_length > 0 ? floor(tl * 3 / 5) : tl}",   # a minor's: three fifths of a stated length, else as long
    "into": "{min(sw, 2) / 2}",                  # how far a tick reaches into the ring: half its width, at most a px
    "jo": "{outer ? -into : into - sw}",         # the joint, px past the ring's outer edge
    "je": "{outer ? 0 : -sw}",                   # a part ring's end tick's joint: at the ring's edge
    "cM": "{outer ? max(tl - sw * 1.5, -into) : min(sw / 2 - sw - tl, into - sw)}",   # a major's free end's centre
    "cm": "{outer ? max(ml - sw * 1.5, -into) : min(sw / 2 - sw - ml, into - sw)}",
    "shown_major": "{outer ? tl > sw : tl > 0}",   # a tick that does not leave the ring is not drawn
    "shown_minor": "{outer ? ml > sw : ml > 0}",
    "part": "{wrap(to - from, 360) != 0}",
    "st": "{(wrap(to - from, 360) || 360) / (ticks - 1)}",
    # scale_decimals(): the fewest decimals (at most four) that write each major number exactly, else two figures to
    # the step between majors
    "q": "{major_every * (max - min) / (ticks - 1)}",
    "dm": places("min"),
    "dq": places("q"),
    "dec": "{max(dm, dq) < 5 ? max(dm, dq) : clamp(ceil(1 - log10(abs(q)) - 0.00001), 1, 4)}",
    "lr": "{outer ? tl + 15 : -tl - 15}",        # the numbers' circle, px past the ring (lv_scale's gap of 15)
}

SCALE = {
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


# A graduated bar (lv_scale's linear modes, scale_bar() and scale_main_draw()): ticks of the bar's width stepped along
# its line, each its whole share of the span and the last at the far end; flat-ended rectangles. `flip`: the ticks and
# numbers on the line's other side (horizontal-top, vertical-right).
BAR_DERIVED = {k: DERIVED[k] for k in ("sw", "tl", "ml", "q", "dm", "dq", "dec")}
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


SCALE_HBAR, SCALE_VBAR = bar(False), bar(True)


def main(out):
    out = Path(out)
    lib = json.loads((out.parent / "library.json").read_text())
    for name in ("ticks", "hand", "scale_dial", "scale_hbar", "scale_vbar"):
        if name not in lib["export"] and True:
            lib["export"].append(name)
    lib["export"].sort()
    lib["version"] = "2.2.0"
    (out.parent / "library.json").write_text(json.dumps(lib, indent=2) + "\n")
    comps = [("ticks", TICKS), ("hand", HAND), ("shadowed_ticks", SHADOWED_TICKS), ("shadowed_needle", SHADOWED_NEEDLE)]
    if "SCALE" in globals():
        comps += [("scale_dial", SCALE), ("scale_hbar", SCALE_HBAR), ("scale_vbar", SCALE_VBAR)]
    for name, comp in comps:
        (out / f"{name}.json").write_text(json.dumps(comp, indent=2) + "\n")
    print("wrote", out)


if __name__ == "__main__":
    main(sys.argv[1])
