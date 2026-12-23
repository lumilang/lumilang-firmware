#!/usr/bin/env python3
# @req UI-61
# @req FMT-9
# @req UI-97
# @req UI-2
"""A theme a server sets on a running screen draws what that theme draws from the start.

    python3 plugin/host/render/test_theme_live.py

LIVE: every lumilang/examples document, re-themed on the glass with Home
Assistant's default dark theme, is byte-identical to the same document rendered
in that theme from the start. KEPT: a theme changed live keeps every box, a
scroller's offset after a drag, a toggle tapped, a slider dragged and a button
held, each drawn as the theme from the start with the same touch. MANY: ten toggles
tapped all stay tapped. SPLIT: two tokens that shared a colour and now differ are built
again instead, and still match. OVERRIDDEN: a hex colour a later class overrides, on a
text run or a shapes text, builds the screen again as on a widget. BACK: a cleared message draws the panel's own
theme again. REPORT: names the theme contract, an unreadable colour is walked and named, an unknown key
refused, and night ignores colours. PAPER: e-paper is light whatever is stored or served, a refused
mode reported as ignored; mono on an LCD keeps its dark. GROUND: with a layer up, the tree dump grounds the top plane
and an unpainted row in the layer on what is drawn under them, the theme's bg, never LVGL's default white.
"""
import json
import os
import subprocess
import sys
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from render_test_util import ROOT, render_binary  # noqa: E402

SIZES = ("320x240", "480x320")
HA_DARK = {"seed": "#03a9f4", "mode": "dark", "colors": {
    "bg": "#111111", "surface-1": "#1c1c1c", "surface-2": "#282828", "fg": "#e1e1e1",
    "muted": "#9b9b9b", "ok": "#4caf50", "warn": "#ff9800", "danger": "#db4437",
    "light": "#ff9800", "heat": "#ff8100", "cool": "#2b9af9", "water": "#00bcd4",
    "shade": "#926bc7", "accent": "#03a9f4"}}
TILE = {"lumilang": 1, "id": "tile", "root": {"type": "col", "width": "fill", "height": "fill", "children": [
    {"type": "box", "id": "card", "width": 200, "height": 60,
     "style": {"background-color": "surface-1", "border-color": "outline", "border-width": 1},
     "children": [{"type": "label", "id": "name", "text": "Kitchen", "style": {"color": "fg"}},
                  {"type": "label", "id": "state", "text": "On", "style": {"color": "muted"}}]},
    {"type": "image", "id": "icon", "src": "play", "alt": "Play", "tint": "light"},
    {"type": "bar", "id": "level", "value": 40, "width": 200}]}}
# A screen with no hex literal: a scroller, a toggle, a button and a slider, each touched before the theme changes.
KEPT = {"lumilang": 1, "id": "kept", "root": {"type": "col", "width": "fill", "height": "fill", "children": [
    {"type": "col", "id": "list", "width": 200, "height": 80, "scroll": "y", "style": {"background-color": "surface-1"},
     "children": [{"type": "label", "id": f"r{row}", "text": f"Row {row}", "height": 30, "style": {"color": "fg"}} for row in range(8)]},
    {"type": "toggle", "id": "sw", "value": {"$": "sw"}},
    {"type": "button", "id": "go", "width": 120, "height": 40, "on": {"tap": {"emit": "go.tap"}},
     "children": [{"type": "label", "text": "Go"}]},
    {"type": "slider", "id": "lvl", "value": {"$": "lvl"}, "width": 200, "on": {"change": {"emit": "lvl.set"}}}]}}
KEPT_STATE = ["--state", json.dumps({"sw": 0, "lvl": 10})]
# Ten toggles: more than the eight views and controls a theme's build once kept.
MANY = {"lumilang": 1, "id": "many", "root": {"type": "col", "width": "fill", "height": "fill", "children": [
    {"type": "row", "children": [{"type": "toggle", "id": f"t{n}", "value": 0} for n in range(row, row + 5)]}
    for row in (0, 5)]}}
LATE = ["--tick", "6000"]   # the frame's clock is absolute: ten taps take 4.7 s of it, and a theme after them waits for it
TOUCHES = {"a scroller's offset after a drag": ["--drag", "100,70,10,8,300"],
           "a toggle turned by a tap": ["--tap", "99,101"],
           "a slider dragged": ["--drag-xy", "20,TRACK,180,TRACK,8,300"],
           "a button held down": ["--touch", "99,143,1"]}
FAILS = []


def fail(msg):
    FAILS.append(msg)
    print(f"FAIL  {msg}")


