#!/usr/bin/env python3
"""kindkeys - which keys each node kind reads, measured on the renderer itself. @req FMT-24 @req FMT-32

    python3 tools/kindkeys.py run [--kind K] [--key K]   probe and print every disagreement
    python3 tools/kindkeys.py write                      write the measured table into kind-keys.json
    python3 tools/kindkeys.py check                      the table, the checker and the renderer agree
    python3 tools/kindkeys.py selftest                   each gate fails on its mutant
    python3 tools/kindkeys.py show --kind K --key K      every probe document's drawing and verdict

THE TABLE. `lumilang-tools/packages/lumilangcheck/kind-keys.json` says, for each node kind and each place a key can sit
(`node`: on the node, `class`: in a class it names or its `style`, `when`: in a size-class patch), which keys the
renderer reads there. lumilangcheck refuses every other key in that place (rule `kind-key`), so the table is the one
statement of "which kind reads which key" that the checker and the engine's ignored-key report share.

HOW IT IS MEASURED. Every kind is drawn by render_harness-trace (`lumilang/render_harness/build.py --trace`) twice per
key: once plain and once with the key added in that place. The key is READ there when the drawing changes, the pixels
or the laid-out tree (`--dump`'s ids, boxes, flags, verbs, notes), or what a finger does: a press on a grid over the
screen, a drag and a hold, each hashed as what took the press, what claims it, what the document reported and the tree
left after (a key read only at touch time, `hit`, `zone`, `drag`, `touch-action`). A key lumiv_get() fetched without changing anything,
or one that changed nothing at all, is inert there. A key that never draws (`id`, `note`, the carriers `class`,
`style`, `when`, `children`, `type`) is not probed: STRUCTURAL says why, once.

WHAT `check` HOLDS. (1) the committed `reads` equal what the renderer does today; (2) every key lumilangcheck accepts in
a place is read there or listed under `inert` with its reason; (3) every key read in a place lumilangcheck refuses is
listed under `refused` with its reason; (4) every `inert` and `refused` entry is still true. A probe lumilangcheck refuses
for another reason than its key is a probe to fix, and fails the check too.
(5) the disagreements number no more than RATCHET, the named debt of cells nobody has fixed yet: it only falls.
Exit 0 at most RATCHET disagreements, 1 more than RATCHET, 2 the renderer or lumilangcheck could not run.
"""
import argparse
import concurrent.futures
import copy
import fnmatch
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PACKAGE = ROOT / "lumilang-tools" / "packages" / "lumilangcheck"
SCHEMA = PACKAGE / "lumilang.schema.json"
TABLE = PACKAGE / "kind-keys.json"
IDS = ROOT / "lumilang" / "engine" / "generated" / "lumilang_ids.h"
RENDERER = ROOT / "lumilang" / "render_harness" / "build" / "render_harness-trace"
VERDICTS = ROOT / "tools" / "kindkeys.mjs"
SIZE, DPI = "320x240", 150
PLACES = ("node", "class", "when")
RULE = "kind-key:"   # lumilangcheck's rule that refuses a key outside this table
RATCHET = 31   # named debt: a raise hides a new disagreement, so only lower it as cells are fixed

# Keys that are not drawn, so no drawing can say whether they are read; each is held by its own rule instead.
STRUCTURAL = {
    "type": "the discriminator itself",
    "id": "names the node for state, events and routes; no pixel",
    "note": "a checker exemption (TOUCH.md rule 17), never drawn",
    "class": "carries classes, probed key by key in `class`",
    "style": "carries an inline class, probed key by key in `class`",
    "when": "carries size-class patches, probed key by key in `when`",
    "children": "carries the children every kind's probe already has or lacks",
    "camera": "a 3D scene, held by test_scene3d.mjs",
}

FILL = {"type": "box", "width": 16, "height": 16, "class": "fill"}
TEXT = {"type": "label", "text": "Ab"}
LONG_TEXT = "Hello wide world of text"
SIBLINGS = [dict(FILL, id="a"), dict(FILL, id="b")]
BASE_CLASSES = {"fill": {"background-color": "accent"}, "poly": {"fill-color": "accent"},
                "stroke": {"stroke-color": "fg", "stroke-width": 2}}


POLYGON_NODE = {"type": "polygon", "width": 40, "height": 40, "points": [[0, 0], [100, 0], [0, 100]], "class": "poly"}
ROUTE = {"type": "line", "class": "stroke", "route": {"from": "p1", "to": "p2"}}
# The state every probe is drawn with: what a binding, an `each` and a field read.
STATE = {"v": 30, "level": 2, "xs": [10, 60], "items": [{"name": "one"}, {"name": "two"}]}


def container(kind):
    """Two filled boxes, a text, a filled polygon and two connectors between the boxes, placed apart in a box."""
    apart = kind == "box"
    ends = [dict(FILL, id=f"p{number}", **({"at": at} if apart else {})) for number, at in ((1, [15, 20]), (2, [85, 80]))]
    return {"type": kind, "id": "probe", "width": 120, "height": 90,
            "children": [dict(ROUTE, id="r1"), dict(ROUTE, id="r2"), *ends, TEXT, POLYGON_NODE]}


