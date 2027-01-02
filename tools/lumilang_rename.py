#!/usr/bin/env python3
"""Rewrite LumiLang documents from the old names to names.json's (#905, @lumilang/check).

    python3 tools/lumilang_rename.py FILE...          rewrite in place
    python3 tools/lumilang_rename.py --check FILE...  exit 1 if a file would change
    python3 tools/lumilang_rename.py --stdout FILE    print the rewritten text

Only a JSON LumiLang document is touched: an object with a `lumilang` key or a node
(`t`) at its top, or a list of checker test cases, `{name, doc, expect}`. The
walk follows the schema, because several old keys meant different things in
different places (`radius`, `overflow`, `max`, `ms`). The file's own
formatting is kept; only the changed tokens are replaced, and the result is
checked against a plain rewrite of the parsed document.

A POC 3D scene's `poc_*` words become the format's (`poc_side: "k"` becomes `side: {set: "k"}`).

Value changes: `opa` 0-255 becomes `opacity` 0-100; on a node still written
with `t`, `needle.length` and `ticks.inner`/`outer` halve into radius units
and a scale's `scale_rotation` + `scale_angle` become `from`/`to`. A document
already in the new names comes out unchanged.
"""
import argparse, json, re, sys

COLOUR = {"surface1": "surface-1", "surface2": "surface-2", "surface3": "surface-3",
          "surface": "surface-1", "state_on": "accent", "state_off": "muted",
          "state_unavailable": "outline", "state_heating": "heat",
          "state_cooling": "cool"}
FONT = {"xs": "caption", "sm": "label", "md": "body", "lg": "title", "xl": "title"}
BOX = {"t": "type", "s": "class", "w": "width", "h": "height",
       "min_w": "min-width", "min_h": "min-height", "max_w": "max-width",
       "max_h": "max-height", "pad": "padding", "cols": "columns",
       "snap": "scroll-snap", "lines": "max-lines", "overflow": "text-overflow",
       "gesture": "touch-action"}
PAINT = {"bg": "background-color", "bg_to": "gradient-to",
         "bg_axis": "gradient-direction", "border": "border-color",
         "border_w": "border-width", "radius": "border-radius", "opa": "opacity",
         "arc_bg": "track-color", "arc_w": "arc-width", "arc_from": "from",
         "arc_to": "to", "line_color": "stroke-color", "line_w": "stroke-width",
         "scale_w": "scale-width", "scale_tick_len": "scale-tick-length"}
# The POC 3D scene's words (#1775) as the format's (UI-104).
SCENE = {"poc_camera": "camera", "poc_at": "position", "poc_size": "size", "poc_points": "points",
         "poc_open": "open", "poc_cast": "cast", "poc_on": "on-face", "poc_to": "lead", "poc_side": "side",
         "poc_hit": "hit-items"}
CAMERA = {"poc_pitch": "pitch", "poc_light": "light", "poc_levels": "levels", "poc_ramps": "ramps",
          "poc_shadow": "shadow"}
BOX.update(SCENE)
PROP = dict(PAINT, color="color")      # transition.prop named a paint key
EASE = {"curve": "timing-function", "ms": "duration"}
EACH = {"max": "limit", "margin": "overscan"}
SCALE = {"scale_min": "min", "scale_max": "max"}
# A value's new spelling, by the (new) key it sits under.
VALUE = {"justify": {"between": "space-between"}, "scroll": {"xy": "both"},
         "gradient-direction": {"h": "to-right", "v": "to-bottom"},
         "touch-action": {"exclude": "none"}, "font": FONT,
         "timing-function": {"step": "step-end"},
         "shape": {"ortho": "orthogonal"}, "dismiss": {"tap-outside": "tap-outside"},
         "type": {"poc_box": "cuboid", "poc_prism": "prism", "poc_extrude": "extrusion", "poc_face": "face",
                  "poc_line": "polyline"}}
for key in ("background-color", "gradient-to", "color", "border-color", "arc-color",
           "track-color", "stroke-color", "fill-color", "scale-color"):
    VALUE[key] = COLOUR
BINDS = {"hidden", "disabled", "height", "text", "value", "rotate"}
# Every name an old key may become, for keeping a file's formatting.
RENAMED = {}
for _t in (BOX, PAINT, EACH, SCALE, EASE, CAMERA,
           {"styles": "classes", "scale_rotation": "from", "scale_angle": "to"}):
    for _o, _n in _t.items():
        RENAMED.setdefault(_o, set()).add(_n)


def value(key, v):
    return VALUE.get(key, {}).get(v, v) if isinstance(v, str) else v


