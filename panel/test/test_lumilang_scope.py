#!/usr/bin/env python3
"""Build and run test_lumilang_scope.c: UI-58's component scopes, on the records build.

    python3 panel/test/test_lumilang_scope.py          build and run everything
    python3 panel/test/test_lumilang_scope.py --help   this text

What the C side holds: the scopes of two instances, a nested one and a repeat of
instances, the state keys they resolve, and a refusal equal to the
expander's. Then every `lumilang/fixtures/components_*.lumi.json` and every
example with `components` has its scopes built by lumilang.c and held against
@lumilang/check's lumilangexpand.js: each instance's prefix is the id
the oracle writes its root with, in the same order, its caller's prefix is
the scope the oracle writes the instance in, and each repeat's copies are
numbered 0..total-1, and the written-out document's JSON depth is the one
lumilangcheck's jsonDepth() counts. Every document in the tree has its widget
depth counted by lumilang.c's cost_walk() as lumilangcheck's widgetDepth() does
(DEV-21). Exits non-zero on any difference. Three counts in the source, a
line each: the files that name a component scope, the places that read a
state name, and the one call that puts a scope's prefix on a name.

@req UI-58 @req UI-79 @req UI-82 @req DEV-21
"""
import json
import re
import subprocess

import lumilang_cc as fc

DOCS = sorted((fc.ROOT / "lumilang" / "fixtures").glob("components_*.lumi.json")) + fc.example_docs()
# Each instance root the oracle wrote, in order: its id, and the scope of the node it sits in.
JS = fc.EXPAND_JS + """for (const f of process.argv.slice(1)) {
  const { origin } = expand(JSON.parse(fs.readFileSync(f)), core);
  const up = (ep) => { const i = ep.lastIndexOf("/"); return i > 0 && /^\\d+$/.test(ep.slice(i + 1)) ? ep.slice(0, i) : null; };
  const out = [];
  for (const [ep, o] of origin) if (o.use) out.push([o.instance, up(ep) === null ? "" : (origin.get(up(ep))?.instance ?? "")]);
  console.log(JSON.stringify(out));
}
"""
DEPTH_JS = fc.EXPAND_JS + """import { jsonDepth } from "@lumilang/check";
for (const f of process.argv.slice(1)) {
  const d = JSON.parse(fs.readFileSync(f));
  console.log(d.components ? jsonDepth(expand(d, core).doc) : 1);   // lumis_build() walks only a document with components
}
"""
WIDGET_JS = """import fs from "node:fs";
import { LUMILANG_MAX_DEPTH, widgetDepth } from "@lumilang/check";
for (const f of process.argv.slice(1)) console.log(Math.min(widgetDepth(JSON.parse(fs.readFileSync(f))), LUMILANG_MAX_DEPTH + 1));
"""
# Every document in the tree but the research corpora, wrong on purpose; one that `use`s a library is DOCS' own (fc.example_docs()) or a fixture refusing one.
TREE = sorted(f for p in subprocess.run(["git", "ls-files", "*.lumi.json", ":!:research/"], cwd=fc.ROOT, check=True,
                                        stdout=subprocess.PIPE, text=True).stdout.split()
              if "use" not in json.loads((f := fc.ROOT / p).read_text()))


MAIN = fc.ROOT / "lumilang" / "engine"
SCOPE_FILES = 12  # UI-79: was 13; 12 since the owned scope table moved from lumilang.c into lumilang_document.inc (CI-31), where it is held; lower it, never raise it
STATE_READERS = 5  # UI-82: lumis_state's call sites (lumis_state_num is one, a shapes group's key check one); the one resolver
NAMES_SCOPE = re.compile(r"lumilang_scopes_t|scopes_s\b|->scopes|\.scopes|s_scopes_owned|LUMIS_BARE|LUMIS_INDEX|\bfs_[a-z_0-9]+\(")
SOURCES = sorted(p for p in MAIN.glob("lumilang*") if p.suffix in (".c", ".inc", ".h") and p.name != "lumilang_msgs.h")


DEFN = re.compile(r"(LUMILANG_HOT )?static")   # a definition, LUMILANG_HOT (lumilang_internal.h) or not


def call_sites(pattern):
    """Each source file's calls of a function, not its definition or declaration."""
    rx = re.compile(pattern)
    return {p.name: n for p in SOURCES if (n := sum(1 for ln in p.read_text().splitlines()
                                                     if rx.search(ln) and not DEFN.match(ln)))}


