#!/usr/bin/env python3
"""Random component documents, each rendered as instances and written out.

    python3 panel/test/fuzz_templates.py [--runs N] [--seed S] [--record] [--no-pixels]

Generates N documents (default 300) from seeds S..S+N-1 (default: from the
clock, printed first) plus every document kept in panel/test/fuzz_templates_seeds/:
components with params of every kind (number, string, `$`, `expr`, null, a
class name, a nav target, one passed on), nesting three deep, a repeat of
instances, shapes groups, expressions over params, `/k` and `.k`, taps that
emit, `set` and `nav`, ids, routes and drags. @lumilang/check's
lumilangexpand.js writes each out; a state gives every key the written-out copy
reads a value. The engine's host/test/test_lumilang_templates.c, built with ASan and UBSan, then holds
template and written out to the same widgets, bound properties, ease slots,
state reads, patch, ids and verbs, drags, taps and node ceiling, and
render_harness to the same pixels at 320x240. A document's state is drawn from
its own seed. `--record` keeps each failing document in the seeds directory with
the state it failed under (`seedN.state.json`), to be replayed on every later run.

@req UI-58 @req UI-76
"""
import argparse
import json
import random
import re
import subprocess
import sys
import time
from pathlib import Path

from lumilang_cc import EXPAND_JS, ROOT, case_file, node, run, tmpdir
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import lumilangvalues as fv  # noqa: E402

SEEDS = ROOT / "panel" / "test" / "fuzz_templates_seeds"
TEMPLATES_TEST = ROOT / "lumilang-engine" / "host" / "test" / "test_lumilang_templates.c"   # moved to the engine with its driver
RENDER = ROOT / "lumilang" / "render_harness" / "build"
KEYS = ["v", "w", "n", "lvl", "g"]
EXPAND = EXPAND_JS + """import { check } from "@lumilang/check";
const [out, ...docs] = process.argv.slice(1);
docs.forEach((f, i) => {
  const doc = JSON.parse(fs.readFileSync(f));
  const x = expand(doc, core);
  fs.writeFileSync(`${out}/${i}.wide.json`, x && !x.tooBig ? JSON.stringify(x.doc) : "");
  fs.writeFileSync(`${out}/${i}.ok`, check(doc).some((p) => p.severity === "error") ? "0" : "1");
});
"""