# A kind's probe node, without the key under test: rich enough that a key it reads has something to change.
KINDS = {
    "box": container("box"), "row": container("row"), "col": container("col"),
    "button": container("button"),
    "spacer": {"type": "spacer", "id": "probe"},
    "label": {"type": "label", "id": "probe", "text": LONG_TEXT, "width": 70},
    "arc": {"type": "arc", "id": "probe", "width": 90, "height": 90, "value": 40, "children": [TEXT]},
    "bar": {"type": "bar", "id": "probe", "width": 100, "height": 16, "value": 40},
    "slider": {"type": "slider", "id": "probe", "width": 100, "height": 16, "value": 40},
    "toggle": {"type": "toggle", "id": "probe", "value": 0},
    "scale": {"type": "scale", "id": "probe", "width": 100, "height": 100},
    "line": {"type": "line", "id": "probe", "width": 80, "height": 80, "points": [[0, 0], [100, 100]], "class": ["stroke"]},
    "polygon": {"type": "polygon", "id": "probe", "width": 80, "height": 80,
                "points": [[0, 0], [100, 0], [50, 100]], "class": ["poly"]},
    "image": {"type": "image", "id": "probe", "src": "mdi:power", "alt": "power", "width": 48, "height": 48},
    "input": {"type": "input", "id": "probe", "width": 150, "value": "abcdef", "on": {"submit": {"emit": "probe.submit"}}},
    "repeat": {"type": "repeat", "count": 2, "children": [{"type": "label", "text": "{x}"}]},
    "shapes": {"type": "shapes", "id": "probe", "width": 120, "height": 90,
               "children": [{"type": "box", "class": "fill", "width": 30, "height": 30,
                             "at": {"x": "{30 + level * 5}", "y": 30}},
                            {"type": "label", "text": "Ab", "at": [70, 70]}]},
    # A shape is drawn by its group (lumilang_shapes.inc), a reading of its own.
    "shapes/box": {"type": "box", "class": ["fill"], "width": 30, "height": 30},
    "shapes/label": {"type": "label", "text": "Ab"},
    "shapes/polygon": {"type": "polygon", "points": [[10, 10], [90, 10], [50, 90]], "class": ["poly"]},
    "shapes/line": {"type": "line", "points": [[10, 10], [90, 90]], "class": ["stroke"]},
    # two contours wound the same way: non-zero fills the inner one, even-odd leaves it a hole
    "shapes/path": {"type": "path", "d": "M10 10 L90 10 L90 90 L10 90 Z M30 30 L70 30 L70 70 L30 70 Z", "class": ["poly"]},
    "shapes/repeat": {"type": "repeat", "count": 2, "children": [{"type": "box", "class": "fill", "width": 20, "height": 20,
                                                                  "at": {"x": "{20 + i * 30 + level}", "y": 50}}]},
}

# Keys lumilangcheck accepts that the firmware does not read yet: the pull request that makes it read, and the day it was
# listed. It only shrinks: `check` fails on an entry the renderer draws, or that no cell waits on, until it goes.
# test_lumilang.py reads it too.
PENDING = {}
PENDING_CELLS = {}   # the same, for one cell: a `kind.place.key` pattern (fnmatch) of a key the renderer draws elsewhere

