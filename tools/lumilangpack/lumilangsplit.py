"""A resolved document split into a head and one entry per screen, each built alone (DESIGN.md section E).

A screen set is a container two or more of whose children are shown by one key: `"hidden": {"expr": "KEY != V"}`,
the way every multi-page example in this tree picks a page. The head is the document with each screen's children
taken out (the screen node keeps its own props, so the layout above it is unchanged) and every component the head
itself uses; a screen entry is the screen's node and the components only it uses; a component two or more screens
use is an entry of its own. `compose()` puts any subset back, which is what the engine builds.
"""
from __future__ import annotations

import json
import re

SCREEN_HIDDEN = re.compile(r"^\s*([A-Za-z_][A-Za-z0-9_.]*)\s*!=\s*(-?\d+|\"[^\"]*\"|'[^']*')\s*$")
MAX_SCREENS = 32


def _screen_key(node) -> tuple[str, str] | None:
    hid = node.get("hidden") if isinstance(node, dict) else None
    if isinstance(hid, dict) and set(hid) == {"expr"} and isinstance(hid["expr"], str):
        m = SCREEN_HIDDEN.match(hid["expr"])
        if m:
            return m[1], m[2]
    return None


def find_screens(root) -> tuple[dict, list[int]] | None:
    """The first container, in preorder, with two or more children shown by the same key, and their indexes."""
    stack = [root]
    while stack:
        node = stack.pop(0)
        if not isinstance(node, dict):
            continue
        kids = node.get("children")
        if isinstance(kids, list):
            keys = [_screen_key(k) for k in kids]
            by: dict[str, list[int]] = {}
            for i, k in enumerate(keys):
                if k and isinstance(kids[i].get("id"), str):
                    by.setdefault(k[0], []).append(i)
            best = max(by.values(), key=len, default=[])
            if len(best) >= 2:
                return node, best[:MAX_SCREENS]
            stack.extend(kids)
    return None


def _types(value, names: set[str]) -> set[str]:
    """Component names `value` instantiates, directly."""
    found: set[str] = set()

    def walk(v):
        if isinstance(v, list):
            for x in v:
                walk(x)
        elif isinstance(v, dict):
            t = v.get("type")
            if isinstance(t, str) and t in names:
                found.add(t)
            for x in v.values():
                walk(x)
    walk(value)
    return found


def _closure(start: set[str], comps: dict) -> set[str]:
    seen, todo = set(), list(start)
    while todo:
        n = todo.pop()
        if n in seen:
            continue
        seen.add(n)
        todo.extend(_types(comps[n], set(comps)) - seen)
    return seen


def _emptied(doc: dict, idx: list[int]) -> dict:
    """A copy of `doc` with the children of its screens `idx` taken out."""
    head = json.loads(json.dumps(doc))
    holder, _ = find_screens(head["root"])
    for i in idx:
        holder["children"][i]["children"] = []
    return head


def _owners(uses: dict[str, set[str]], head_uses: set[str]) -> dict[str, list[str]]:
    """Each component the head does not use, with the screens that use it."""
    owners: dict[str, list[str]] = {}
    for sid, used in uses.items():
        for n in used - head_uses:
            owners.setdefault(n, []).append(sid)
    return owners


def split(doc: dict):
    """(head, screens, shared, needs): head a document, screens {id: {"node", "components"}}, shared {name:
    component} for a component two or more screens use, needs {id: [shared names]}; None without a screen set."""
    found = find_screens(doc.get("root"))
    if not found:
        return None
    holder, idx = found
    screens = {holder["children"][i]["id"]: holder["children"][i] for i in idx}
    if len(screens) != len(idx):
        return None   # two screens with one id: not split
    comps = doc.get("components") or {}
    head = _emptied(doc, idx)
    uses = {sid: _closure(_types(node.get("children", []), set(comps)), comps) for sid, node in screens.items()}
    head_uses = _closure(_types(head["root"], set(comps)), comps)
    shared = {n: comps[n] for n, o in _owners(uses, head_uses).items() if len(o) > 1}
    out = {sid: {"node": dict(node), "components": {n: comps[n] for n in sorted(uses[sid] - head_uses - set(shared))}}
           for sid, node in screens.items()}
    if comps:
        head["components"] = {n: c for n, c in comps.items() if n in head_uses}
        if not head["components"]:
            del head["components"]
    return head, out, shared, {sid: sorted(uses[sid] & set(shared)) for sid in uses}