class Gen:
    """One document from one seed; a param has a kind and lands only where that kind is legal."""

    KINDS = ("num", "word", "cls", "bind", "expr")

    def __init__(self, seed):
        self.r = random.Random(seed)
        self.n_id = 0

    def pick(self, *xs):
        return self.r.choice(xs)

    def uid(self, stem):
        self.n_id += 1
        return f"{stem}{self.n_id}"

    def use(self, params, *kinds):
        """`{"param": p}` for a param of one of `kinds`, or None."""
        ps = [p for p, k in params.items() if k in kinds]
        return {"param": self.pick(*ps)} if ps else None

    def value(self, kind, params):
        k = self.pick(*KEYS)
        passed = self.use(params, kind)
        if passed and self.r.random() < 0.4:
            return passed
        return {"num": self.r.randint(0, 9), "word": self.pick("go", "hi", "ha_widgets"),   # not a value: a table by kind
                "cls": self.pick("lit", "dim"), "bind": fv.read(k),
                "expr": fv.calc(f"{k} * 2 + 1")}[kind]

    def name(self, params):
        return self.pick(*(KEYS + [p for p, k in params.items() if k in ("num", "bind", "expr")]))

    def expr(self, params):
        a, b = self.name(params), self.name(params)
        return self.pick(f"{a} + {b}", f"{a} * 3 - 1", f"min({a}, 9) + i", f"/g + {a}", f"{a} > 4 ? 20 : 10")

    def pick_param(self, params, *kinds):
        return self.use(params, *kinds) if self.r.random() < 0.5 else None

    def action(self, params):
        k = self.pick(*KEYS)
        nav = self.use(params, "word")
        opts = ["go", "/all", {"emit": "hit"}, {"set": {k: fv.calc(f"{k} + 1")}, "emit": "bump"}]
        return self.pick(*opts, *([{"nav": nav}] if nav else []), *([self.use(params, "word")] if nav else []))

    def eased(self, key):
        """A bar's own value: the key, or its `$` with an `ease`, which a value string does not carry (FMT-29)."""
        return {"$": key, "ease": {}} if self.r.random() < 0.3 else fv.read(key)

    def leaf(self, params):
        t = self.pick("box", "label", "button", "bar")
        n = {"type": t}
        if self.r.random() < 0.6:
            n["id"] = self.uid("n")
        if t == "label":
            n["text"] = self.pick_param(params, "word", "bind") or self.pick("hi", fv.read(self.pick(*KEYS)))
        elif t == "button":
            n.update(text="b", on={"tap": self.action(params)})
            n.setdefault("id", self.uid("b"))
        elif t == "bar":
            n["value"] = self.pick_param(params, "bind") or self.eased(self.pick(*KEYS))
        else:
            n["width"] = self.pick_param(params, "num") or self.pick(20, fv.calc(self.expr(params)))
            n["height"] = self.r.randint(8, 24)
            n["class"] = self.pick_param(params, "cls") or self.pick("lit", ["lit", fv.pick(fv.calc(f"{self.name(params)} > 4"), "", "dim")])
            if self.r.random() < 0.3:
                n["hidden"] = fv.calc(f"{self.name(params)} > 6")
        return n

    def special(self, params):
        k = self.pick(*KEYS)
        kind = self.pick("drag", "route", "repeat", "shapes", "each")
        if kind == "drag":
            return {"type": "box", "id": self.uid("d"), "width": 60, "height": 16, "class": "lit",
                    "drag": {"x": {"set": k, "min": 0, "max": self.pick_param(params, "num") or 10, "step": 1}},
                    "on": {"drag-end": f"{k}.set"}}
        if kind == "route":
            a, b = self.uid("a"), self.uid("z")
            return {"type": "box", "width": 80, "height": 30, "children": [
                {"type": "line", "id": self.uid("w"), "route": {"from": a, "to": b}},
                {"type": "box", "id": a, "class": "lit", "width": 6, "height": 6, "at": {"x": 10, "y": 50}},
                {"type": "box", "id": b, "class": "lit", "width": 6, "height": 6, "at": {"x": 90, "y": 50}}]}
        if kind == "repeat":
            return {"type": "repeat", "count": self.r.randint(1, 3),
                    "children": [{"type": "box", "class": "lit", "height": 6,
                                  "width": fv.calc(f"i * 5 + {self.name(params)}")}]}
        if kind == "shapes":
            return {"type": "shapes", "width": 40, "height": 30, "binding": {"t": fv.calc(f"{self.name(params)} * 5")},
                    "children": [{"type": "box", "width": 6, "height": 6, "class": "lit",
                                  "at": {"x": fv.calc("t"), "y": 50}}]}
        return {"type": "col", "id": self.uid("l"), "each": {"$": "items"},
                "children": [{"type": "label", "text": fv.read(".name")}]}

    def instance(self, comps, params):
        name = self.pick(*comps)
        inst = {"type": name, "id": self.uid("i")}
        for p, kind in self.defs[name]["kinds"].items():
            if self.r.random() < 0.6:
                inst[p] = self.value(kind, params)
        if self.r.random() < 0.3:
            inst["width"] = self.pick(60, "fill")
        if self.r.random() < 0.2:
            inst["hidden"] = fv.read(self.pick(*KEYS), eq=1)
        return inst

    def kids(self, depth, params, comps):
        out = []
        for _ in range(self.r.randint(1, 3)):
            x = self.r.random()
            if comps and x < 0.3:
                out.append(self.instance(comps, params))
            elif comps and x < 0.4:
                out.append({"type": "repeat", "count": self.r.randint(1, 3), "children": [self.instance(comps, params)]})
            elif x < 0.55:
                out.append(self.special(params))
            elif depth < 2 and x < 0.65:
                out.append({"type": self.pick("row", "col"), "gap": 2, "children": self.kids(depth + 1, params, comps)})
            else:
                out.append(self.leaf(params))
        return out

    def doc(self):
        names = [f"k{i}" for i in range(self.r.randint(1, 3))]
        self.defs = {}
        for i in reversed(range(len(names))):   # a definition uses only later ones: no recursion
            kinds = {f"p{j}": self.pick(*self.KINDS) for j in range(self.r.randint(1, 3))}
            self.defs[names[i]] = {"kinds": kinds, "params": {p: self.value(k, {}) for p, k in kinds.items()},
                                   "root": {"type": "col", "gap": 2, "width": 120,
                                            "children": self.kids(1, kinds, names[i + 1:])}}
        comps = {n: {"params": d["params"], "root": d["root"]} for n, d in self.defs.items()}
        for c in comps.values():   # its own `lit` shadows the document's in its body, UI-69
            if self.r.random() < 0.5:
                c["classes"] = {"lit": {"background-color": self.pick("surface-2", "surface-3")}}
        return {"lumilang": 1, "id": "fuzz",
                "classes": {"lit": {"background-color": "accent"}, "dim": {"background-color": "surface-3"}},
                "components": comps,
                "root": {"type": "row", "width": "fill", "height": "fill", "gap": 2,
                         "children": [self.instance(names, {}) for _ in range(self.r.randint(1, 3))]
                         + [{"type": "repeat", "count": 2, "children": [self.instance(names, {})]}]}}