# Values a key is probed with, each differing from its default; the first one the checker accepts is enough.
PROBES = {
    "align": ["center", "end"], "justify": ["center", "end", "space-between"], "wrap": [True], "gap": [12],
    "padding": [10], "columns": [2], "span": [2], "scroll": ["y", "x"], "scroll-snap": ["child"], "overscroll": ["bounce"], "refreshing": [True],
    "width": [60, "fill"], "height": [40, "fill"], "min-width": [200, 290], "min-height": [150],
    "shadow-x": [6], "shadow-y": [6], "shadow-blur": [4], "shadow-spread": [4], "shadow-color": ["accent"], "shadow-opacity": [90],
    "max-width": [30], "max-height": [8], "grow": [1],
    "margin": [10], "margin-top": [10], "margin-right": [10], "margin-bottom": [10], "margin-left": [10], "hidden": [True], "disabled": [True], "checked": [True],
    "at": [[20, 30]], "text": ["Go"], "reserve": ["MMMMMMMMMM"], "max-lines": [3],
    "text-overflow": ["wrap", "clip"], "text-align": ["center", "end"],
    "value": [70, "xyz"], "min": [50], "max": [60], "from": [90], "to": [180],
    "scale-ticks": [5], "scale-labels": [True, False], "scale-major-every": [3],
    "scale-mode": ["horizontal-top", "round-outer"],
    "points": [[[0, 100], [100, 0], [50, 50]]], "rotate": [45], "anchor": [[0, 0]], "overflow": [12],
    "d": ["M10 10 L90 90 L10 90 Z"], "view": [[0, 0, 50, 50]], "fill-rule": ["even-odd"],
    "needle": [{"value": 40, "length": 40}], "ticks": [{"count": 6, "inner": 30, "outer": 45}],
    "poc-trend": [{"value": {"$": "v"}}], "route": [{"from": "a", "to": "b"}],
    "src": ["mdi:plus"], "fit": ["cover", "fill", "none"], "alt": ["plus"], "tint": ["danger"], "radius": [12],
    "kind": ["password", "number", "pin"], "decimals": [2], "max-length": [3], "min-length": [3],
    "options": [["one", "two"]], "pattern": ["digits"], "placeholder": ["Type here"],
    "count": [3], "as": ["k"], "binding": [{"x": {"$": "xs"}}, {"level": "{8}"}, {"level": {"$": "xs"}}], "cache": [True],   # write-back: binding
    "motion": [{"kind": "flow"}, {"kind": "reveal"}],
    "on": [{"tap": {"emit": "probe.tap"}}, {"hold": {"emit": "probe.hold"}}],
    "hit": [{"shape": "circle", "at": [50, 50], "radius": 20}], "hit-items": ["item"],
    "zone": [{"pad": "5mm"}], "touch-action": ["none"],
    "drag": [{"x": {"set": "a", "min": 0, "max": 10}}], "each": [{"$": "items"}],   # write-back: each
    "bind": [{"$": "level", "min": 0, "max": 10}],
    "while": [[{"state": "{1 == 1}", "opacity": 40}]],
    "transition-property": ["opacity"], "transition-duration": [300],
    "background-color": ["danger"], "color": ["danger"], "border-color": ["danger"], "border-width": [3],
    "border-radius": [12, 2], "opacity": [40], "background-opacity": [40], "font": ["display", "caption"],
    "clip": [True], "arc-color": ["danger"], "arc-knob": [False], "arc-mode": ["reverse"], "arc-width": [4, 20],
    "track-color": ["danger"], "stroke-color": ["danger"], "stroke-width": [6], "fill-color": ["danger"],
    "fill-pattern": ["lines", "dots"], "fill-alpha": [40], "fill-angle": [90], "fill-blur": [40],
    "fill-count": [5], "fill-dither": [False], "fill-glow": [60], "fill-glow-at": [88], "fill-grain": [15], "fill-jitter": [60],
    "fill-level": [70], "fill-pitch": [14], "fill-seed": [7],
    "gradient-to": ["danger"], "gradient-direction": ["to-bottom"], "gradient-shape": ["radial", "conic"],
    "gradient-via": ["warn"], "gradient-via-at": [20],
    "scale-color": ["danger"], "scale-width": [6], "scale-tick-length": [12], "route-gap": [12],
}

# Keys that change nothing alone: each is probed beside these, written in the plain drawing too.
COMPANIONS = {
    **{key: [{"shadow-x": 6}] for key in ("shadow-blur", "shadow-spread", "shadow-color", "shadow-opacity")},   # a shadow under its node shows nothing
    "scroll-snap": [{"scroll": "y"}], "overscroll": [{"scroll": "y"}], "refreshing": [{"scroll": "y", "node.on": {"pull": {"emit": "probe.pull"}}}], "wrap": [{"gap": 50}], "transition-duration": [{"transition-property": "opacity"}],
    "background-opacity": [{"background-color": "accent"}], "border-color": [{"border-width": 3}],
    "fill-color": [{"fill-pattern": "lines"}],
    **{key: [{"fill-pattern": "lines", "background-color": "accent"}]
       for key in ("fill-alpha", "fill-angle", "fill-blur", "fill-jitter", "fill-level", "fill-pitch")},
    "fill-pattern": [{"background-color": "accent"}], "fill-count": [{"fill-pattern": "spokes"}],
    "fill-seed": [{"fill-grain": 15, "background-color": "accent"}],
    "fill-grain": [{"background-color": "accent"}], "fill-glow": [{"background-color": "accent"}],
    "fill-glow-at": [{"fill-glow": 60, "background-color": "accent"}],
    **{key: [{"gradient-to": "danger", "background-color": "accent"}]
       for key in ("gradient-direction", "gradient-shape", "gradient-via", "fill-dither")},
    "gradient-via-at": [{"gradient-to": "danger", "gradient-via": "warn", "background-color": "accent"}],
    "gradient-to": [{"background-color": "accent"}],
    "decimals": [{"kind": "number", "value": 3}], "kind": [{"node.value": None}], "bind": [{"node.value": None}], "max-length": [{"node.value": "ab"}],
    "each": [{"node.children": [{"type": "label", "text": "{.name}"}]}], "min": [{"kind": "number", "value": 3}], "max": [{"kind": "number", "value": 3}],
    "options": [{"kind": "select", "value": "one"}], "pattern": [{"kind": "text"}, {"node.value": "123"}], "placeholder": [{"value": ""}],
    "border-radius": [{"background-color": "accent"}, {"border-width": 3}],
    "clip": [{"border-radius": 40}], "alt": [{"node.src": "mdi:not-an-icon"}],
    "radius": [{"class.background-color": "accent"}],
    **{key: [{"text-overflow": "wrap"}] for key in ("height", "max-height", "min-height")},
    "route-gap": [{"node.route": {"from": "a", "to": "b"}}],
    "as": [{"node.children": [{"type": "box", "class": "fill", "width": 10, "height": 10,
                               "at": {"x": "{20 + k * 30}", "y": 50}}]}],
    **{key: [{"node.on": {"tap": {"emit": "probe.tap"}}}] for key in ("hit", "hit-items", "zone")},
    "background-color": [{"node.class": None}],   # a polygon's own fill class would cover it
}

