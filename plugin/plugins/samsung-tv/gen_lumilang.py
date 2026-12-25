# Generates the Samsung remote's LumiLang documents: one per *state*, with the
# keys as one wrapped flow that fills whatever glass it lands on.
#
# What this replaces, and why (issue #46)
# ---------------------------------------
# The view used to be five pages in one document - three 3x3 key pages behind
# a header button that cycled them, a pairing page that stood in for the key
# pages, and the offline page. Two things were wrong with that and they have
# different fixes.
#
# *Four pages resident to show one.* Every page was built on every render, so
# one page was visible and four were paying rent: 83 widgets against a ceiling
# of 76, and the remote could not be opened at all. view() is a function the
# runtime calls on every render (plug.h; main.c's render() asks for it on every
# open and every refresh), so the document handed over can be the one for the
# state the plugin is in. `pairing` and `offline` are states - a panel the TV
# has not admitted has no keys to press, and one that cannot reach the TV
# should not be showing keys at all - so they are their own documents, and
# samsung_tv.c's which_page() chooses between them.
#
# *A layout decision baked into content.* "Three pages of a 3x3 grid" is not a
# fact about a Samsung remote; it is one panel's width written down twenty-six
# times. It is wrong on a 480x320 board and wrong again on a seven-inch one.
# What the document actually knows is that there are twenty-seven keys, that
# they are all the same kind of thing, and how big a finger is. So the keys are
# one `wrap`ping row of key-sized buttons: the container puts as many on a line
# as the glass allows and starts another when it runs out, and there is no 3,
# no nine-per-page and no per-geometry special case anywhere in this file.
# Sizes are in millimetres (lumilang/TOUCH.md: 7 mm floor on the bench, 9 mm once
# there is room, 12 mm on wide screens), which is the only geometry-independent
# way to say how big a key is.
#
# That is also what keeps a paged variant possible rather than precluding it.
# On e-paper every scroll is a full refresh and a scroll view is close to
# unusable, so this collection will want to render *paged* on that display
# class - chosen by the renderer, the way `nav` already refuses `buttons` on a
# round panel and falls back to `edge`. Nothing here stands in the way: the
# keys are a flat list of equal items with no scroll-specific structure, no
# page chrome and no count to unpick. That decision lives in #41 and #52.
#
# Why it does not snap
# --------------------
# `"snap": "child"` settles a scrolling view on a child's leading edge, and it
# is the right thing for a list of rows the document declared - a half-shown
# row is a sliver whose middle belongs to its neighbour, and on a remote that
# turns the television off. But snap's unit is a *child*, and once `wrap`
# decides how many children share a line, one child is no longer one line:
# LVGL would settle on a button boundary, which in a wrapped flow is a
# horizontal position rather than the line boundary a person sees, and
# SCROLL_ONE would limit a stroke to one button rather than one line. Snapping
# made sense when this file declared the rows. It stopped meaning anything the
# moment the glass started deciding them, so it is off, and the affordance
# rests on the scrollbar lumilang.c gives every scrolling node (1.5 mm, AUTO, its
# lane reserved) plus the line that straddles the fold. uicheck's TOUCH-20
# checks for exactly that pair, at every geometry.
#
# What it costs, against two ceilings
# -----------------------------------
# 58 widgets for the key flow, from 83. The stated ceiling is 76 (a 64 KB pool
# at lumilang.c's 800 bytes a node). But `lumilang_load()` builds the replacement
# screen before deleting the original (issue #47), so a screen needs twice its
# size to replace itself and the largest document that can be *used* is about
# half the pool - measured on this tree at 45 widgets on a bare 480x320 panel
# and 41 with the system bar. Twenty-seven keys carrying text cost 54 widgets
# before any container, so no arrangement of this remote gets under that today.
# It is not trimmed to pretend otherwise: keys removed to squeeze under a
# ceiling that #47 is about to move would be the wrong thing to leave behind.
import json
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import read  # noqa: E402