def render(exe, doc, size, *args, tree=False, env=None):
    """The frame, the last @@THEME report, and the widget boxes when `tree`."""
    r = subprocess.run([str(exe), "--size", size, "--doc", str(doc), "--raw", "/tmp/theme_live",
                        *([] if tree else ["--no-tree"]), *args], capture_output=True, text=True,
                       env={**os.environ, **(env or {})})
    if r.returncode:
        sys.exit(f"render {doc.name} {size} {args}: {r.returncode}\n{r.stderr}")
    tags = [json.loads(ln.split(" ", 1)[1]) for ln in r.stdout.splitlines() if ln.startswith("@@THEME ")]
    boxes = [(w.get("name"), w["x"], w["y"], w["w"], w["h"])
             for w in (json.loads(ln[4:]) for ln in r.stdout.splitlines() if ln.startswith("@@W "))]
    return Path(f"/tmp/theme_live-{size}.rgb").read_bytes(), tags[-1]["report"] if tags else None, boxes


def own_state(doc):
    """`--state` with the document's own state: pages_sonos shows every page with none, and CAP-1 refuses that."""
    state = doc.with_name(doc.name.replace(".lumi.json", ".state.json"))
    return ["--state", state.read_text()] if state.exists() else []


# A literal colour rebuilds the screen on a new theme, and a rebuilt flow starts its dots again (#1974: no 2D or 3D line keeps
# its phase across a rebuild): these documents are compared with their flows held still, their colours all the same.
STILL = {"turntable_house_3d.lumi.json"}
# A rebuilt screen starts its eases again: these are compared once the eases have ended, every pixel all the same.
EASED = {"aquarium.lumi.json"}


def held_still(doc):
    """`doc` with every `motion` removed, written beside the frames; `doc` itself when it is not in STILL."""
    if doc.name not in STILL:
        return doc
    def drop(v):
        return {k: drop(x) for k, x in v.items() if k != "motion"} if isinstance(v, dict) else [drop(x) for x in v] if isinstance(v, list) else v
    still = Path("/tmp") / doc.name
    still.write_text(json.dumps(drop(json.loads(doc.read_text()))))
    return still


def check_live(exe):
    msg = json.dumps(HA_DARK)
    # over_budget/ documents are refused by design; pages/test_pages.mjs holds that refusal
    docs = sorted(d for d in ROOT.glob("lumilang/examples/**/*.lumi.json") if "over_budget" not in d.parts)
    for source in docs:
        doc = held_still(source)
        for size in SIZES:
            shown = own_state(source) + (LATE if source.name in EASED else [])
            live, rep, _ = render(exe, doc, size, *shown, "--again-theme-msg", msg)
            fresh, _, _ = render(exe, doc, size, *shown, "--theme-msg", msg)
            if live != fresh:
                fail(f"{doc.name} {size}: re-themed on the glass is not the theme drawn from the start "
                     f"(rebuilt {rep['rebuilt']})")
    if len(docs) < 20:
        fail(f"only {len(docs)} example documents: the glob no longer finds them")