def renamed(obj, table):
    """`obj` with keys renamed by `table` and values by the key they end under."""
    return {table.get(k, k): value(table.get(k, k), v) for k, v in obj.items()}


def binding(b):
    """A value that may be a binding: its `ease` changes names."""
    if not isinstance(b, dict) or not isinstance(b.get("ease"), dict):
        return b
    return dict(b, ease=renamed(b["ease"], EASE))


def style_ref(r):
    if isinstance(r, list):
        return [style_ref(x) for x in r]
    if isinstance(r, dict):
        return {k: style_ref(v) if k in ("then", "else") else v for k, v in r.items()}
    return r


def prop(k, v, is_class):
    """One member of a node, `when` patch, class or class patch, renamed."""
    n = BOX.get(k) or (PAINT.get(k) if is_class else None) or k
    if n == "class":
        v = style_ref(v)
    elif k == "opa" and isinstance(v, (int, float)):
        v = round(v * 100 / 255)
    elif n in BINDS:
        v = binding(v)
    elif n == "when" and isinstance(v, dict):
        v = {sc: props(p, is_class) if isinstance(p, dict) else p for sc, p in v.items()}
    return n, value(n, v)


def props(d, is_class):
    out = {}
    for k, v in d.items():
        n, v = prop(k, v, is_class)
        if n in out:
            raise ValueError("two keys become %r" % n)
        out[n] = v
    return out


def half(v):
    if not isinstance(v, (int, float)) or isinstance(v, bool):
        return v
    return v // 2 if isinstance(v, int) and v % 2 == 0 else v / 2


def halved(obj, keys):
    return {k: half(v) if k in keys else binding(v) if k == "value" else v
            for k, v in obj.items()}


def transition(v):
    out = {}
    if "prop" in v:
        out["transition-property"] = PROP.get(v["prop"], v["prop"])
    if "ms" in v:
        out["transition-duration"] = v["ms"]
    return out


def sweep(n):
    """A scale's start + span as `from`/`to`, where the old keys stood."""
    rot, ang = n.get("scale_rotation"), n.get("scale_angle")
    r = 270 if rot is None else rot
    ends = {"from": r, "to": (r + (360 if ang is None else ang)) % 360}
    if rot is not None and ang is not None:
        return {"scale_rotation": {"from": ends["from"]}, "scale_angle": {"to": ends["to"]}}
    return {"scale_rotation": ends, "scale_angle": ends}


MEMBER = {
    "style": lambda v, old: props(v, True),
    "children": lambda v, old: [node(c) for c in v],
    "each": lambda v, old: renamed(v, EACH),
    "motion": lambda v, old: halved(v, ()),
    "trend": lambda value, old: halved(value, ()),
    "poc-trend": lambda value, old: halved(value, ()),   # its old name
    "needle": lambda v, old: halved(v, ("length",) if old else ()),
    "ticks": lambda v, old: halved(v, ("inner", "outer") if old else ()),
    "route": lambda v, old: renamed(v, {}),
    "camera": lambda v, old: renamed(v, CAMERA),
    "binding": lambda v, old: {k: binding(b) for k, b in v.items()},
}


def members(k, v, old):
    """A node member's new form, as {key: value} - usually one pair."""
    if k == "side" and isinstance(v, str):    # the POC's key name, now what the lead writes
        return {"side": {"set": v}}
    if not isinstance(v, (dict, list)):
        return {SCALE.get(k, k): v}
    if k == "transition" and isinstance(v, dict):
        return transition(v)
    return {k: MEMBER[k](v, old) if k in MEMBER else v}


def node(n):
    if not isinstance(n, dict):
        return n
    old = "t" in n                         # value changes only once
    moved = sweep(n)
    out = {}
    for k, v in props(n, False).items():
        out.update(moved[k] if k in moved else members(k, v, old))
    return out


def layer(entry):
    if not isinstance(entry, dict):
        return entry
    return {k: node(v) if k == "root" else binding(value(k, v)) for k, v in entry.items()}


def classes(v):
    if not isinstance(v, dict):
        return v
    return {name: props(c, True) if isinstance(c, dict) else c for name, c in v.items()}


TOP = {"styles": lambda v: ("classes", classes(v)),
       "root": lambda v: ("root", node(v)),
       "layers": lambda v: ("layers", [layer(e) for e in v] if isinstance(v, list) else v)}


def document(d):
    if "t" in d or "type" in d:
        return node(d)
    return dict(TOP[k](v) if k in TOP else (k, v) for k, v in d.items())