# How big a key is, and the only sizes in this file: a width at which the
# label fits and a height off TOUCH.md's ladder. Not a column count - how many
# go on a line is the container's answer and it is different on every panel.
#
# No `grow`. It was here first and it was wrong: in a wrapping flow LVGL lets
# grow override the declared width, and every key came out 56 px on a 480-wide
# panel however many millimetres this file asked for - which is how the app
# labels ended up wider than the buttons holding them (TOUCH-16, four of them
# at every geometry). Without it a key is the size it says it is and `wrap`
# decides how many fit, which is the whole point.
#
# App keys are wider than TV keys because their labels are words somebody
# else chose - "ARD Mediathek" is 118 px - where a TV key is "Vol +" or a
# chevron. Mixed widths in one flow is exactly what wrap is for; it is not a
# grid getting a special case.
# `min-height` as well as `min-width`, and it is not belt-and-braces. A wrapped flow
# inside a container shorter than its content lets LVGL's flex shrink the
# children to fit, and on the pairing page at 320x240 - a 9 mm button and a
# sentence above the apps - that took every app key to 38 px, which is 6.4 mm
# and under TOUCH.md's 7 mm floor (TOUCH-1, five of them). The floor has to be
# a floor: the content is allowed to be taller than the glass, because the
# glass scrolls, and a key is not allowed to be smaller than a finger.
def sizes(compact, regular, wide):
    return {"width": compact, "height": "7mm", "min-width": "7mm", "min-height": "7mm",
            "when": {"regular": {"width": regular, "height": "9mm", "min-height": "9mm"},
                     "wide":    {"width": wide,    "height": "12mm", "min-height": "12mm"}}}


TV_KEY_SIZE = sizes("14mm", "16mm", "18mm")
APP_KEY_SIZE = sizes("24mm", "26mm", "30mm")


def key(id, text, verb, s="key", size=None, **kw):
    """A button. `size` is for a key whose shape its class does NOT carry.

    The twenty-seven keys take their shape from `key`/`app` (see STYLES), so
    they pass no `size` and write no shape at all - which is the whole of the
    document saving. `size` stays for the three `wake` buttons, which are one
    of a kind each and have nothing to share a class with: rule 5 does not
    hoist a bundle that appears once.
    """
    d = {"type": "button", "id": id, "class": s, "text": text, "on": {"tap": {"emit": verb}}}
    for k, v in (size or {}).items():
        d[k] = dict(v) if isinstance(v, dict) else v
    d.update(kw)
    return d


# The touch floor, for a button sized by hand rather than by its class
# (TOUCH.md rule 1: 7 mm is the smallest a finger may be asked to hit). It was
# previously inherited from TV_KEY_SIZE by every caller that only wanted the
# floor, which read as if those buttons were TV-key-sized and they never were.
TOUCH_FLOOR = {"min-width": "7mm", "min-height": "7mm"}


def flow(id, children):
    """The keys, as many to a line as fit. The one node that moves.

    It needs an `id` (SPEC.md: that is how the scroll position survives a
    re-render, and this plugin republishes on every poll) and `h: fill` so the
    fold is the bottom of the screen rather than the bottom of the content.
    Whether it scrolls at all is a question about the glass: at 800x480 every
    key is on it and the scrollbar never appears.
    """
    return {"type": "row", "id": id, "width": "fill", "height": "fill", "wrap": True,
            "gap": "2mm", "scroll": "y", "align": "start", "children": children}


# The status line is the readout: what the TV is called, whether it is on, the
# volume, and what the last key did. It is in the header rather than in the
# flow because the header does not move - TOUCH.md rule 20 keeps what has to be
# read out of the scrolling node - and a readout that scrolls away is one
# nobody checks.
#
# There is no page button any more: there are no pages. There is no home key
# either, and never was - the way out of an app is the system's (rule 18), and
# a home button here was the first thing uicheck failed once that was the rule.
# The TV's own Home key, `tvhome`, is a key on the remote and not a way out of
# this app; it stays.
def header():
    return {"type": "row", "width": "fill", "height": "7mm", "gap": "2mm", "align": "center",
            "when": {"regular": {"height": "9mm"}, "wide": {"height": "12mm"}},
            "children": [{"type": "label", "id": "status", "class": "status", "grow": 1,
                          "text": read("status")}]}


