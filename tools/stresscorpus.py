#!/usr/bin/env python3
"""stresscorpus - the broad corpus a renderer change is measured on: every example, every patbench pattern
at its largest size, and stress documents at LumiLang's declared limits, each event under host callgrind.

    stresscorpus.py list                                  the stress documents and the limits each reaches
    stresscorpus.py gen DIR                               write them: NAME.lumi.json, .state.json, .patch.json
    stresscorpus.py run OUT.json [--only S] [-j 2] [--exe RENDER]
    stresscorpus.py compare BEFORE.json AFTER.json [--worse PCT]

`run` measures build, patch and frame per document, and drag where it drags, as patsweep.py does (the
same symbols and flags), and writes per document and event the Ir inside the event and every function
at >= 0.5 % of it. A patch writes every key: an example's numbers +1 and its 0/1 flags flipped, a
pattern's touching patch, a stress document's own. ~12 min at -j 2 on a loaded node.
`compare` prints each document and event whose Ir moved, worst first, and exits 1 when one grew more
than --worse % (default 1): a fix is measured against this corpus, not only the case that motivated it.

Labs only: CI runners have no valgrind, and the corpus is not a CI step. Needs a harness tier-2 render
(`python3 plugin/host/harness.py render clock-faces --size 480x320 --no-tree`) or --exe.

@req MEA-7
"""
import argparse
import json
import math
import re
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import patbench as pb  # noqa: E402
import patsweep as ps  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lumilangvalues import calc, pick, read  # noqa: E402

EXAMPLES = ROOT / "lumilang" / "examples"
SHARE = 0.005


# ---------------------------------------------------------------- stress documents: (root body, state, patch)

def shapes_max():
    """1024 polygons of 16 points: the most shapes in a group, each at the most points."""
    ring = [(1.4 * math.cos(j * math.pi / 8), 1.4 * math.sin(j * math.pi / 8)) for j in range(16)]
    kids = [{"type": "polygon", "points": [[round(x + pb.pos(c, C), 2), round(y + pb.pos(r, R), 2)] for x, y in ring],
             "class": ["p", pick(read("sel", eq=k % 2), "c")]} for k, (r, c, R, C) in enumerate(pb.cells(1024))]
    return {"root": pb.page(pb.shapes(kids))}, {"sel": 0}, {"sel": 1}


def nested_reps():
    """4 repeats of 16 rows (`as`), each a repeat of 16: one nesting level, the most a shapes group draws, 1024 shapes."""
    def blk(b):
        box = pb.sized({"x": calc("(i + 0.5) * 100 / 16"), "y": calc(f"(row + {b * 16 + 0.5}) * 100 / 64")})
        return {"type": "repeat", "count": 16, "as": "row", "children": [{"type": "repeat", "count": 16, "children": [box]}]}
    return {"root": pb.page(pb.shapes([blk(b) for b in range(4)]))}, {"cell": 1}, {"cell": 2}


def classes_many(n=200):
    """n classes, each a look reading `on`, and every box naming 8 of them."""
    cls = {f"k{j}": {"background-color": "surface-2", "while": [{"state": read("on", eq=1), "background-color": "accent"}]}
           for j in range(n)}
    kids = [{"type": "box", "width": 10, "height": 10, "class": [f"k{(i * 8 + m) % n}" for m in range(8)]}
            for i in range(64)]
    return {"classes": {**pb.CLASSES, **cls}, "root": pb.page(kids, kind="row", wrap=True, gap=1)}, {"on": 0}, {"on": 1}


def expr_long(n=64):
    """n shapes, each sized by an expression of up to 200 characters over 8 state names."""
    names = [f"s{j}" for j in range(8)]
    e = " + ".join(f"({nm} * {j + 1}.5 - cos({nm} * 3) * 2)" for j, nm in enumerate(names))
    e = e[:e.rfind(" + ", 0, 180)]
    kids = [{"type": "box", "at": [pb.pos(c, C), pb.pos(r, R)], "width": 4,
             "height": calc(f"abs({e}) % 20 + {k % 3}"), "class": "c"} for k, (r, c, R, C) in enumerate(pb.cells(n))]
    st = {nm: j for j, nm in enumerate(names)}
    return {"root": pb.page(pb.shapes(kids))}, st, {"s0": 5}


def layers4():
    """4 layers, each a sheet of 8 bound labels; two up, a patch raises a third."""
    lay = [{"id": f"l{j}", "anchor": a, "dismiss": "none", "hidden": read(f"up{j}", eq=0),
            "root": {"type": "col", "class": "d", "children": [{"type": "label", "text": read(f"v{j}_{m}")}
                                                                for m in range(8)]}}
           for j, a in enumerate(("top", "bottom", "center", "fill"))]
    st = {**{f"up{j}": int(j < 2) for j in range(4)}, **{f"v{j}_{m}": m for j in range(4) for m in range(8)},
          **{f"t{k}": k for k in range(16)}}
    return {"root": pb.labels(16), "layers": lay}, st, {"up2": 1, "v0_0": 9}