def is_document(d):
    return isinstance(d, dict) and ("lumilang" in d or "t" in d or "type" in d)


def is_case_list(d):
    """A checker's test cases: a list of {name, doc, expect}."""
    return isinstance(d, list) and d and all(
        isinstance(c, dict) and is_document(c.get("doc")) for c in d)


def cases(d):
    return [dict(c, doc=document(c["doc"])) for c in d]


# --------------------------------------------- keeping the file's formatting
class Tok:
    def __init__(self, a, b, value, kids=None):
        self.a, self.b, self.value, self.kids = a, b, value, kids


_WS = re.compile(r"\s*")
_SCALAR = re.compile(r'"(?:[^"\\]|\\.)*"|-?[0-9][0-9.eE+-]*|true|false|null')


def parse(text, i=0):
    """A JSON value as a Tok tree: an object's kids are (key Tok, value Tok)."""
    i = _WS.match(text, i).end()
    c = text[i]
    if c not in "{[":
        m = _SCALAR.match(text, i)
        return Tok(i, m.end(), json.loads(m.group()))
    close, kids, j = "}" if c == "{" else "]", [], i + 1
    while True:
        j = _WS.match(text, j).end()
        if text[j] == close:
            return Tok(i, j + 1, None, kids)
        if c == "{":
            key = parse(text, j)
            val = parse(text, _WS.match(text, key.b).end() + 1)      # past ':'
            kids.append((key, val))
        else:
            val = parse(text, j)
            kids.append(val)
        j = _WS.match(text, val.b).end()
        j += text[j] == ","


def dump(v):
    return json.dumps(v, ensure_ascii=False, separators=(", ", ": "))


def names_for(key):
    return {key} | RENAMED.get(key, set())


def edits(tok, new, out):
    """Collect (a, b, text) replacements that turn tok's text into `new`."""
    if tok.kids is None:
        if tok.value != new or type(tok.value) is not type(new):
            out.append((tok.a, tok.b, dump(new)))
    elif tok.kids and isinstance(tok.kids[0], tuple) and isinstance(new, dict):
        object_edits(tok.kids, list(new.items()), out)
    elif isinstance(new, list) and len(new) == len(tok.kids):
        for t, v in zip(tok.kids, new):
            edits(t, v, out)
    elif new or tok.kids:
        out.append((tok.a, tok.b, dump(new)))


def object_edits(pairs, items, out):
    """Old members against new ones: a renamed key is one token, a member that
    became several (or one from several) is rewritten as a run."""
    j = 0
    for n, (key, val) in enumerate(pairs):
        if j < len(items) and items[j][0] in names_for(key.value):
            if items[j][0] != key.value:
                out.append((key.a, key.b, dump(items[j][0])))
            edits(val, items[j][1], out)
            j += 1
            continue
        nxt = names_for(pairs[n + 1][0].value) if n + 1 < len(pairs) else set()
        run = []
        while j < len(items) and items[j][0] not in nxt:
            run.append(items[j])
            j += 1
        out.append((key.a, val.b, ", ".join(dump(k) + ": " + dump(v) for k, v in run)))


def rewrite_text(text):
    """The rewritten text, or None when it is not a LumiLang document."""
    try:
        d = json.loads(text)
    except ValueError:
        return None
    if not (is_case_list(d) or is_document(d)):
        return None
    new = cases(d) if is_case_list(d) else document(d)
    if new == d:
        return text
    ed = []
    edits(parse(text), new, ed)
    out = text
    for a, b, s in sorted(ed, reverse=True):
        out = out[:a] + s + out[b:]
    if json.loads(out) != new:
        raise SystemExit("lumilang_rename: could not keep the formatting; "
                         "report this document")
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("files", nargs="+")
    ap.add_argument("--check", action="store_true",
                    help="change nothing; exit 1 if any file would change")
    ap.add_argument("--stdout", action="store_true",
                    help="print the rewritten text instead of writing it")
    a = ap.parse_args()
    changed = []
    for f in a.files:
        try:
            text = open(f, encoding="utf-8").read()
        except UnicodeDecodeError:
            continue                        # not JSON text, so not a document
        new = rewrite_text(text)
        if a.stdout:
            sys.stdout.write(text if new is None else new)
        if new not in (None, text):
            changed.append(f)
            if not (a.check or a.stdout):
                open(f, "w", encoding="utf-8").write(new)
    verb = "would rewrite " if a.check or a.stdout else "rewrote "
    for f in changed:
        print(verb + f, file=sys.stderr)
    return 1 if a.check and changed else 0


if __name__ == "__main__":
    sys.exit(main())