# The keys, in the order a hand reaches for them: sound and channel first,
# because that is what a remote is picked up for; then the two that take a
# second tap; then what sits around a d-pad, then the d-pad itself. Reading
# order is all the ordering a wrapped flow has, so keys that belong together
# are adjacent and stay adjacent however the lines fall.
#
# `tvexit` rather than `exit`, for the reason `tvhome` is not `home`: uicheck
# reads any dotted part of a verb against {home, exit, quit} and fails an app
# that draws its own way out (TOUCH-18, rule 18), and `key.exit` matched. It is
# the television's Exit key going out as KEY_EXIT, not a way out of this app -
# the way out is the system's bar - so the key follows the precedent the Home
# key set and the wire name is untouched.
#
# The arrows are LVGL's built-in symbols (FontAwesome chevrons in the
# private-use area, what LV_SYMBOL_UP and friends expand to), not the Unicode
# triangles: the panel's Montserrat fonts carry the symbol range but not
# U+25B2, which rendered as an empty box on the bench.
UP, DOWN, LEFT, RIGHT = "", "", "", ""

# Power and Source take a second tap (KEYS.md rule 5); their text is the
# plugin's, so the key can turn into "Off?" while it waits for it.
TV_KEYS = [
    ("voldown", "Vol -"), ("volup", "Vol +"), ("mute", "Mute"),
    ("chdown", "Ch -"), ("chup", "Ch +"),
    ("power", read("pw")), ("source", read("sw")),
    ("info", "Info"), ("guide", "Guide"), ("menu", "Menu"),
    ("up", UP), ("left", LEFT), ("ok", "OK"), ("right", RIGHT), ("down", DOWN),
    ("back", "Back"), ("tvexit", "Exit"), ("tvhome", "Home"),
]

# Nine app slots. A slot with nothing in it is hidden, and in a wrapped flow a
# hidden child takes no line - so a TV with three apps installed shows three
# keys and no gaps, where the old fixed grid left two empty rows.
APPS = [key(f"app{n}", read(f"app{n}"), f"launch.{n}", s="app",
            hidden=read(f"a{n}", eq=0))
        for n in range(1, 10)]

TV_BUTTONS = [key(f"k_{v}", text, f"key.{v}") for v, text in TV_KEYS]

# A class carries shape as well as paint (UI-19), so a key's size is written
# once here rather than on each of the twenty-seven keys. SPEC.md section 13's
# rule 5 is the authoring rule and needs no outside study: the saving is the
# *document arena* - the parsed document held on the ESP heap for as long as
# the screen is up - and it is **zero** in the LVGL pool, because a class is
# expanded onto each node at build time and no shared `lv_style_t` exists.
#
# The shape goes INTO `key` and `app` rather than into `key_box`/`app_box`
# beside them, and that is rule 5's other half rather than a preference: a
# class costs the style *read* path by entries, not by properties (+6.8% for
# one more name in `class`, +1.3% for one more property in a class already there),
# so one fat class beats two thin ones. Every button here names exactly one
# class, which is what the flat document did too - so this buys the document
# saving without paying anything back on the read.
STYLES = {
    "key":    {"background-color": "surface-1", "color": "fg", "border-radius": 8, "font": "body",
               **TV_KEY_SIZE},
    # `on-accent`, not `background-color`. The theme carries a token for text on accent and
    # this named the ground colour instead: #181008 on #ffa66b is APCA Lc 66.6,
    # under the 75 the body role needs, on every app key at every geometry
    # (UI-11). It has always been wrong and nothing caught it, because grading
    # a laid-out app key needed `--doc` plus a state and nobody had run one.
    "app":    {"background-color": "accent", "color": "on-accent", "border-radius": 8, "font": "body",
               **APP_KEY_SIZE},
    "wake":   {"background-color": "accent", "color": "on-accent", "border-radius": 8, "font": "title"},
    "status": {"color": "fg", "font": "body"},
    "note":   {"color": "muted", "font": "label"},
}


def referenced(node, out):
    """Every class name reachable from this node, `class` being a name or a list."""
    s = node.get("class")
    if isinstance(s, str):
        out.add(s)
    elif isinstance(s, list):
        out.update(s)
    for k in node.get("children", []):
        referenced(k, out)
    return out


