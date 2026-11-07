"""@req UI-94 - a surface with `cache` is drawn once into PSRAM and blitted, with the pixels a direct draw gives.

    python3 plugin/host/render/test_surface_cache.py

The carrier is scroll.py's `backdrop`: round 2's Glass page, 14 tiles scrolling over a gradient under three stretched
glow images (#1703), which costs what that page costs within 4 %. Each case's every frame is hashed against the same
document without `cache`, which draws directly:
  scroll    a sweep of the grid over the cached backdrop only blits it: no copy is drawn again, and without `cache`
            nothing is blitted (the cache is opt-in); the same with the backdrop a `shapes` group reading no `tick`
  refused   with no PSRAM to spare (--psram-free 0) nothing is cached and the panel says so once (F114)
  patched   a label, then a line, inside the backdrop changes under a spinner redrawn every frame: the copy is
            drawn again (a line invalidates the screen, not itself, and says so to the cache)
  base      a translucent backdrop over one plain colour is cached over that colour; over a gradient it is not (F115)
  filled    a backdrop painted by LumiLang's kernel (UI-134) is a surface that covers its box: cached with no colour under it,
            the same pixels, no copy drawn again while it is still
  shadowed  a box and a polygon casting a shadow (UI-137) inside a cached backdrop are drawn into the copy, the same pixels;
            a backdrop that casts one itself paints past its box, so it is drawn directly, said once, the same pixels
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "panel" / "test" / "lvglcmp"))
from rate import ROOT, clock_faces_render_binary  # noqa: E402
from scroll import backdrop_doc  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import calc, read  # noqa: E402

ARGS = ["--size", "480x320", "--dpi", "165", "--partial", "--no-tree", "--phases-hash"]
SWEEP = ["--tick", "200", "--board-loop", "--sweep", "rooms=0:-1:8"]
SPINNER = {"type": "shapes", "width": "20%", "height": "20%", "at": [50, 50], "children": [
    {"type": "polygon", "fill-color": "accent", "rotate": calc("tick * 0.36"),
     "points": [{"x": "50%", "y": "0%"}, {"x": "60%", "y": "50%"}, {"x": "40%", "y": "50%"}]}]}
NEEDLE = {"type": "line", "width": "30%", "height": "30%", "at": [50, 50], "stroke-color": "fg", "stroke-width": 3,
          "points": [{"x": "50%", "y": "50%"}, {"x": "50%", "y": "0%"}], "rotate": read("a")}
FLAT = {"background-color": "accent-container", "background-opacity": 50}
DISC = [{"radius": 50, "angle": a * 22.5} for a in range(16)]


def blobs(cached):
    """The Glass backdrop drawn by a `shapes` group: a ramp and three translucent discs."""
    disc = lambda colour, x, y, diameter: {"type": "polygon", "fill-color": colour, "opacity": 50, "width": diameter, "height": diameter, "at": [x, y],
                               "points": DISC}
    g = {"type": "shapes", "width": "100%", "height": "100%", "at": [50, 50], "children": [
        {"type": "box", "class": "wall", "width": "100%", "height": "100%"},
        disc("accent", 15, 20, "70%"), disc("shade", 85, 35, "60%"), disc("water", 45, 100, "80%")]}
    return {**g, "cache": True} if cached else g


def doc(cached, patched=False, wall=None, under=None, shapes=False):
    d = backdrop_doc(14, cached)
    root = d["root"]
    if shapes:
        root["children"][0] = blobs(cached)
    if patched:
        root["children"][0]["children"] += [{"type": "label", "at": [50, 50], "text": read("t")}, NEEDLE]
        root["children"].append(SPINNER)
    if wall:
        d["classes"]["wall"] = wall
    if under:
        root.update(under)
    return d


class Run:
    def __init__(self, exe, tmp):
        self.exe, self.tmp, self.fails = exe, Path(tmp), []

    def render(self, d, name, extra):
        path = self.tmp / f"{name}.lumi.json"
        path.write_text(json.dumps(d))
        r = subprocess.run([str(self.exe), *ARGS, "--doc", str(path), *extra], capture_output=True, text=True)
        tag = "@@SWEEP " if "--sweep" in extra else "@@PHASES "
        line = next((ln for ln in r.stdout.splitlines() if ln.startswith(tag)), None)
        if r.returncode or not line:
            sys.exit(f"render ({name}): exit {r.returncode}\n{r.stdout[-800:]}\n{r.stderr[-800:]}")
        out = json.loads(line[len(tag):])
        out["said"] = [ln for ln in (r.stdout + r.stderr).splitlines() if "cache:" in ln]
        return out

    def pair(self, name, extra, cached_extra=(), **kw):
        """The document with `cache` and without, which draws directly."""
        return (self.render(doc(True, **kw), name, [*extra, *cached_extra]),
                self.render(doc(False, **kw), name + "-direct", extra))

    def check(self, ok, what):
        if not ok:
            self.fails.append(what)


def scroll(t):
    c, o = t.pair("scroll", SWEEP)
    t.check(c["hash"] == o["hash"], f"scroll: the cached frames differ from the direct draw's ({c['hash']} != {o['hash']})")
    t.check(not c["cache_fills"] and c["cache_blits"] >= c["steps"],
            f"scroll: {c['cache_fills']} copies drawn and {c['cache_blits']} blits over {c['steps']} steps")
    t.check(not o["cache_blits"], "scroll: a backdrop without `cache` was blitted")
    s, so = t.pair("shapes", SWEEP, shapes=True)
    t.check(s["hash"] == so["hash"] and s["cache_blits"] >= s["steps"] and not s["cache_fills"],
            f"shapes: a still group, {s['cache_blits']} blits, {s['cache_fills']} copies, same pixels: {s['hash'] == so['hash']}")
    return o["hash"]


def refused(t, direct):
    c = t.render(doc(True), "refused", [*SWEEP, "--psram-free", "0"])
    t.check(c["hash"] == direct and not c["cache_fills"] and not c["cache_blits"],
            f"refused: cached anyway ({c['cache_fills']} fills) or other pixels ({c['hash']})")
    t.check(len(c["said"]) == 1 and "no room" in c["said"][0], f"refused: said {c['said']}, not one 'no room' line")


def patched(t):
    for what, after in (("label", {"t": "After", "a": 0}), ("line", {"t": "Before", "a": 60})):
        patch = ["--state", '{"t": "Before", "a": 0}', "--again-state", json.dumps(after), "--phases", "10"]
        c, o = t.pair(what, patch, patched=True)
        t.check(c["hash"] == o["hash"], f"patched {what}: the frames after the patch differ from the direct draw's")
        t.check(c["cache_fills"] >= 2, f"patched {what}: the copy was drawn {c['cache_fills']} time(s), not again")


def ground(t):
    cached, plain = t.pair("base", SWEEP, wall=FLAT, under={"style": {"background-color": "bg"}})
    t.check(cached["hash"] == plain["hash"] and cached["cache_blits"] and not cached["said"],
            f"base: over one colour, {cached['cache_blits']} blits, said {cached['said']}, same pixels: {cached['hash'] == plain['hash']}")
    ramp = {"style": {"background-color": "bg", "gradient-to": "accent", "gradient-direction": "to-bottom"}}
    cached, plain = t.pair("ramp", SWEEP, wall=FLAT, under=ramp)
    t.check(cached["hash"] == plain["hash"] and not cached["cache_blits"] and len(cached["said"]) == 1,
            f"ramp: over a gradient, {cached['cache_blits']} blits, said {cached['said']}, same pixels: {cached['hash'] == plain['hash']}")


def filled(run):
    wall = {"background-color": "#1b2030", "gradient-to": "#8aa0c8", "gradient-shape": "radial", "fill-pattern": "lines",
            "fill-color": "#ffffff", "fill-alpha": 20}
    cached, direct = run.pair("filled", SWEEP, wall=wall)
    run.check(cached["hash"] == direct["hash"] and cached["cache_blits"] >= cached["steps"] and not cached["cache_fills"] and not cached["said"],
              f"filled: {cached['cache_blits']} blits, {cached['cache_fills']} copies, said {cached['said']}, same pixels: {cached['hash'] == direct['hash']}")


SHADOWED_BOX = {"type": "box", "width": 90, "height": 60, "at": [30, 40], "style": {"background-color": "#f4f6fa", "border-radius": 10,
                "shadow-x": 5, "shadow-y": 7, "shadow-blur": 9, "shadow-opacity": 70, "shadow-color": "#000000"}}
SHADOWED_HAND = {"type": "shapes", "width": 120, "height": 120, "at": [70, 60], "children": [
    {"type": "polygon", "fill-color": "#ffffff", "width": "100%", "height": "100%", "rotate": 30, "points": [[56, 72], [57, 46], [50, 8], [43, 46], [44, 72]],
     "style": {"shadow-x": 5, "shadow-y": 5, "shadow-blur": 5, "shadow-color": "#000000"}}]}


def shadowed(run):
    """@req UI-137"""
    def holding(cached):
        document = doc(cached, wall=FLAT, under={"style": {"background-color": "bg"}})
        document["root"]["children"][0]["children"] += [SHADOWED_BOX, SHADOWED_HAND]
        return document
    cached, direct = run.render(holding(True), "shadowed", SWEEP), run.render(holding(False), "shadowed-direct", SWEEP)
    run.check(cached["hash"] == direct["hash"] and cached["cache_blits"] >= cached["steps"] and not cached["cache_fills"] and not cached["said"],
              f"shadowed: {cached['cache_blits']} blits, {cached['cache_fills']} copies, said {cached['said']}, same pixels: {cached['hash'] == direct['hash']}")
    moving = {**SHADOWED_BOX, "at": [calc("30 + a / 4"), 40]}
    hand = {**SHADOWED_HAND, "children": [{**SHADOWED_HAND["children"][0], "rotate": read("a")}]}
    def stepped(cached):
        document = doc(cached, wall=FLAT, under={"style": {"background-color": "bg"}})
        document["root"]["children"][0]["children"] += [moving, hand]
        return run.render(document, f"shadow-step{cached}", ["--state", '{"a": 0}', "--again-state", '{"a": 60}', "--phases", "10"])
    cached, direct = stepped(True), stepped(False)
    run.check(cached["hash"] == direct["hash"], "shadowed: a moved box and a turned hand in a cached backdrop draw other pixels than a direct draw")
    wall = {"background-color": "#1b2030", "border-radius": 12, "shadow-x": 6, "shadow-y": 8, "shadow-blur": 10, "shadow-opacity": 60}
    cached, direct = run.pair("casting", SWEEP, wall=wall)
    run.check(cached["hash"] == direct["hash"] and not cached["cache_blits"] and len(cached["said"]) == 1,
              f"casting: a backdrop that casts a shadow, {cached['cache_blits']} blits, said {cached['said']}, same pixels: {cached['hash'] == direct['hash']}")


def main():
    exe = clock_faces_render_binary(ROOT, "480x320")
    with tempfile.TemporaryDirectory() as tmp:
        t = Run(exe, tmp)
        refused(t, scroll(t))
        patched(t)
        ground(t)
        filled(t)
        shadowed(t)
    for f in t.fails:
        print("FAIL:", f)
    print(f"surface-cache: {'ok' if not t.fails else f'{len(t.fails)} failure(s)'} (scroll, shapes, refused, patched, base, ramp, filled, shadowed)")
    return 1 if t.fails else 0


if __name__ == "__main__":
    sys.exit(main())