def compose(head: dict, screens: dict, shared: dict, needs: dict, ids) -> dict:
    """The head with screens `ids` put back, and the components they need: the document the engine builds."""
    doc = json.loads(json.dumps(head))
    holder, idx = find_screens(doc["root"]) or (None, [])
    want = set(ids)
    comps = dict(doc.get("components") or {})
    for i in idx:
        sid = holder["children"][i]["id"]
        if sid in want:
            holder["children"][i] = json.loads(json.dumps(screens[sid]["node"]))
            comps.update(screens[sid]["components"])
            comps.update({n: shared[n] for n in needs[sid]})
    if comps:
        doc["components"] = comps
    return doc


SENTINEL = "\u0000lazy:"


def _mini(v) -> bytes:
    return json.dumps(v, separators=(",", ":"), ensure_ascii=False).encode()


def _members(obj: dict) -> bytes:
    """An object's members as JSON text, without the braces."""
    return _mini(obj)[1:-1]


def fragments(doc: dict) -> dict[str, bytes] | None:
    """The bundle entries of a split document, or None when it has no screen set:

    doc/head                  the head, a whole document: each screen's `children` empty, `components` always present
    doc/index                 {"lazy": 1, "key", "screens": [{"screen", "match", "insert", "uses": [shared names]}],
                              "components_insert", "components_empty"}: `insert` is the byte in doc/head just
                              inside a screen's `[]`, `components_insert` the end of the head's `components` members
                              (a comma first unless `components_empty`). Its keys are none of the schema's, so the
                              engine reads them by name.
    doc/screen/<id>           the screen's children, the text between `[` and `]`
    doc/screen/<id>.components  the components only that screen uses, the text between `{` and `}` (when any)
    doc/component/<name>      a component two or more screens use, as one member `"name":{...}`

    join() puts any subset back as the text the engine parses. @req FMT-15
    """
    parts = split(doc)
    if not parts:
        return None
    head, screens, shared, needs = parts
    holder, idx = find_screens(head["root"])
    order = []
    for i in idx:
        stub = holder["children"][i]
        stub["children"] = [SENTINEL + stub["id"]]
        order.append(stub["id"])
    head.setdefault("components", {})
    head["components"][SENTINEL] = 0
    text = _mini(head)
    index = {"lazy": 1, "screens": []}
    out: dict[str, bytes] = {}
    for sid in order:
        mark = _mini([SENTINEL + sid])
        at = text.index(mark)
        text = text[:at] + b"[]" + text[at + len(mark):]
        key, value = _screen_key(screens[sid]["node"])
        index["key"] = key
        index["screens"].append({"screen": sid, "match": json.loads(value.replace("'", '"')), "insert": at + 1,
                                 "uses": needs[sid]})
        out[f"doc/screen/{sid}"] = _mini(screens[sid]["node"].get("children", []))[1:-1]
        if screens[sid]["components"]:
            out[f"doc/screen/{sid}.components"] = _members(screens[sid]["components"])
    mark = _mini({SENTINEL: 0})[1:-1]
    at = text.index(mark)
    lead = text[at - 1:at] == b","   # the head has components of its own, before the sentinel
    text = text[:at - lead] + text[at + len(mark):]
    index["components_insert"] = at - lead
    index["components_empty"] = not lead
    # every later offset moved by the bytes taken out after it
    cut = len(mark) + lead
    for s in index["screens"]:
        if s["insert"] > at:
            s["insert"] -= cut
    out["doc/head"] = text
    out["doc/index"] = _mini(index)
    for n, c in shared.items():
        out[f"doc/component/{n}"] = _members({n: c})
    return out


def join(frags: dict[str, bytes], ids) -> bytes:
    """doc/head with screens `ids` put back and the components they need: the bytes the engine parses."""
    head, index = frags["doc/head"], json.loads(frags["doc/index"])
    want = set(ids)
    inserts = []   # (offset, bytes), applied from the end
    comps, seen = [], set()
    for s in index["screens"]:
        if s["screen"] not in want:
            continue
        inserts.append((s["insert"], frags[f"doc/screen/{s['screen']}"]))
        own = frags.get(f"doc/screen/{s['screen']}.components")
        if own:
            comps.append(own)
        for n in s["uses"]:
            if n not in seen:
                seen.add(n)
                comps.append(frags[f"doc/component/{n}"])
    if comps:
        text = (b"" if index["components_empty"] else b",") + b",".join(comps)
        inserts.append((index["components_insert"], text))
    out = head
    for at, b in sorted(inserts, key=lambda x: -x[0]):
        out = out[:at] + b + out[at:]
    return out
