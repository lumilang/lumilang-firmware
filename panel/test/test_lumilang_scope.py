#!/usr/bin/env python3
"""Build and run test_lumilang_scope.c: UI-58's component scopes, LVGL faked.

    python3 panel/test/test_lumilang_scope.py          build and run everything
    python3 panel/test/test_lumilang_scope.py --help   this text

What the C side holds: the scopes of two instances, a nested one and a repeat of
instances, the state keys they resolve, and a refusal equal to the
expander's. Then every `lumilang/fixtures/components_*.lumi.json` and every
example with `components` has its scopes built by lumilang.c and held against
@lumilang/check's lumilangexpand.js: each instance's prefix is the id
the oracle writes its root with, in the same order, its caller's prefix is
the scope the oracle writes the instance in, and each repeat's copies are
numbered 0..total-1. Exits non-zero on any difference.

@req UI-58
"""
import json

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


def compare(tmp, docs):
    bad = []
    for f, want in zip(docs, fc.node(JS, *docs).splitlines()):
        check(f, scopes(tmp / f"{f.name}.scopes"), json.loads(want), bad)
    print(f"scope: {len(DOCS)} document(s), {len(bad)} failed")
    return bad


if __name__ == "__main__":
    tmp = fc.tmpdir("scope-")
    docs = fc.resolved_docs(DOCS, tmp)
    env = {"LUMILANG_FIXTURES": ":".join(map(str, docs)), "LUMILANG_OUT": str(tmp)}
    raise SystemExit(fc.run_then("test_lumilang_scope", __doc__, lambda: compare(tmp, docs), env))