# Keys that stand in for another on the node: a line draws its `points` before a needle, ticks, trend or route.
REPLACES = {"needle": "points", "ticks": "points", "poc-trend": "points", "route": "points"}

# The parent a key needs to show: `at` places in a box, `span` covers columns of a grid, `hit-items` names a 3D item.
PARENTS = {"at": "box", "span": "grid", "route-gap": "routes", "hit-items": "scene"}


def unable(message):
    """The renderer or lumilangcheck could not answer: exit 2, never a pass or a disagreement."""
    print(message, file=sys.stderr)
    sys.exit(2)


def key_ids():
    """LUMIK_* id -> the key's spelling, from the generated header the renderer is built with."""
    return {int(number): spelling for number, spelling in re.findall(r'LUMIK_\w+\s*=\s*(\d+),\s*/\* "([^"]+)" \*/', IDS.read_text())}


def universe(schema):
    """Every key any node kind, class or patch takes."""
    definitions = schema["$defs"]
    keys = set(definitions["style"]["properties"]) | set(definitions["patch"]["properties"])
    for child in ("shape_repeat", "shape_path"):   # the shapes children with keys of their own: a repeat's count, a path's d
        keys |= set(definitions[child]["properties"])
    for arm in definitions["node"]["allOf"]:
        keys |= set(definitions[arm["then"]["$ref"].rsplit("/", 1)[-1]]["properties"])
    return sorted(keys - set(STRUCTURAL))


def paint_on_node(schema, kind, key):
    """Whether `key` written on a node of `kind` is paint: lumilangcheck moves it into the node's `style` before any check (FMT-25), so it is the `class` place's key (a size-class patch of it, its `style.when`), held there, and not a node or patch key to probe."""
    definitions = schema["$defs"]
    own = {name for definition, body in definitions.items() if definition.startswith(("node_", "shape_")) and "properties" in body for name in body["properties"]}
    if kind == "arc" and key in ("from", "to"):
        return True
    return key in definitions["style"]["properties"] and key not in ("when", "while") and key not in own


def placed(kind, node, parent, flow="row"):
    """`node` where its kind sits: a shape in a group, a widget in the parent its key needs, else in a `flow`."""
    if kind.startswith("shapes/"):
        holder = {"type": "shapes", "width": 120, "height": 90, "children": [node]}
    elif parent == "box":
        holder = {"type": "box", "width": 300, "height": 200, "children": [node]}
    elif parent == "routes":   # two connectors side by side, the probe's among them when it is a line
        holder = {"type": "row", "width": 300, "height": 200, "children": [dict(ROUTE, id="ra", route={"from": "a", "to": "b"}), node, *SIBLINGS]}
    elif parent == "scene":   # a 3D item the probe's `hit-items` names
        scene = {"type": "shapes", "width": 120, "height": 90, "camera": {"angle": 30, "pitch": 30, "scale": [3, 4], "at": [50, 60]},
                 "children": [{"type": "cuboid", "id": "item", "position": [0, 0, 0], "size": [8, 6, 4]}]}
        holder = {"type": "row", "width": 300, "height": 200, "children": [node, scene]}
    elif parent == "grid":
        holder = {"type": "row", "columns": 3, "width": 300, "children": [node, *SIBLINGS, FILL]}
    else:
        holder = {"type": flow, "width": 300, "height": 200, "children": [node, *SIBLINGS]}
    return {"lumilang": 1, "id": "kindkeys", "classes": copy.deepcopy(BASE_CLASSES),
            "root": {"type": "box", "width": "fill", "height": "fill", "children": [holder]}}


def add_class(doc, node, name, body):
    """`node` names one more class, `body`."""
    classes = node.get("class", [])
    node["class"] = [*([classes] if isinstance(classes, str) else classes), name]
    doc["classes"][name] = body


def control_replaces(kind, place, key):
    """The key a probed key takes the place of on this kind: `bind` stands for a control's `value`."""
    return "value" if key == "bind" and place == "node" and kind in ("slider", "arc") else None


def document(kind, place, key, value, companion, active, probed=None, flow="row"):
    """The kind's drawing with `companion` and, unless `key` is None, `key: value`, written in `place`, in the parent
    the probed key needs or a `flow`."""
    node = copy.deepcopy(KINDS[kind])
    extra = {name: setting for name, setting in companion.items() if "." not in name}
    for name, setting in companion.items():
        if name.startswith("node."):   # None takes the key off the node
            if setting is None:
                node.pop(name[5:], None)
            else:
                node[name[5:]] = setting
            node.pop(REPLACES.get(name[5:]), None)
    if key is not None:
        extra[key] = value
        node.pop(REPLACES.get(key), None)
        node.pop(control_replaces(kind, place, key), None)
    doc = placed(kind, node, PARENTS.get(probed or key), flow)
    if place == "node":
        node.update(extra)
    elif place == "class":
        node.pop(key, None)   # a node's own value beats its class's
        add_class(doc, node, "probe", extra)
    elif place == "when" and extra:
        node["when"] = {active: extra}
    fixed = {name[6:]: setting for name, setting in companion.items() if name.startswith("class.")}
    if fixed:   # a companion that is a class's wherever the key sits
        add_class(doc, node, "companion", fixed)
    return doc