def counts():
    """UI-79 and UI-82, a line each: files naming a component scope, readers of a state name, the prefixed read."""
    files = [p.name for p in SOURCES if NAMES_SCOPE.search(p.read_text())]
    readers = call_sites(r"\blumis_state\(")
    prefixed = call_sites(r"\blumiv_get_name2\(")
    held = [(len(files) <= SCOPE_FILES, f"{len(files)} file(s) name a component scope (at most {SCOPE_FILES})", files),
            (sum(readers.values()) <= STATE_READERS, f"{sum(readers.values())} lumis_state call(s) (at most {STATE_READERS})",
             readers),
            (prefixed == {"lumilang_scope.inc": 1}, "a scope's prefix is put on a name by one call, in lumilang_scope.inc", prefixed)]
    for ok, claim, found in held:
        print(f"  {'ok  ' if ok else 'FAIL'}  {claim}{'' if ok else f': {found}'}")
    return [claim for ok, claim, _ in held if not ok]


def scopes(path):
    """test_lumilang_scope.c's dump: (kind, caller, sub, total, depth, prefix) per scope, from index 1."""
    rows = [None]
    for ln in path.read_text().splitlines():
        kind, caller, sub, total, depth, *pre = ln.split(" ")
        rows.append((kind, int(caller), int(sub), int(total), int(depth), pre[0] if pre else ""))
    return rows


def copies_numbered(rows):
    """Each repeat's copies are 0..total-1, once per enclosing copy of it."""
    copies = {}
    for r in rows[1:]:
        if r[0] == "C":
            copies.setdefault((r[1], r[3]), []).append(r[2])
    ok = all(sorted(v) == sorted(list(range(t)) * (len(v) // t)) for (_, t), v in copies.items() if t)
    return ok, sum(len(v) for v in copies.values())


def check(f, rows, want, bad):
    """One document's scopes against the oracle's instances."""
    inst = [r for r in rows[1:] if r[0] == "I"]
    ids = [(r[5][:-1], rows[r[1]][5][:-1] if r[1] else "") for r in inst]
    same = ids == [tuple(w) for w in want]
    numbered, n_copies = copies_numbered(rows)
    ok = same and numbered and all(r[4] <= 8 and len(r[5]) < 96 for r in rows[1:])
    print(f"  {'ok  ' if ok else 'FAIL'}  {f.name}: {len(inst)} instance(s), {n_copies} cop(ies) equal lumilangexpand.js")
    if not ok:
        bad.append(f.name)
    if not same:
        print(f"        lumilang.c   {ids}\n        oracle    {want}")


def depths(tmp, docs, bad):
    """lumilang.c's walk reaches the depth lumilangcheck refuses past LUMINODE_MAX_DEPTH at, on every document. @req DEV-21"""
    got = [(tmp / f"{i}.depth").read_text().split() for i in range(len(docs))]
    differ = [(f.name, c[0], j) for f, c, j in zip(docs, got, fc.node(DEPTH_JS, *docs).split()) if c[0] != j]
    widget = [(f.name, c[1], j) for f, c, j in zip(docs, got, fc.node(WIDGET_JS, *docs).split()) if c[1] != j]
    print(f"  {'ok  ' if not widget else 'FAIL'}  {len(docs)} document(s): cost_walk()'s widget depth is lumilangcheck's widgetDepth(){widget or ''}")
    if widget:
        bad.append("widget depth")
    print(f"  {'ok  ' if not differ else 'FAIL'}  {len(docs)} document(s): lumilang.c's written-out depth is lumilangcheck's jsonDepth(){differ or ''}")
    if differ:
        bad.append("depth")


def compare(tmp, docs):
    bad = []
    scoped = docs[:len(DOCS)]
    for f, want in zip(scoped, fc.node(JS, *scoped).splitlines()):
        check(f, scopes(tmp / f"{f.name}.scopes"), json.loads(want), bad)
    depths(tmp, docs, bad)
    bad += counts()
    print(f"scope: {len(DOCS)} document(s), {len(bad)} failed")
    return bad


if __name__ == "__main__":
    tmp = fc.tmpdir("scope-")
    docs = fc.resolved_docs(DOCS + [f for f in TREE if f not in DOCS], tmp)
    env = {"LUMILANG_FIXTURES": ":".join(map(str, docs)), "LUMILANG_OUT": str(tmp)}
    raise SystemExit(fc.run_then("test_lumilang_scope", __doc__, lambda: compare(tmp, docs), env, records=True))