def state_of(wide, seed):
    """A value for every key the written-out copy reads: `$` keys and expression names."""
    r = random.Random(seed ^ 0x5EED)
    st = {}
    def walk(v, key=None):
        if isinstance(v, dict):
            for k, x in v.items():
                walk(x, k)
        elif isinstance(v, list):
            for x in v:
                walk(x, key)
        elif isinstance(v, str) and key in ("$", "set"):
            if not v.startswith("."):
                st[v] = [{"name": "a"}, {"name": "b"}] if v.endswith("items") else r.randint(0, 9)
        elif isinstance(v, str) and key == "expr":
            for nm in re.findall(r"[A-Za-z_][A-Za-z0-9_.]*", v):
                if nm not in ("i", "total", "tick", "min", "max", "clamp", "floor", "rand"):
                    st.setdefault(nm, r.randint(0, 9))
    walk(wide)
    return st


def kept_state(doc):
    """Where the state a kept document failed under sits: beside it, as seedN.state.json."""
    return doc.with_name(doc.name.replace(".lumi.json", ".state.json"))


def write_cases(tmp, docs):
    """The LUMILANG_CASES lines, (template, written out, state) for each document lumilangcheck accepts, and each state."""
    lines, cases, states = [], [], {}
    for i, d in enumerate(docs):
        wide = tmp / f"{i}.wide.json"
        if not wide.read_text():
            continue   # the oracle refuses it too big: lumis_build() refuses alike (test_lumilang_scope)
        kept = kept_state(d)
        state = (json.loads(kept.read_text()) if kept.exists()
                 else state_of(json.loads(wide.read_text()), int(re.sub(r"\D", "", d.name) or 0)))
        s0, s1 = tmp / f"{i}.s0.json", tmp / f"{i}.s1.json"
        states[d] = s0
        s0.write_text(json.dumps(state))
        s1.write_text(json.dumps({key: (value + 1 if isinstance(value, int) else value) for key, value in state.items()}))
        # One lumilangcheck refuses (a scoped name past its limits, which the device now accepts)
        # is held only to itself: still run, under ASan, never compared.
        held = (tmp / f"{i}.ok").read_text() == "1"
        lines.append(f"{d}|{wide if held else d}|{s0}|{s1}")
        if held:
            cases.append((d, wide, s0))
    case_file(tmp, lines)
    return lines, cases, states


def differ(tmp, d, wide, s0):
    """Whether template and written out draw different pixels at 320x240, or refuse unalike."""
    shots = []
    for binary, doc, png in ((RENDER / "render_harness", d, tmp / "a.png"),
                             (RENDER / "render_harness", wide, tmp / "b.png")):
        r = subprocess.run([str(binary), "--doc", str(doc), "--state", str(s0), "--size", "320x240", "--out", str(png)],
                           capture_output=True)
        shots.append((r.returncode, png.read_bytes() if r.returncode == 0 else b""))
    return shots[0] != shots[1]


def record_failures(bad, states):
    """Each failing document, with the state it failed under, into the seeds directory."""
    SEEDS.mkdir(exist_ok=True)
    for d in bad:
        (SEEDS / d.name).write_text(d.read_text())
        kept_state(SEEDS / d.name).write_text(states[d].read_text())


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--runs", type=int, default=300)
    ap.add_argument("--seed", type=int, default=None)
    ap.add_argument("--record", action="store_true", help="keep each failing document, with the state it failed under, in the seeds directory")
    ap.add_argument("--no-pixels", action="store_true", help="skip the render_harness comparison")
    a = ap.parse_args()
    base = a.seed if a.seed is not None else int(time.time())
    print(f"fuzz_templates: seeds {base}..{base + a.runs - 1}, plus {len(list(SEEDS.glob('*.lumi.json')))} kept")
    tmp = tmpdir("fuzz-")
    docs = sorted(SEEDS.glob("*.lumi.json"))
    for i in range(a.runs):
        p = tmp / f"seed{base + i}.lumi.json"
        p.write_text(json.dumps(Gen(base + i).doc()))
        docs.append(p)
    node(EXPAND, tmp, *docs)
    lines, cases, states = write_cases(tmp, docs)
    rc = run("test_lumilang_templates", __doc__, {"LUMILANG_CASES": str(tmp / "cases"), "LUMILANG_FAILED": str(tmp / "failed")},
             cflags=("-DLUMILANG_READ_TRACE", "-fsanitize=address,undefined",
                     "-fno-omit-frame-pointer", "-fno-sanitize-recover=all", "-g"), records=True, source=TEMPLATES_TEST)
    pix = {d for d, wide, s0 in ([] if a.no_pixels else cases) if differ(tmp, d, wide, s0)}
    for d in sorted(pix):
        print(f"  FAIL  {d.name}: template and written out draw different pixels at 320x240")
    failed = tmp / "failed"
    bad = pix | ({Path(x) for x in failed.read_text().split()} if failed.exists() else set())
    if a.record:
        record_failures(bad, states)
    print(f"fuzz_templates: {len(lines)} document(s), {len(cases)} lumilangcheck accepts compared, pixels "
          f"{'skipped' if a.no_pixels else f'{len(pix)} differ'}, the C checks {'failed' if rc else 'passed'}")
    for d in sorted(bad):
        print(f"  failing: {d.name}")
    return int(bool(rc or bad))


if __name__ == "__main__":
    sys.exit(main())