def probes(schema, active, kinds=None, keys=None):
    """(kind, place, key, value index, companion index, document) for every probe and its plain drawing."""
    out = []
    for kind in kinds or KINDS:
        for place in PLACES if not kind.endswith("repeat") else ("node",):   # a repeat takes no class or patch
            for key in keys or universe(schema):
                if place in ("node", "when") and paint_on_node(schema, kind, key):
                    continue
                # a key may act on one axis only (a spacer's max-height grows it in a col), so both flows are probed
                flows = ("row", "col") if key not in PARENTS and not kind.startswith("shapes/") else ("row",)
                for flow in flows:
                    for index, companion in enumerate([{}, *COMPANIONS.get(key, [])]):
                        variant = (flow, index)
                        out.append((kind, place, key, None, variant, document(kind, place, None, None, companion, active, key, flow)))
                        for value_index, value in enumerate(PROBES.get(key, [])):
                            out.append((kind, place, key, value_index, variant, document(kind, place, key, value, companion, active, flow=flow)))
    return out


def render(docs):
    """One @@PROBE result per document: (ok, pixels, tree, ignored, {key: reads}, touch)."""
    if not RENDERER.exists():
        unable(f"kindkeys: {RENDERER.relative_to(ROOT)} is not built: python3 lumilang/render_harness/build.py --trace")
    with tempfile.NamedTemporaryFile("w", suffix=".jsonl", delete=False) as lines:
        for probe_doc in docs:
            lines.write(json.dumps(probe_doc, separators=(",", ":")) + "\n")
    with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False) as state:
        json.dump(STATE, state)
    run = subprocess.run([str(RENDERER), "--probe", lines.name, "--size", SIZE, "--dpi", str(DPI), "--state", state.name],
                         capture_output=True, text=True, check=False)
    Path(lines.name).unlink()
    Path(state.name).unlink()
    names = key_ids()
    results = []
    for line in run.stdout.splitlines():
        if not line.startswith("@@PROBE "):
            continue
        parts = line.split()
        reads = {names.get(int(key_id), key_id): int(count) for key_id, count in (pair.split(":") for pair in parts[7:])}
        results.append((parts[2] == "ok", parts[3], parts[4], int(parts[6]), reads, parts[5]))
    if len(results) != len(docs):
        unable(f"kindkeys: the renderer answered {len(results)} of {len(docs)} documents "
                 f"(exit {run.returncode}): {run.stderr[-800:]}")
    return results


def verdicts(docs):
    """lumilangcheck's errors and warnings for each document."""
    text = "".join(json.dumps(probe_doc, separators=(",", ":")) + "\n" for probe_doc in docs)
    run = subprocess.run(["node", "--no-warnings", str(VERDICTS)], input=text, capture_output=True, text=True,
                         cwd=ROOT, check=False)
    out = [json.loads(line) for line in run.stdout.splitlines() if line.strip()]
    if run.returncode or len(out) != len(docs):
        unable(f"kindkeys: lumilangcheck answered {len(out)} of {len(docs)} (exit {run.returncode}): {run.stderr[-800:]}")
    return out


def active_class():
    """The size class the probe's screen is in: the one whose `hidden` patch hides a label."""
    classes = ["round", "compact", "regular", "wide", "portrait", "landscape"]
    got = render([placed("label", copy.deepcopy(KINDS["label"]), None),
                  *[placed("label", dict(copy.deepcopy(KINDS["label"]), when={size: {"hidden": True}}), None) for size in classes]])
    for size, result in zip(classes, got[1:]):
        if result[1] != got[0][1]:
            return size
    unable("kindkeys: no size class is active at the probe's screen")


def rule_findings(verdict):
    """The kind-key findings of a verdict: an error on a node or a patch, a warning on a class."""
    return {finding for finding in verdict["errors"] + verdict["warnings"] if finding.startswith(RULE)}


def judge(rows):
    """(row, its drawing, lumilangcheck's verdict) for each probe row."""
    docs = [row[5] for row in rows]
    return zip(rows, *in_parallel(docs))


