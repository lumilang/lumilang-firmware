#!/usr/bin/env python3
"""scalemigrate - rewrite `scale`, `line.ticks` and `line.needle` as the std library's `scale`, `ticks` and `hand`.

    scalemigrate.py write FILE...     rewrite each document in place (a document with none of the three is left alone)
    scalemigrate.py show FILE         print the rewritten document
    scalemigrate.py check FILE...     exit 1 naming each file that still writes one of the three

A node keeps its id (an instance needs one: a node without gets `<kind><n>`), its placement (`width`, `height`, `at`,
`hidden`, `when`, `grow`, `span`, `min-*`, `max-*`) and its class; the closed sets become parameters:

  scale        scale-mode, scale-labels, scale-ticks, scale-major-every, min, max, from, to -> mode, labels, ticks,
               major_every, min, max, from, to; the style's scale-color, scale-width, scale-tick-length -> color, stroke,
               tick_length (a class's, when the class is the document's own and plain); the rest of the style -> style
  line.ticks   ticks.{count, from, to, inner, outer} -> the same names; class, style
  line.needle  needle.{length, from, to} -> the same; needle.value: a `$` reference -> value "{key}", min, max; class, style
  std shadowed_ticks / shadowed_needle instances: their `ticks` / `needle` object flattened the same way

The document gains `"use": {"<alias>": "std@2"}` (its own alias of std if it has one, else `std`). @req UI-31
"""
import copy
import json
import re
import sys
from pathlib import Path

STD = "std@2"
PLACEMENT = {"width", "height", "at", "hidden", "when", "grow", "span", "min-width", "min-height", "max-width", "max-height",
             "id", "_doc"}
SCALE_KEYS = {"scale-mode": "mode", "scale-labels": "labels", "scale-ticks": "ticks", "scale-major-every": "major_every",
              "min": "min", "max": "max", "from": "from", "to": "to"}
SCALE_LOOK = {"scale-color": "color", "scale-width": "stroke", "scale-tick-length": "tick_length"}


def length_param(v):
    """A length as the std components read it in a point: a number is pixels."""
    if isinstance(v, (int, float)):
        return v
    if isinstance(v, str) and re.fullmatch(r"-?\d+(\.\d+)?(mm|px|dp)", v):
        return "{" + v + "}"
    return v


