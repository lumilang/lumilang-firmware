# Generates samsung_tv.lumi.json. The view is three pages of a 3x3 key grid
# behind one header, plus a pairing page that stands in for the key pages
# while the TV has not admitted this panel, plus the offline page. Written as
# a generator because the grid repeats and hand-editing nine app slots and
# eighteen keys drifts.
#
# Sizes come from lumilang/TOUCH.md: 7 mm floor on the bench (compact), 9 mm
# once there is room, 12 mm on wide screens; gaps are 2 mm (14 px at 167 dpi).
import json

bigger = {"regular": {"h": "9mm"}, "wide": {"h": "12mm"}}


def btn(id, text, verb, s="key", **kw):
    d = {"t": "button", "id": id, "s": s, "text": text, "on": {"tap": {"emit": verb}}}
    d.update(kw)
    return d


def grid_btn(id, text, verb, s="key", **kw):
    return btn(id, text, verb, s=s, w="fill", h="fill", grow=1, min_w="7mm", **kw)


def row(children, **kw):
    r = {"t": "row", "w": "fill", "h": "7mm", "gap": "2mm", "when": dict(bigger),
         "children": children}
    r.update(kw)
    return r


def key_row(keys):
    return row([grid_btn(f"k_{v}", text, f"key.{v}") for v, text in keys])


# Power and Source take a second tap (KEYS.md rule 5); their text is the
# plugin's, so the key can turn into "Off?" while it waits for it.



def app_row(n0, hidden_compact=False):
    r = row([grid_btn(f"app{n}", {"$": f"app{n}"}, f"launch.{n}", s="app",
                      hidden={"$": f"a{n}", "eq": 0}) for n in range(n0, n0 + 3)])
    if hidden_compact:
        # A fourth row does not fit 320x240 above the 7 mm floor; the third
        # app row appears once the screen has room for it.
        r["hidden"] = True
        r["when"] = {"regular": {"h": "9mm", "hidden": False},
                     "wide": {"h": "12mm", "hidden": False}}
    return r


def page(id, flag, rows):
    return {"t": "col", "id": id, "w": "fill", "h": "fill", "gap": "2mm",
            "hidden": {"$": flag, "eq": 0}, "children": rows}


# The status line carries the volume, so the header has no separate level
# label; the page button names where a tap goes. There is no home key: the
# way out of an app is the system's (TOUCH.md rule 18), and a home button
# here was the first thing uicheck failed once that was the rule. The TV's
# own Home key, `tvhome` on the nav page, is a key on the remote, not a way
# out of this app, and stays.
header = row([
    {"t": "label", "id": "status", "s": "status", "grow": 1, "text": {"$": "status"}},
    btn("page", {"$": "next"}, "page", w="12mm", h="fill",
        hidden={"$": "online", "eq": 0},
        when={"regular": {"w": "14mm"}, "wide": {"w": "16mm"}}),
], align="center")

# KEYS: the sound and the channel, then power on the right where a thumb
# does not land on it by accident when it goes for Ch +. The third row is
# what the TV's own remote has around its centre.
keys_page = page("keys", "pk", [
    key_row([("voldown", "Vol -"), ("volup", "Vol +"), ("mute", "Mute")]),
    key_row([("chdown", "Ch -"), ("chup", "Ch +"), ("power", {"$": "pw"})]),
    key_row([("info", "Info"), ("guide", "Guide"), ("source", {"$": "sw"})]),
])

# NAV: a d-pad as a 3x3 with the corners used for what a remote puts next
# to its d-pad. OK in the middle where the eye expects it.
#
# The arrows are LVGL's built-in symbols (FontAwesome chevrons in the
# private-use area, what LV_SYMBOL_UP and friends expand to), not the
# Unicode triangles: the panel's Montserrat fonts carry the symbol range but
# not U+25B2, which rendered as an empty box on the bench.
UP, DOWN, LEFT, RIGHT = "\uf077", "\uf078", "\uf053", "\uf054"
nav_page = page("nav", "pn", [
    key_row([("back", "Back"), ("up", UP), ("tvhome", "Home")]),
    key_row([("left", LEFT), ("ok", "OK"), ("right", RIGHT)]),
    key_row([("exit", "Exit"), ("down", DOWN), ("menu", "Menu")]),
])

apps_page = page("apps", "pa", [app_row(1), app_row(4), app_row(7, hidden_compact=True)])

# PAIR: shown in place of the key pages while the TV has not admitted this
# panel. The button is 9 mm because it is the one thing to do here; it goes
# away while the countdown runs so a second tap cannot restart the prompt.
pair_page = page("pairing", "pp", [
    {"t": "row", "w": "fill", "h": "9mm", "gap": "2mm",
     "when": {"regular": {"h": "10mm"}, "wide": {"h": "10mm"}},
     "children": [
         grid_btn("pair", "Pair with the TV", "pair", s="wake",
                  hidden={"$": "pairing", "eq": 1}),
     ]},
    {"t": "label", "id": "pairwhy", "s": "note", "w": "fill", "text": {"$": "pairwhy"}},
])

offline_page = {"t": "col", "id": "offline", "w": "fill", "h": "fill", "gap": "2mm",
                "hidden": {"$": "online", "eq": 1},
                "children": [
                    {"t": "row", "w": "fill", "h": "9mm", "gap": "2mm",
                     "when": {"regular": {"h": "10mm"}, "wide": {"h": "10mm"}},
                     "children": [
                         grid_btn("wake", "Wake the TV", "wake", s="wake",
                                  hidden={"$": "canwake", "eq": 0}),
                         grid_btn("search", "Search again", "search"),
                     ]},
                    {"t": "label", "id": "why", "s": "note", "w": "fill", "text": {"$": "why"}},
                ]}

doc = {
    "lumilang": 1,
    "id": "samsung_tv",
    "styles": {
        "key":    {"bg": "surface", "color": "fg", "radius": 8, "font": "md"},
        "app":    {"bg": "accent", "color": "bg", "radius": 8, "font": "md"},
        "wake":   {"bg": "accent", "color": "bg", "radius": 8, "font": "lg"},
        "status": {"color": "fg", "font": "md"},
        "note":   {"color": "muted", "font": "sm"},
    },
    "root": {"t": "col", "w": "fill", "h": "fill", "pad": "0.4mm", "gap": "2mm",
             "children": [header, keys_page, nav_page, apps_page, pair_page, offline_page]},
}
open("samsung_tv.lumi.json", "w").write(json.dumps(doc, indent=1, ensure_ascii=False) + "\n")