def check_in_place(exe, tile):
    """What the person has on the screen outlives a theme changed live: the boxes, and each touch drawn as the same
    touch on the theme from the start. UI-61's own claim, ported from 'not built again' (records build again)."""
    plain, _, before = render(exe, tile, SIZES[0], tree=True)
    live, _, after = render(exe, tile, SIZES[0], "--again-theme-msg", json.dumps(HA_DARK), tree=True)
    if before != after or not before:
        fail("a widget or a box moved when the theme changed")
    if live == plain:
        fail("control: the theme changed nothing, so the checks above prove nothing")
    kept = Path("/tmp/theme_live_kept.json")
    kept.write_text(json.dumps(KEPT))
    _, _, boxes = render(exe, kept, SIZES[0], *KEPT_STATE, tree=True)
    track = next(y + height // 2 for name, _, y, _, height in boxes if name == "lvl")
    untouched, _, _ = render(exe, kept, SIZES[0], *KEPT_STATE, "--theme-msg", json.dumps(HA_DARK))
    for what, touch in TOUCHES.items():
        touch = [word.replace("TRACK", str(track)) for word in touch]
        live, _, _ = render(exe, kept, SIZES[0], *KEPT_STATE, *touch, "--again-theme-msg", json.dumps(HA_DARK))
        fresh, _, _ = render(exe, kept, SIZES[0], *KEPT_STATE, "--theme-msg", json.dumps(HA_DARK), *touch)
        if fresh == untouched:
            fail(f"control: {what} drew nothing new, so its check proves nothing")
        elif live != fresh:
            fail(f"{what} is lost when the theme changes live")


def check_many(exe, tile):
    """Ten toggles tapped, then the theme changed live: every one is drawn as tapped."""
    many = Path("/tmp/theme_live_many.json")
    many.write_text(json.dumps(MANY))
    _, _, boxes = render(exe, many, SIZES[0], tree=True)
    taps = ";".join(f"{x + w // 2},{y + h // 2}" for name, x, y, w, h in boxes if name and name[0] == "t")
    if taps.count(";") != 9:
        fail(f"control: ten toggles wanted, found {taps.count(';') + 1}")
    untouched, _, _ = render(exe, many, SIZES[0], *LATE, "--theme-msg", json.dumps(HA_DARK))
    live, _, _ = render(exe, many, SIZES[0], *LATE, "--tap", taps, "--again-theme-msg", json.dumps(HA_DARK))
    fresh, _, _ = render(exe, many, SIZES[0], *LATE, "--theme-msg", json.dumps(HA_DARK), "--tap", taps)
    if fresh == untouched:
        fail("control: ten taps drew nothing new, so the check proves nothing")
    elif live != fresh:
        fail("a toggle of ten tapped is lost when the theme changes live")


def check_split(exe, tile):
    shared = dict(HA_DARK, colors={"light": "#ff9800", "warn": "#ff9800"})
    moved = dict(HA_DARK, colors={"light": "#ffc107", "warn": "#ff9800"})
    live, rep, _ = render(exe, tile, SIZES[0], "--theme-msg", json.dumps(shared),
                          "--again-theme-msg", json.dumps(moved))
    fresh, _, _ = render(exe, tile, SIZES[0], "--theme-msg", json.dumps(moved))
    if not rep["rebuilt"] or live != fresh:
        fail(f"light and warn were one colour and now are two: rebuilt {rep['rebuilt']}, same frame {live == fresh}")


def check_overridden(renderer):
    classes = {"red": {"color": "#ff2020"}, "token": {"color": "accent"}}
    holders = {"text run": {"type": "row", "children": [{"type": "label", "text": "red then token", "class": ["red", "token"]},
                                                        {"type": "label", "text": "plain"}]},
               "shapes text": {"type": "shapes", "width": "fill", "height": 80,
                               "children": [{"type": "label", "text": "red then token", "class": ["red", "token"], "at": [50, 50]}]}}
    for where, holder in holders.items():
        doc = Path("/tmp/theme_live_overridden.json")
        doc.write_text(json.dumps({"lumilang": 1, "id": "overridden", "classes": classes,
                                   "root": {"type": "col", "width": "fill", "height": "fill", "children": [holder]}}))
        live, report, _ = render(renderer, doc, SIZES[0], "--again-theme-msg", json.dumps(HA_DARK))
        fresh, _, _ = render(renderer, doc, SIZES[0], "--theme-msg", json.dumps(HA_DARK))
        if not report["rebuilt"] or live != fresh:
            fail(f"a hex colour a later class overrides on a {where}: rebuilt {report['rebuilt']}, same frame {live == fresh}")


def check_back(exe, tile):
    plain, _, _ = render(exe, tile, SIZES[0])
    back, _, _ = render(exe, tile, SIZES[0], "--theme-msg", json.dumps(HA_DARK), "--again-theme-msg", "null")
    if back != plain:
        fail("a cleared message does not draw the panel's own theme")


def check_report(exe, tile):
    msg = {"mode": "dark", "colors": {"muted": "#444444", "nope": "#123456", "fg": "white", "ok": "#0x1234"},
           "a\\\"b": 1}
    _, rep, _ = render(exe, tile, SIZES[0], "--again-theme-msg", json.dumps(msg))
    contract = json.loads((ROOT / "lumilang-tools/packages/lumilangcheck/theme-contract.json").read_text())
    if rep.get("contract") != {"name": contract["name"], "version": contract["version"]}:
        fail(f"the report does not name the theme contract (FMT-9): {rep.get('contract')}")
    if list(rep["walked"]) != ["muted"] or rep["walked"]["muted"][0] != "#444444":
        fail(f"an unreadable muted is not walked and named: {rep}")
    if rep["refused"] != {"nope": "not a token", "fg": "not #rrggbb", "ok": "not #rrggbb",
                          "a????b": "not seed, mode or colors"}:
        fail(f"refusals: {rep['refused']}")
    _, rep, _ = render(exe, tile, SIZES[0], "--again-theme-msg", json.dumps(dict(HA_DARK, mode="night")))
    if rep.get("ignored") != "night" or rep["walked"] or not rep["theme"].endswith("-night"):
        fail(f"night takes a server's colours: {rep}")


def check_paper(exe, tile):
    """E-paper stays light whatever is stored or served; mono on an LCD keeps its dark."""
    dark = {"LUMILANG_THEME": "hearth-dark"}
    lcd = dict(dark, LUMILANG_THEME_DISPLAY="mono")
    for label, args, env, theme, ignored in (
            ("e-paper, stored dark", ["--color", "epd", "--theme-msg", "null"], dark, "hearth-light-mono", None),
            ("e-paper, server dark", ["--color", "epd", "--theme-msg", '{"mode":"dark"}'], dark,
             "hearth-light-mono", "dark"),
            ("e-paper, server night", ["--color", "epd", "--again-theme-msg", '{"mode":"night"}'], dark,
             "hearth-light-mono", "night"),
            ("mono LCD, stored dark", ["--theme-msg", "null"], lcd, "hearth-dark-mono", None),
            ("mono LCD, server dark", ["--theme-msg", '{"mode":"dark"}'], dict(lcd, LUMILANG_THEME="hearth-light"),
             "hearth-dark-mono", None)):
        frame, rep, _ = render(exe, tile, SIZES[0], *args, env=env)
        paper = Counter(frame[i:i + 3] for i in range(0, len(frame), 3)).most_common(1)[0][0]
        want = b"\xff\xff\xff" if theme.startswith("hearth-light") else b"\0\0\0"
        if rep["theme"] != theme or rep.get("ignored") != ignored or paper != want:
            fail(f"{label}: {rep['theme']}, ignored {rep.get('ignored')}, paper {paper.hex()}; "
                 f"want {theme}, ignored {ignored}, paper {want.hex()}")


LAYERED = {"lumilang": 1, "id": "layered", "root": {"type": "col", "width": "fill", "height": "fill", "children": [
    {"type": "label", "text": "under"}]},
    "layers": [{"id": "note", "anchor": "center", "dismiss": "none", "root": {
        "type": "col", "id": "pane", "padding": 6, "children": [{"type": "label", "text": "Pairing code 1234"}]}}]}


def layered(exe, doc, theme):
    """Each plane's ground, the layer's pane row and the colour drawn inside it; None when the render shows no such rows."""
    r = subprocess.run([str(exe), "--size", SIZES[0], "--doc", str(doc), "--raw", "/tmp/theme_live_layered"], capture_output=True,
                       text=True, env={**os.environ, "LUMILANG_THEME": theme})
    rows = [json.loads(ln[4:]) for ln in r.stdout.splitlines() if ln.startswith("@@W ")]
    plane = {w["layer"]: w["bg"] for w in rows if w.get("depth") == 0}
    pane = next((w for w in rows if w["layer"] == "top" and w["name"].endswith("pane")), None)
    if r.returncode or set(plane) != {"screen", "top"} or not pane:
        return None
    frame = Path(f"/tmp/theme_live_layered-{SIZES[0]}.rgb").read_bytes()
    at = ((pane["y"] + 2) * int(SIZES[0].split("x")[0]) + pane["x"] + 2) * 3
    return plane, pane, "#" + frame[at:at + 3].hex()


def check_ground(exe):
    """The top plane paints nothing: its row and a row in a layer that paints nothing are on the theme's bg, as drawn."""
    doc = Path("/tmp/theme_live_layered.json")
    doc.write_text(json.dumps(LAYERED))
    for theme in ("hearth-dark", "hearth-light"):
        found = layered(exe, doc, theme)
        if not found:
            fail(f"{theme}: no screen and top plane with the layer's pane")
            continue
        plane, pane, drawn = found
        if plane["top"] != plane["screen"] or pane["bg"] != drawn:
            fail(f"{theme}: top plane on {plane['top']}, the screen on {plane['screen']}; the layer's pane on {pane['bg']}, drawn {drawn}")
        if theme == "hearth-dark" and drawn == "#ffffff":
            fail("control: the dark theme draws white under the pane, so LVGL's default white would pass")


def main():
    exe = render_binary(ROOT, "clock-faces", SIZES[0])
    tile = Path("/tmp/theme_live_tile.json")
    tile.write_text(json.dumps(TILE))
    for check in (check_live, check_in_place, check_many, check_split, check_overridden, check_back, check_report, check_paper, check_ground):
        check(exe) if check in (check_live, check_overridden, check_ground) else check(exe, tile)
    print("FAILED" if FAILS else "all passed")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