def doc(name, body):
    # Only the classes this document actually names. `classes` used to be all
    # five on all three documents, which cost nothing worth counting while a
    # class was four paint properties - and would now, since `key` and `app`
    # carry shape too, make `offline` (which references neither) pay about
    # thirty values for two declarations nothing reads. A declaration is
    # document arena like any other value; rule 1's ~8 bytes of internal DRAM
    # per document byte applies to it exactly as it does to a node.
    root = {"type": "col", "width": "fill", "height": "fill", "padding": "0.4mm", "gap": "2mm",
            "children": [header()] + body}
    used = referenced(root, set())
    return {
        "lumilang": 1,
        "id": f"samsung_tv_{name}",
        "classes": {k: v for k, v in STYLES.items() if k in used},
        "root": root,
    }


# KEYS: the TV is on and has admitted this panel. Everything a remote does.
keys_doc = doc("keys", [flow("keys", TV_BUTTONS + APPS)])

# PAIRING: the TV is on but has not admitted this panel. The button is 9 mm
# because it is the one thing to do here; it goes away while the countdown runs
# so a second tap cannot restart the prompt.
#
# The apps are here too, and that is not an oversight. Launching an app goes
# over plain HTTP on 8001 and needs no pairing at all - the panel can do it
# before the TV has ever said yes - so a pairing screen that hid the apps would
# take away something that works in order to ask for permission it does not
# need for it.
#
# One scroller holding all of it, rather than the prompt pinned above a second
# one. Pinning read better and measured worse: at 320x240 the header, a 9 mm
# button and a sentence left the app flow 38 px of window to show 42 px keys,
# so every app key straddled the fold and came back under the touch floor
# (TOUCH-1, five of them). A scrolling container shorter than one of its own
# children is not a view, and the fix is not to make the keys smaller. The
# button is the first thing in the flow, so it is what is on the glass when
# this page opens; `status` in the pinned header carries the countdown while
# the TV is asking.
pairing_doc = doc("pairing", [
    flow("apps", [
        key("pair", "Pair with the TV", "pair", s="wake", size=TOUCH_FLOOR,
            width="fill", height="9mm", **{"min-height": "9mm"}, when={"regular": {"height": "10mm", "min-height": "10mm"},
                               "wide": {"height": "10mm", "min-height": "10mm"}},
            hidden=read("pairing", eq=1)),
        {"type": "label", "id": "pairwhy", "class": "note", "width": "fill",
         "text": read("pairwhy")},
    ] + APPS),
])

# OFFLINE: the TV is not answering. No keys and no apps - both need the set to
# be reachable - so there is nothing to scroll and this document does not
# scroll. Two things to try and a sentence saying which one applies.
offline_doc = doc("offline", [
    {"type": "col", "id": "offline", "width": "fill", "height": "fill", "gap": "2mm", "children": [
        {"type": "row", "width": "fill", "height": "9mm", "gap": "2mm",
         "when": {"regular": {"height": "10mm"}, "wide": {"height": "10mm"}},
         "children": [
             key("wake", "Wake the TV", "wake", s="wake", size=TOUCH_FLOOR,
                 width="fill", grow=1, height="fill", when={"regular": {}, "wide": {}},
                 hidden=read("canwake", eq=0)),
             key("search", "Search again", "search", s="wake", size=TOUCH_FLOOR,
                 width="fill", grow=1, height="fill", when={"regular": {}, "wide": {}}),
         ]},
        {"type": "label", "id": "why", "class": "note", "width": "fill", "text": read("why")},
    ]},
])

# The file names are the asm symbols samsung_tv.c reaches for: IDF's
# EMBED_TXTFILES and the host harness's .incbin stub both derive
# `_binary_samsung_tv_<name>_lumi_json_start` from them, so renaming one here
# renames it there and in CMakeLists.txt.
PAGES = [("keys", keys_doc), ("pairing", pairing_doc), ("offline", offline_doc)]


def widgets(node):
    """What the pool pays, counted the way lumilang.c's count_nodes() counts it:
    a `button` or `arc` carrying `text` is two widgets, because build() centres
    a label inside it and the pool pays for both."""
    n = 2 if node.get("type") in ("button", "arc") and "text" in node else 1
    for k in node.get("children", []):
        n += widgets(k)
    return n


def nodes(node):
    return 1 + sum(nodes(k) for k in node.get("children", []))


for name, d in PAGES:
    path = f"samsung_tv_{name}.lumi.json"
    open(path, "w").write(json.dumps(d, indent=1, ensure_ascii=False) + "\n")
    print(f"{path}: {nodes(d['root'])} nodes, {widgets(d['root'])} widgets")