def labels_many(n=128):
    """n bound labels in rows of 64, and a patch writing all n keys."""
    rows = [pb.labels(64)["children"] for _ in range(n // 64)]
    rows = [[dict(lb, text=read(f"t{r * 64 + k}", step=1)) for k, lb in enumerate(row)] for r, row in enumerate(rows)]
    kids = [{"type": "row", "wrap": True, "gap": 2, "children": row} for row in rows]
    return {"root": pb.page(kids, kind="col")}, {f"t{k}": k for k in range(n)}, {f"t{k}": k + 1 for k in range(n)}


def binds_many(n=85):
    """n boxes with a bound width, hidden and class each, and one patch moving every binding."""
    def box(k):
        return {"type": "box", "width": {"$": f"w{k % 16}", "min": 0, "max": 100}, "height": 8,
                "hidden": read(f"h{k % 8}", eq=1), "class": ["d", pick(read(f"c{k % 8}", eq=1), "c")]}
    kids = [{"type": "row", "wrap": True, "gap": 1, "children": [box(k) for k in range(r, min(r + 64, n))]}
            for r in range(0, n, 64)]
    st = {**{f"w{j}": 20 for j in range(16)}, **{f"h{j}": 0 for j in range(8)}, **{f"c{j}": 0 for j in range(8)}}
    return {"root": pb.page(kids, kind="col")}, st, {k: 40 if k[0] == "w" else 1 - v for k, v in st.items()}


def drag_gate(n=256):
    """A drag whose value flips a hidden subtree of n repeated shapes at every whole step."""
    sub = {"type": "box", "id": "gated", "width": "fill", "height": 100, "padding": 0,
           "hidden": calc("floor(v) % 2"), "children": [pb.run_flat(n)["children"][0]]}
    pad = {"type": "box", "width": "fill", "height": 200, "padding": 0, "class": "d",
           "drag": {"x": {"set": "v", "min": 0, "max": 100}, "start": "press"}}
    return {"root": pb.page([pad, sub], kind="col")}, {"v": 0, "cell": 6}, {"v": 1}


# name: (builder, the declared limits it reaches)
STRESS = {
    "shapes_max": (shapes_max, ["shapes in a group 1024 (LUMILANG_SHAPES_MAX)", "points in a polygon 16 (schema)",
                                "a bound class on every shape"]),
    "nested_reps": (nested_reps, ["repeat nested one level with `as`, the most a shapes group draws",
                                  "repeat count 16 (LUMILANG_REPEAT_MAX_COUNT)", "shapes in a group 1024"]),
    "classes_many": (classes_many, ["classes in a document 200 (no cap; turntable 111)",
                                    "classes on a node 8 (LUMILANG_NODE_CLASSES)", "a `while` look in every class"]),
    "expr_long": (expr_long, ["expression source ~180 of 200 chars (schema)", "names in an expression 8 (LUMIEXPR_MAX_NAMES)"]),
    "layers4": (layers4, ["layers 4 (LUMILANG_MAX_LAYERS)", "a layer raised by a patch"]),
    "labels_many": (labels_many, ["bound labels 128 (the LVGL pool holds ~150; heatpump 25)", "keys per patch 128",
                                  "box children 64 (schema)"]),
    "binds_many": (binds_many, ["bound properties 255 of 256 (width, hidden, class on 85 boxes)", "keys per patch 32"]),
    "drag_gate": (drag_gate, ["a drag flipping a hidden subtree of 256 shapes each step"]),
}


def stress_doc(name):
    body, st, patch = STRESS[name][0]()
    return {"lumilang": 1, "id": f"st_{name}", "classes": pb.CLASSES, **body}, st, dict(st, **patch)


# ---------------------------------------------------------------- the corpus

def every_key(st):
    """Every number +1 and every 0/1 flag flipped: a patch writing all keys."""
    def moved(v):
        if isinstance(v, bool):
            return not v
        if isinstance(v, (int, float)):
            return 1 - v if v in (0, 1) else v + 1
        return v
    return {k: moved(v) for k, v in st.items()}


def corpus(tmp, only=None):
    """(name, doc path, state, patched state, covers) for every document whose name matches `only`."""
    sys.path.insert(0, str(ROOT / "lumilang"))
    import libdoc
    keep = lambda name: not only or re.search(only, name)  # noqa: E731
    examples = [path for path in sorted(EXAMPLES.glob("*/*.lumi.json"))
                if not path.name.startswith("_") and keep(f"ex:{path.name.removesuffix('.lumi.json')}")]
    out = []
    for example, resolved in zip(examples, libdoc.resolved_paths(examples, tmp)):
        state_path = example.with_name(example.name.replace(".lumi.json", ".state.json"))
        state = json.loads(state_path.read_text()) if state_path.exists() else {}
        out.append((f"ex:{example.name.removesuffix('.lumi.json')}", resolved, state, every_key(state), ["example"]))
    made = [(f"pb:{p}@{max(spec[1])}", pb.doc_of(p, max(spec[1])), *pb.states_of(p, max(spec[1]))[:2], [spec[4]])
            for p, spec in pb.PATTERNS.items() if keep(f"pb:{p}@{max(spec[1])}")]
    made += [(f"st:{n}", *stress_doc(n), covers) for n, (_, covers) in STRESS.items() if keep(f"st:{n}")]
    for name, doc, st, patch, covers in made:
        d = Path(tmp) / (re.sub(r"\W", "_", name) + ".json")
        d.write_text(json.dumps(doc))
        out.append((name, d, st, patch, covers))
    return out


def measure(exe, item):
    """{event: {"ir": Ir in the event, "fns": {fn: inclusive Ir}}} for one document, or an error string."""
    name, d, st, patch, _ = item
    events = [e for e in ps.EVENTS if e != "drag" or '"drag"' in Path(d).read_text()]
    res = {}
    with tempfile.TemporaryDirectory(prefix="stresscorpus-") as tmp:
        for ev in events:
            try:
                got = ps.callgrind(exe, ev, ps.argv_for(ev, d, st, patch), tmp)
            except SystemExit as e:
                return f"{ev}: {str(e)[-300:]}"
            if got is None:
                return f"{ev}: refused by the renderer"
            incl, _, _, top = ps.fold(*got, ev)
            res[ev] = {"ir": top, "fns": {f: v for f, v in incl.items() if top and v >= top * SHARE}}
    return res


def cmd_list(_a):
    for name, (fn, covers) in STRESS.items():
        print(f"{name:13} {fn.__doc__.strip()}\n{'':13} covers: {'; '.join(covers)}")
    return 0


def cmd_gen(a):
    out = Path(a.dir)
    out.mkdir(parents=True, exist_ok=True)
    for name in STRESS:
        doc, st, patch = stress_doc(name)
        for tag, v in (("lumilang", doc), ("state", st), ("patch", patch)):
            (out / f"{name}.{tag}.json").write_text(json.dumps(v, separators=(",", ":")) + "\n")
    print(f"stresscorpus: {len(STRESS)} documents in {out}")
    return 0


def cmd_run(a):
    exe = ps.native(ROOT, "drag", a.exe)
    with tempfile.TemporaryDirectory(prefix="stresscorpus-") as tmp:
        todo = corpus(tmp, a.only)
        print(f"stresscorpus: {len(todo)} documents, -j {a.jobs}, {exe}", file=sys.stderr)
        out = {}
        with ThreadPoolExecutor(a.jobs) as ex:
            for item, res in zip(todo, ex.map(lambda x: measure(exe, x), todo)):
                ok = isinstance(res, dict)
                out[item[0]] = {"covers": item[4], **({"events": res} if ok else {"error": res})}
                print(f"  {item[0]}: " + (" ".join(f"{e} {v['ir']:,}" for e, v in res.items()) if ok else res),
                      file=sys.stderr)
    Path(a.out).write_text(json.dumps(out, indent=1, sort_keys=True))
    bad = [n for n, r in out.items() if "error" in r]
    print(f"stresscorpus: {len(out) - len(bad)} measured, {len(bad)} failed{': ' + ', '.join(bad) if bad else ''}")
    return 1 if bad else 0


def cmd_compare(a):
    before, after = (json.loads(Path(p).read_text()) for p in (a.before, a.after))
    rows = []
    for name in sorted(set(before) & set(after)):
        b, f = before[name].get("events", {}), after[name].get("events", {})
        rows += [(f[e]["ir"] / b[e]["ir"] - 1, name, e, b[e]["ir"], f[e]["ir"]) for e in sorted(set(b) & set(f))
                 if b[e]["ir"] and f[e]["ir"] != b[e]["ir"]]
    rows.sort(reverse=True)
    for d, name, e, b, f in rows:
        print(f"{d:+7.1%} {name:34} {e:5} {b:>14,} -> {f:>14,}")
    worse = [r for r in rows if r[0] * 100 > a.worse]
    gone = sorted(set(before) ^ set(after))
    print(f"stresscorpus: {len(rows)} moved, {sum(r[0] < 0 for r in rows)} better, {len(worse)} worse by more than "
          f"{a.worse} %" + (f"; in one file only: {', '.join(gone)}" if gone else ""))
    return 1 if worse else 0


def main(argv=None):
    ap = argparse.ArgumentParser(prog="stresscorpus.py", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list", help="the stress documents and what each covers").set_defaults(fn=cmd_list)
    g = sub.add_parser("gen", help="write the stress documents to DIR")
    g.add_argument("dir")
    g.set_defaults(fn=cmd_gen)
    r = sub.add_parser("run", help="measure the whole corpus under callgrind")
    r.add_argument("out", help="results JSON")
    r.add_argument("--only", help="regex on document names (ex:, pb:, st:)")
    r.add_argument("-j", "--jobs", type=int, default=2)
    r.add_argument("--exe", help="the render binary (default: the tree's harness tier-2 build)")
    r.set_defaults(fn=cmd_run)
    c = sub.add_parser("compare", help="per document and event, Ir before -> after")
    c.add_argument("before")
    c.add_argument("after")
    c.add_argument("--worse", type=float, default=1.0, help="exit 1 when an event grew more than this %% (default 1)")
    c.set_defaults(fn=cmd_compare)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