class Migrator:
    def __init__(self, doc):
        self.doc = doc
        self.used = set()
        self.ids = set()
        self.alias = None
        self.changed = 0
        self._collect_ids(doc)
        use = doc.get("use") if isinstance(doc, dict) else None
        if isinstance(use, dict):
            for a, ref in use.items():
                if isinstance(ref, str) and ref.split("@")[0] == "std":
                    self.alias = a

    def _collect_ids(self, n):
        if isinstance(n, dict):
            if isinstance(n.get("id"), str):
                self.ids.add(n["id"])
            for v in n.values():
                self._collect_ids(v)
        elif isinstance(n, list):
            for v in n:
                self._collect_ids(v)

    def fresh_id(self, kind):
        k = 1
        while f"{kind}{k}" in self.ids:
            k += 1
        self.ids.add(f"{kind}{k}")
        return f"{kind}{k}"

    def type_name(self, name, in_lib):
        if in_lib:
            return name
        self.alias = self.alias or "std"
        return f"{self.alias}.{name}"

    def classes(self):
        return self.doc.get("classes", {}) if isinstance(self.doc, dict) else {}

    def class_of(self, node):
        """The document's own classes `node` names plainly, merged in order (a later one wins); None when none."""
        cls = node.get("class")
        names = cls if isinstance(cls, list) else [cls]
        merged = {}
        for n in names:
            if isinstance(n, str) and not n.startswith("{") and isinstance(self.classes().get(n), dict):
                merged.update(self.classes()[n])
        return merged or None

    def look_class(self, colour, bar=False):
        """A class of the document painting a scale's ring or line and ticks `colour`, made once per colour: a dial's
        strokes, a bar's filled rectangles."""
        name = ("scalebar_" if bar else "scale_") + re.sub(r"[^0-9A-Za-z]", "", str(colour)).lower()
        look = {"background-color": colour} if bar else {"stroke-color": colour, "arc-color": colour, "track-color": colour}
        self.doc.setdefault("classes", {})[name] = look
        return name

    def look_if(self, node):
        """A class a condition picks ("{c ? 'a' : 'b'}") that gives the scale a colour: the same pick of look classes."""
        cls = node.get("class")
        for n in (cls if isinstance(cls, list) else [cls]):
            m = re.fullmatch(r"\{(.+) \? '([\w-]*)' : '([\w-]*)'\}", n) if isinstance(n, str) else None
            if not m:
                continue
            a, b = (self.classes().get(x, {}).get("scale-color") if x else None for x in m.group(2, 3))
            if a is None and b is None:
                continue
            a, b = (self.look_class(c, self.bar) if c is not None else "none" for c in (a, b))
            return f"{{{m.group(1)} ? '{a}' : '{b}'}}"
        return None

    def placed(self, node, kind, inst):
        out = {"type": inst}
        out["id"] = node["id"] if "id" in node else self.fresh_id(kind)
        for k in node:
            if k in PLACEMENT and k != "id":
                out[k] = node[k]
        # a class the document owns that sizes the node: its sizes place the instance's root, `when` included
        cls = self.class_of(node) or {}
        for k in ("width", "height", "min-width", "min-height", "max-width", "max-height"):
            if k in cls and k not in out:
                out[k] = cls[k]
        if isinstance(cls.get("when"), dict) and "when" not in out:
            sizes = {c: {k: v for k, v in p.items() if k in PLACEMENT} for c, p in cls["when"].items() if isinstance(p, dict)}
            sizes = {c: p for c, p in sizes.items() if p}
            if sizes:
                out["when"] = sizes
        return out

    def scale(self, node, in_lib):
        mode = node.get("scale-mode", "round-inner")
        round_ = mode in ("round-inner", "round-outer")
        self.bar = not round_
        out = self.placed(node, "scale", self.type_name("scale_dial" if round_ else "scale_vbar" if mode.startswith("vertical") else "scale_hbar", in_lib))
        for k, p in SCALE_KEYS.items():
            if k in node and k != "scale-mode" and (round_ or k not in ("from", "to")):
                v = node[k]
                out[p] = int(v) if isinstance(v, bool) else v
        if round_:
            if mode == "round-outer":
                out["outer"] = 1
        else:
            out["flip"] = int(mode in ("horizontal-top", "vertical-right"))
        style = dict(node.get("style") or {})
        cls = self.class_of(node) or {}
        for k, p in SCALE_LOOK.items():
            v = style.pop(k, cls.get(k))
            if v is not None:
                if p == "color":
                    out["tint"] = v
                else:
                    out[p] = length_param(v)
        pick = self.look_if(node)
        if pick:
            out["look_if"] = pick
        if "class" in node:
            out["class"] = node["class"]
        for k, v in node.items():
            if k not in PLACEMENT and k not in SCALE_KEYS and k not in ("type", "class", "style", "children"):
                style.setdefault(k, v)
        for k, p in SCALE_LOOK.items():
            if k in style:
                v = style.pop(k)
                if p == "color":
                    out["tint"] = v
                else:
                    out[p] = length_param(v)
        label = {k: style.pop(k) for k in ("color", "font") if k in style}   # the numbers' text
        if label:
            out["label_style"] = label
        if style:
            out["style"] = style
        return out

    def ticks(self, node, in_lib, inst=None, obj=None):
        out = self.placed(node, "ticks", inst or self.type_name("ticks", in_lib))
        t = obj if obj is not None else node["ticks"]
        if isinstance(t, dict):
            for k in ("count", "from", "to", "inner", "outer"):
                if k in t:
                    out[k] = t[k]
        return out

    def needle(self, node, in_lib, inst=None, obj=None):
        out = self.placed(node, "hand", inst or self.type_name("hand", in_lib))
        n = obj if obj is not None else node["needle"]
        if isinstance(n, dict):
            for k in ("length", "from", "to"):
                if k in n:
                    out[k] = n[k]
            v = n.get("value")
            if isinstance(v, dict) and "$" in v:
                out["value"] = "{" + v["$"] + "}"
                out["min"], out["max"] = v.get("min", 0), v.get("max", 100)
            elif isinstance(v, (int, float)):
                out["value"] = v
            elif v is not None:
                out["value"] = v
        return out

    def paint(self, node, out, own=()):
        """class and style carried over; a paint key written on the node itself (the old form, which the resolver lifts
        into the style) joins the style."""
        if "class" in node:
            out["class"] = node["class"]
        style = dict(node.get("style") or {})
        for k, v in node.items():
            if k not in PLACEMENT and k not in ("type", "class", "style", "children", *own):
                style.setdefault(k, v)
        if style:
            out["style"] = style
        return out

    def node(self, n, in_lib=False):
        if isinstance(n, list):
            return [self.node(x, in_lib) for x in n]
        if not isinstance(n, dict):
            return n
        t = n.get("type")
        rewritten = None
        if t == "scale" and "scale" in KINDS:
            rewritten = self.scale(n, in_lib)
        elif t == "line" and "needle" in n and "points" not in n and "needle" in KINDS:
            rewritten = self.paint(n, self.needle(n, in_lib), ("needle",))
        elif t == "line" and "ticks" in n and "points" not in n and "ticks" in KINDS:
            rewritten = self.paint(n, self.ticks(n, in_lib), ("ticks",))
        elif isinstance(t, str) and t.endswith("shadowed_ticks") and isinstance(n.get("ticks"), dict) and "ticks" in KINDS:
            rewritten = dict(n)
            rewritten.pop("ticks")
            rewritten.update({k: v for k, v in n["ticks"].items()})
        elif isinstance(t, str) and t.endswith("shadowed_needle") and isinstance(n.get("needle"), dict) and "needle" in KINDS:
            rewritten = {k: v for k, v in n.items() if k != "needle"}
            rewritten.update(self.needle({}, in_lib, inst="x", obj=n["needle"]))
            rewritten["type"], rewritten["id"] = t, n.get("id", rewritten["id"])
        if rewritten is not None:
            self.changed += 1
            if "children" in n and t != "scale":
                rewritten["children"] = self.node(n["children"], in_lib)
            return rewritten
        out = {}
        for k, v in list(n.items()):
            if k in ("children", "root", "layers"):
                out[k] = self.node(v, in_lib)
            elif k == "components" and isinstance(v, dict):
                out[k] = {name: {**c, "root": self.node(c.get("root"), in_lib)} if isinstance(c, dict) else c
                          for name, c in v.items()}
            else:
                out[k] = v
        return out

    def run(self, in_lib=False):
        new = self.node(self.doc, in_lib)
        if isinstance(new, dict) and self.doc.get("classes"):
            new["classes"] = self.doc["classes"]
        force = __import__("os").environ.get("SCALEMIGRATE_FORCE_USE")
        if (self.changed or force) and not in_lib and isinstance(new, dict):
            use = dict(new.get("use") or {})
            use.setdefault(self.alias or "std", STD)
            ordered = {}
            for k, v in new.items():
                if k == "root" and "use" not in ordered:
                    ordered["use"] = use
                if k != "use":
                    ordered[k] = v
            ordered.setdefault("use", use)
            new = ordered
        return new


KINDS = set(__import__("os").environ.get("SCALEMIGRATE_KINDS", "scale,ticks,needle").split(","))


def migrate(doc, in_lib=False):
    m = Migrator(copy.deepcopy(doc))
    return m.run(in_lib), m.changed


def main(argv):
    cmd, files = argv[0], argv[1:]
    bad = 0
    for f in files:
        p = Path(f)
        doc = json.loads(p.read_text())
        new, n = migrate(doc, in_lib="lumilang" not in doc)
        if cmd == "show":
            print(json.dumps(new, indent=2))
        elif cmd == "write" and n:
            p.write_text(json.dumps(new, indent=2, ensure_ascii=False) + "\n")
            print(f"{f}: {n}")
        elif cmd == "check" and n:
            print(f"{f}: {n} node(s) still written as scale, line.ticks or line.needle")
            bad = 1
    return bad


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