def in_parallel(docs):
    """(render(docs), verdicts(docs)): both passes, each in contiguous slices, as separate processes at once.
    Every document is drawn and judged on its own, so slicing changes no answer, only the wall time."""
    parts = max(1, int(os.environ.get("KINDKEYS_JOBS", "3")))
    size = max(1, -(-len(docs) // parts))
    slices = [docs[at:at + size] for at in range(0, len(docs), size)] or [[]]
    with concurrent.futures.ThreadPoolExecutor(max_workers=2 * len(slices)) as pool:
        drawn = [pool.submit(render, part) for part in slices]
        judged = [pool.submit(verdicts, part) for part in slices]
        return ([row for job in drawn for row in job.result()], [row for job in judged for row in job.result()])


def measure(schema, kinds=None, keys=None):
    """{(kind, place, key): {accepted, read, effect, reported, why}} for every probed key."""
    rows = probes(schema, active_class(), kinds, keys)
    plain, out = {}, {}
    for (kind, place, key, value_index, variant, _), shot, verdict in judge(rows):
        if value_index is None:
            plain[(kind, place, key, variant)] = (shot, verdict)
            continue
        base_shot, base_verdict = plain[(kind, place, key, variant)]
        cell = out.setdefault((kind, place, key), {"accepted": False, "read": False, "effect": False, "reported": False,
                                                    "why": set(), "rule_refused": False, "rule_passed": False,
                                                    "signals": set()})
        # the rule this table drives is judged apart; a plain drawing may be refused (`.name` needs the `each` probed)
        others = {error for error in verdict["errors"] if not error.startswith(RULE)}
        cell["accepted"] |= not others
        if not others:
            ruled = bool(rule_findings(verdict) - rule_findings(base_verdict))
            cell["rule_refused" if ruled else "rule_passed"] = True
        cell["why"] |= others - set(base_verdict["errors"])
        pixels, tree, touch = (shot[0] and shot[at] != base_shot[at] for at in (1, 2, 5))
        cell["effect"] |= pixels or tree or touch
        cell["signals"].update(name for name, moved in (("pixels", pixels), ("tree", tree), ("touch", touch)) if moved)
        cell["read"] |= shot[4].get(key, 0) > base_shot[4].get(key, 0)
        cell["reported"] |= shot[3] > base_shot[3]
    return out


def cell_name(kind, place, key):
    return f"{kind}.{place}.{key}"


def matches(entries, name):
    """The `inert` or `refused` entries whose patterns name a cell."""
    return [entry for entry in entries if any(fnmatch.fnmatchcase(name, pattern) for pattern in entry["cells"])]


def measured_reads(cells):
    """kind -> place -> the sorted keys whose drawing changed there."""
    out = {}
    for (kind, place, key), cell in sorted(cells.items()):
        keys = out.setdefault(kind, {}).setdefault(place, [])
        if cell["effect"]:
            keys.append(key)
    return out


def declared(schema, kind):
    """The keys the schema takes on a `kind`'s node: a probe of one that never passes lumilangcheck is broken."""
    definitions = schema["$defs"]
    group, _, shape = kind.partition("/")
    return set(definitions.get(f"shape_{shape}" if shape else f"node_{group}", {}).get("properties", {}))


def pending_for(pending, kind, place, key):
    """The PENDING entry (a key, or a cell pattern) that holds this cell, or None."""
    name = cell_name(kind, place, key)
    return next((entry for entry in pending if entry == key or fnmatch.fnmatchcase(name, entry)), None)


# The kind and the keys lumilanglib lowers to std library instances before a document reaches the panel (lumilang-tools
# lower.js): the table keeps their author-facing contract as it was, and the renderer never reads them. @req UI-31
LOWERED_KINDS = {"scale"}
LOWERED_KEYS = {("line", "ticks"), ("line", "needle")}


def lowered(kind, key):
    return kind in LOWERED_KINDS or (kind, key) in LOWERED_KEYS


def lowered_reads(reads, table):
    """`reads` with the lowered kind's and keys' cells as the table states them: the renderer measures none of them."""
    out = {kind: {place: list(keys) for place, keys in places.items()} for kind, places in reads.items()}
    for kind in LOWERED_KINDS:
        if kind in table["reads"]:
            out[kind] = table["reads"][kind]
    for kind, key in LOWERED_KEYS:
        for place, keys in table["reads"].get(kind, {}).items():
            if key in keys and key not in out.setdefault(kind, {}).setdefault(place, []):
                out[kind][place] = sorted(out[kind][place] + [key])
    return out


def table_drift(cells, table, pending):
    """The read cells the table states and the renderer no longer, or not yet, draws; a pending key not yet."""
    out, reads = [], lowered_reads(measured_reads(cells), table)
    for kind in sorted(set(reads) | set(table["reads"])):
        for place in PLACES:
            now, was = set(reads.get(kind, {}).get(place, [])), set(table["reads"].get(kind, {}).get(place, []))
            out += [f"{cell_name(kind, place, key)}: the renderer now draws it; `write` the table" for key in sorted(now - was)]
            out += [f"{cell_name(kind, place, key)}: the renderer no longer draws it; `write` the table" for key in sorted(was - now) if pending_for(pending, kind, place, key) is None]
    return out


def accepted_disagreements(name, cell, inert, refused):
    """How a cell lumilangcheck accepts disagrees with the renderer and the hand-kept lists."""
    out = []
    if cell["effect"] and cell["rule_refused"] and not refused:
        out.append(f"{name}: the renderer draws it and lumilangcheck's {RULE[:-1]} refuses it")
    if cell["accepted"] and not cell["effect"]:
        if not inert and cell["rule_passed"]:
            out.append(f"{name}: lumilangcheck accepts it and it changes nothing; refuse it, or list it under `inert` with why")
        elif inert and not cell["read"]:
            out.append(f"{name}: listed inert, yet the renderer never fetches it: it is dead, not inert")
    return out


def refused_disagreements(name, cell, refused, declares):
    """How a cell lumilangcheck refuses disagrees with the renderer, the schema and the `refused` list."""
    if cell["accepted"]:
        return []
    out, why = [], "; ".join(sorted(cell["why"]))[:200]
    if declares and not refused:
        out.append(f"{name}: the schema takes it and no probe of it passes lumilangcheck; fix its probe [{why}]")
    elif not cell["why"]:
        out.append(f"{name}: every probe is refused for its plain drawing's own reasons; fix the probe")
    if cell["effect"] and not refused:
        out.append(f"{name}: the renderer draws it and lumilangcheck refuses it; accept it, or list it under `refused` with why [{why}]")
    return out


def waiting(kind, place, key, cell, pending):
    """A pending key or cell lumilangcheck accepts and the firmware does not draw yet."""
    return pending_for(pending, kind, place, key) is not None and cell["accepted"] and not cell["effect"]


def pending_disagreements(cells, pending):
    """A PENDING entry the renderer draws now, or one no cell waits on: either way it goes."""
    out, held = [], set()
    for (kind, place, key), cell in sorted(cells.items()):
        entry = pending_for(pending, kind, place, key)
        if entry is not None and cell["effect"]:
            out.append(f"{cell_name(kind, place, key)}: the renderer draws it now; drop `{entry}` from PENDING ({pending[entry][0]})")
        if waiting(kind, place, key, cell, pending):
            held.add(entry)
    return out + [f"PENDING entry {key} ({pr}, {since}) names no cell that waits on it; drop it"
                  for key, (pr, since) in sorted(pending.items()) if key not in held]


def disagreements(cells, table, schema, pending=None):
    """Every way the table, the checker and the renderer disagree, one line each."""
    pending = {**PENDING, **PENDING_CELLS} if pending is None else pending
    out = table_drift(cells, table, pending) + pending_disagreements(cells, pending)
    used = {"inert": set(), "refused": set()}
    for (kind, place, key), cell in sorted(cells.items()):
        if lowered(kind, key):
            continue
        name = cell_name(kind, place, key)
        inert, refused = matches(table["inert"], name), matches(table["refused"], name)
        out += [] if waiting(kind, place, key, cell, pending) else accepted_disagreements(name, cell, inert, refused)
        out += refused_disagreements(name, cell, refused, place == "node" and key in declared(schema, kind))
        if cell["accepted"] and not cell["effect"]:
            used["inert"] |= {id(entry) for entry in inert}
        if cell["effect"] and not cell["accepted"]:
            used["refused"] |= {id(entry) for entry in refused}
    for section in ("inert", "refused"):
        out += [f"{section} entry {entry['cells']}: names no cell that is {section} today; drop it"
                for entry in table[section] if id(entry) not in used[section]]
    return out


def write_table(cells, table):
    table = dict(table, reads=lowered_reads(measured_reads(cells), table))
    text = json.dumps(table, indent=1, ensure_ascii=False)
    TABLE.write_text(re.sub(r"\[\s*((?:\"[^\"]*\",?\s*)+)\]", lambda match: "[" + ", ".join(re.findall(r'"[^"]*"', match[1])) + "]", text) + "\n")
    print(f"kindkeys: wrote {TABLE.relative_to(ROOT)}: "
          f"{sum(len(keys) for places in table['reads'].values() for keys in places.values())} read cells")


def group_of(cell):
    """The `run` listing's heading a cell falls under, or None for a cell the checker and renderer agree on."""
    if cell["accepted"] and not cell["effect"]:
        return "accepted, engine reports it ignored" if cell["reported"] else (
            "accepted, read but changes nothing" if cell["read"] else "accepted, never read")
    if not cell["accepted"] and cell["effect"]:
        return "refused, yet the engine draws it"
    if not cell["accepted"] and not cell["why"]:
        return "probe broken: refused for its plain drawing's own reasons"
    return None


def show(cells, verbose=False):
    groups = {}
    for (kind, place, key), cell in sorted(cells.items()):
        group = group_of(cell)
        if group is None:
            continue
        signals = "+".join(sorted(cell.get("signals", ())))
        groups.setdefault(group, []).append(cell_name(kind, place, key) + (f" ({signals})" if signals else "")
                                        + (f"  [{'; '.join(sorted(cell['why']))[:160]}]" if verbose and cell["why"] else ""))
    for group, items in groups.items():
        print(f"== {group}: {len(items)}")
        for item in items:
            print("  ", item)
    print("cells:", len(cells), {group: len(items) for group, items in groups.items()})


HONEST_SCHEMA = {"$defs": {"node_box": {"properties": {"width": {}, "height": {}, "align": {}}}}}


def honest():
    """A table and the cells that agree with it, each gate's condition one step away."""
    table = {"structural": ["type"], "reads": {"box": {"node": ["text", "width"], "class": [], "when": []}},
             "inert": [{"cells": ["box.node.motion"], "reason": "plays as it is built"}],
             "refused": [{"cells": ["box.node.text"], "reason": "a caption is a label's"}]}
    cell = {"accepted": True, "read": True, "effect": False, "reported": False, "why": set(), "rule_refused": False,
            "rule_passed": True}
    cells = {("box", "node", "width"): dict(cell, effect=True),
             ("box", "node", "motion"): dict(cell),
             ("box", "node", "text"): dict(cell, effect=True, accepted=False, rule_passed=False, why={"schema: no"}),
             ("box", "node", "align"): dict(cell, read=False, rule_passed=False, rule_refused=True),
             ("box", "node", "height"): dict(cell, effect=True),
             ("box", "node", "bind"): dict(cell, read=False, rule_passed=False)}
    cells[("box", "node", "glow")] = dict(cell, read=False, rule_passed=False)
    table["reads"]["box"]["node"] += ["height", "bind", "glow"]
    return cells, table, {"bind": ("#1", "2026-11-07"), "box.node.glow": ("#1", "2026-11-08")}


def selftest():
    """Each gate of `check` fails on a mutant of an honest table, and the honest one passes."""
    def edit(cells, cell, **change):
        cells[("box", "node", cell)].update(change)
    mutants = [
        ("the renderer stops drawing a read key", lambda cells, table, pending: edit(cells, "width", effect=False), "no longer draws it"),
        ("the renderer starts drawing a refused key", lambda cells, table, pending: edit(cells, "align", effect=True), "now draws it"),
        ("kind-key refuses a drawn key", lambda cells, table, pending: edit(cells, "align", effect=True), "kind-key refuses it"),
        ("kind-key lets an unread key through", lambda cells, table, pending: edit(cells, "align", rule_refused=False, rule_passed=True),
         "accepts it and it changes nothing"),
        ("an inert key the renderer never fetches", lambda cells, table, pending: edit(cells, "motion", read=False), "dead, not inert"),
        ("a drawn key refused without a reason", lambda cells, table, pending: table.update(refused=[]), "list it under `refused`"),
        ("a reason for a key no longer refused", lambda cells, table, pending: edit(cells, "text", accepted=True, rule_passed=True),
         "names no cell"),
        ("a probe the schema takes that never passes", lambda cells, table, pending: edit(cells, "height", accepted=False, why={"x"}),
         "no probe of it passes"),
        ("a probe refused for its plain drawing's reasons", lambda cells, table, pending: edit(cells, "motion", accepted=False),
         "plain drawing's own reasons"),
        ("a pending key the renderer draws now", lambda cells, table, pending: edit(cells, "bind", effect=True), "draws it now"),
        ("a pending cell the renderer draws now", lambda cells, table, pending: edit(cells, "glow", effect=True), "draws it now"),
        ("a pending entry no cell waits on", lambda cells, table, pending: pending.update(gap=("#2", "2026-11-07")),
         "names no cell that waits"),
    ]
    cells, table, pending = honest()
    found = disagreements(cells, table, HONEST_SCHEMA, pending)
    survivors = [f"the honest table disagrees: {found}"] if found else []
    for what, mutate, expected in mutants:
        cells, table, pending = honest()
        mutate(cells, table, pending)
        if not any(expected in line for line in disagreements(cells, table, HONEST_SCHEMA, pending)):
            survivors.append(f"survived: {what}")
    for line in survivors:
        print("kindkeys selftest:", line)
    print(f"kindkeys selftest: {len(mutants) - len(survivors)} of {len(mutants)} mutants caught")
    above, at = exit_status(["x"] * (RATCHET + 1)), exit_status(["x"] * RATCHET)
    print(f"kindkeys selftest: ratchet {RATCHET}: exit {above} one above it, {at} at it")
    sys.exit(1 if survivors or (above, at) != (1, 0) else 0)


def exit_status(found):
    """1 when the disagreements outnumber the named debt, else 0."""
    return 1 if len(found) > RATCHET else 0


def show_probes(schema, args):
    """Each probe's drawing and verdict, for `show`."""
    for (kind, place, key, value_index, variant, doc), shot, verdict in judge(probes(schema, active_class(), args.kind, args.key)):
        print(kind, place, key, "plain" if value_index is None else f"value {value_index}", f"variant {variant}", (*shot[:4], shot[5]),
              {name: count for name, count in shot[4].items() if name == key}, verdict["errors"][:2])
        if args.verbose:
            print("   ", json.dumps(doc["root"]["children"][0], separators=(",", ":"))[:400])


def report(cells, table, schema, narrowed):
    """`check`'s lines; a run narrowed to some kinds or keys cannot judge what it did not measure."""
    found = disagreements(cells, table, schema)
    if narrowed:
        return [line for line in found if "names no cell" not in line and "the renderer no longer" not in line]
    # a key with no probe value makes no cell, so nothing would hold it
    return found + [f"{key}: the schema takes it and no probe gives it a value; add one to PROBES"
                    for key in universe(schema) if not PROBES.get(key)]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=["run", "show", "write", "check", "selftest"])
    parser.add_argument("--kind", action="append")
    parser.add_argument("--key", action="append")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()
    if args.command == "selftest":
        selftest()
    schema = json.loads(SCHEMA.read_text())
    if args.command == "show":
        show_probes(schema, args)
        return
    cells = measure(schema, args.kind, args.key)
    table = json.loads(TABLE.read_text())
    if args.command == "write":
        if args.kind or args.key:
            sys.exit("kindkeys: write measures every kind and key")
        write_table(cells, table)
        table = json.loads(TABLE.read_text())
    if args.command == "run":
        show(cells, args.verbose)
        return
    found = report(cells, table, schema, bool(args.kind or args.key))
    for line in found:
        print("kindkeys:", line)
    print(f"kindkeys: {len(cells)} cells, {len(found)} disagreements, ratchet {RATCHET}")
    if len(found) < RATCHET and not (args.kind or args.key):
        print(f"kindkeys: lower RATCHET to {len(found)}")
    sys.exit(exit_status(found))


if __name__ == "__main__":
    main()
