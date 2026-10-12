#!/usr/bin/env python3
"""Show test_lumilang_templates.py failing at each branch of the component scope resolver.

    python3 panel/test/redcheck_lumilang_scope.py

Evidence for the suite, not part of it (redcheck_lumilang_action.py's shape):
for each branch that decides how a name reads in a component scope, it breaks
panel/main at exactly that line, rebuilds render_harness, runs
test_lumilang_templates.py, test_lumilang_scope.py and test_lumilang_expand.py, records what went red and puts the bytes it read
back, in a `finally`. A branch the suite does not see prints `NOT RED`; a
mutation that does not build prints `BROKEN MUTATION` (it proves the compiler
works, nothing else); either exits non-zero. It will not start unless the
suite is green first. Not in CI: it rewrites source files and takes about
an hour.

@req UI-58
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
MAIN = ROOT / "lumilang" / "engine"
SC, BLD, PROP = MAIN / "lumilang_scope.inc", MAIN / "lumilang_build.inc", MAIN / "lumilang_prop.inc"
HDR, SHP = MAIN / "lumilang_internal.h", MAIN / "lumilang_shapes.inc"

# (label, [(file, old, new), ...]): each resolver branch the plan names, broken where it decides.
MUTATIONS = [
    ("a name's memo is its scope's own", [
        (SC, "        if (e->s == s && e->id == id) return &e->pm;", "        if (e->id == id) return &e->pm;"),
        (SC, "static unsigned lumis_memo_hash(uint16_t s, uint16_t id) { return ((uint32_t) s << 16 | id)",
             "static unsigned lumis_memo_hash(uint16_t s, uint16_t id) { (void) s; return ((uint32_t) 0 << 16 | id)")]),
    ("`/key` reads the document's key", [
        (SC, "    if (*n && **p == '/') { (*p)++; (*n)--; return 0; }",
             "    if (0 && *n && **p == '/') { (*p)++; (*n)--; return 0; }")]),
    ("`.key` reads the item's", [
        (SC, "    return !verb && (local || (*n && **p == '.')) ? 0 : s;", "    return !verb && local ? 0 : s;")]),
    ("a group's names are local only in its own scope", [
        (HDR, "    if (!c->shapes || shapes_scope_of(c->shapes) != LUMIS_INDEX(s)) return false;",
              "    if (!c->shapes || (shapes_scope_of(c->shapes) != LUMIS_INDEX(s) && 0)) return false;")]),
    ("a key takes its scope's prefix", [
        (SC, "    LUMILANG_TRACE_READ(pre, plen, name, len);", "    LUMILANG_TRACE_READ(pre, plen, name, len);\n    plen = 0;")]),
    ("a key reads the device's own value before the server's", [
        (SC, "    return lumiv_ok(v) ? v : lumiv_get_name2(state, pre, plen, name, len);",
             "    (void) v;\n    return lumiv_get_name2(state, pre, plen, name, len);")]),
    ("a definition's names are all in the arena's size", [
        (SC, "* (sc->plen + 6u) + r->bytes + own.bytes;", "* (sc->plen + 6u) + own.bytes;")]),
    ("a param reads the instance's own value", [
        (SC, "    if (o && lumiv_ok(v)) { *in = s[o].caller; *bare = s[o].bare; return v; }",
             "    if (0 && o && lumiv_ok(v)) { *in = s[o].caller; *bare = s[o].bare; return v; }")]),
    ("an unpassed param reads its default", [
        (SC, "    v = lumiv_get_name(lumiv_of(d, s[o].params), p, n);", "    v = lumiv_get_name(lumiv_of(d, s[o].params), p, 0);")]),
    ("a passed param reads in the caller's scope", [
        (SC, "    if (o && lumiv_ok(v)) { *in = s[o].caller; *bare = s[o].bare; return v; }",
             "    if (o && lumiv_ok(v)) { *in = at; *bare = s[o].bare; return v; }")]),
    ("an expression's param name reads its value", [
        (SC, "    if (depth >= LUMIS_EXPR_DEPTH || !lumis_expr_param(c->scopes, c->doc, s, name, len, &pv, pm)) return false;",
             "    if (1 || depth >= LUMIS_EXPR_DEPTH || !lumis_expr_param(c->scopes, c->doc, s, name, len, &pv, pm)) return false;")]),
    ("an unrolled copy counts its own `i` and `total`", [
        (SC, "    if (!s || t->s[s].sub < 0) return false;", "    if (1 || !s || t->s[s].sub < 0) return false;")]),
    ("an id in a copy ends `_<i>`", [
        (SC, "    if (kind == LUMIS_ID && s && t->s[s].sub >= 0",
             "    if (0 && kind == LUMIS_ID && s && t->s[s].sub >= 0")]),
    ("a route end takes its scope's prefix", [
        (BLD, "    if (s && lumiv_scope(v)) {", "    if (0 && s && lumiv_scope(v)) {")]),
    ("an instance's placement overrides its root's", [
        (SC, "    if (!lumis_is_root(t, s, node.h) || !lumis_placement(key)) return lumiv_none();",
             "    if (1 || !lumis_is_root(t, s, node.h) || !lumis_placement(key)) return lumiv_none();")]),
    ("an instance's root takes the instance's id", [
        (BLD, "    if (lumis_is_root(c->scopes, LUMIS_INDEX(node.s), node.h)) {",
              "    if (lumis_is_root(c->scopes, LUMIS_INDEX(node.s), node.h) && 0) {")]),
    ("a patch reads in the entry's scope", [
        (PROP, "    if (s_fp_scope) s_fp_scope[s_n_fp] = binding.s;", "    if (s_fp_scope) s_fp_scope[s_n_fp] = 0;")]),
    ("an ease slot is its scope's", [
        (HDR, "static inline int32_t ease_key(uint16_t s, int32_t i) { return (int32_t) ((uint32_t) s << 4 | ((uint32_t) i & 15u)); }",
              "static inline int32_t ease_key(uint16_t s, int32_t i) { (void) s; return i & 15; }")]),
    ("a repeat of instances unrolls into copies", [
        (BLD, "    uint16_t at = LUMIS_INDEX(rep.s), copy = lumis_copy(c->scopes, rep.h, at, 0);",
              "    uint16_t at = LUMIS_INDEX(rep.s), copy = lumis_copy(c->scopes, rep.h, at, 0) && 0;")]),
    ("a repeat's count is clamped to 16", [
        (HDR, "    return clampi(lumiv_int(lumiv_get(node, LUMIK_COUNT), 0), 0, LUMILANG_REPEAT_MAX_COUNT);",
              "    return clampi(lumiv_int(lumiv_get(node, LUMIK_COUNT), 0), 0, LUMILANG_REPEAT_MAX_COUNT + 1);")]),
    ("a repeat's count is read as an integer", [
        (HDR, "    return clampi(lumiv_int(lumiv_get(node, LUMIK_COUNT), 0), 0, LUMILANG_REPEAT_MAX_COUNT);",
              "    return clampi(lumiv_get(node, LUMIK_COUNT).h ? 1 : 0, 0, LUMILANG_REPEAT_MAX_COUNT);")]),
    ("a class memo is per scope", [
        (PROP, "+ ((int32_t) node.s << 8);", "+ ((int32_t) node.s << 8) * 0;")]),
    ("a param in a `class` array reads its value", [
        (PROP, "    ref = lumiv_val(ref);", "    (void) 0;")]),
    ("a list keeps the scope it was built in", [
        (BLD, "    vt->fs = tmpl.s;", "    vt->fs = 0;")]),
    ("a line ticks in its scope", [
        (BLD, "    ld->repeat_binding.s = c->fs;", "    ld->repeat_binding.s = 0;")]),
    ("a group re-reads its shapes in its scope", [
        (SHP, "    lumiv_t node = lumiv_at_scope(g->doc, sh->node, g->scope);", "    lumiv_t node = lumiv_at_scope(g->doc, sh->node, 0);")]),
    ("a param resolves where it is read", [
        (SC, "    for (int hop = 0; t && hop < XP_DEPTH && !(v.s & LUMIS_BARE) && lumis_is_param_ref(v); hop++) {",
             "    for (int hop = 0; t && hop < 0 && !(v.s & LUMIS_BARE) && lumis_is_param_ref(v); hop++) {")]),
]

FILES = sorted({path for _, edits in MUTATIONS for path, _, _ in edits})
ORIGINAL = {p: p.read_text() for p in FILES}


def run():
    subprocess.run([sys.executable, str(ROOT / "lumilang" / "render_harness" / "build.py")],
                   cwd=ROOT, capture_output=True)
    out, err, rc = "", "", 0
    for test in ("test_lumilang_templates.py", "test_lumilang_scope.py", "test_lumilang_expand.py"):
        p = subprocess.run([sys.executable, str(ROOT / "panel" / "test" / test)], cwd=ROOT, capture_output=True, text=True)
        out, err, rc = out + p.stdout, err + p.stderr, rc or p.returncode
    return rc, out, err


def restore():
    for path, text in ORIGINAL.items():
        if path.read_text() != text:
            path.write_text(text)


def break_it(edits):
    """One mutation's edits, or why it could not be applied: a site that matches twice is no known line."""
    for path, old, new in edits:
        src = path.read_text()
        if src.count(old) != 1:
            return f"the mutation site is not unique in {path.name} ({src.count(old)} matches)"
        path.write_text(src.replace(old, new))
    return None


def report(label, rc, out, err, seen):
    """What one broken line proved, and True if it proved nothing (not red, or never built)."""
    if "check(s)," not in out:
        tail = (err.strip() or out.strip() or "(no output)").splitlines()[-1]
        print(f"!! BROKEN MUTATION  {label}\n   it did not build, so nothing was observed:\n   {tail}\n")
        return True
    fails = [x.strip() for x in out.splitlines() if x.strip().startswith("FAIL")]
    if rc == 0:
        print(f"!! NOT RED  {label}\n")
        return True
    print(f"RED  {label} ({len(fails)} check(s))")
    for x in fails[:3]:
        print(f"     {x}")
    seen.update(x.split(": ", 1)[-1] for x in fails)
    return False


def main():
    rc, out, err = run()
    if rc:
        print("the suite is not green before any mutation; stopping")
        print(out[-2000:], err[-2000:])
        return 2
    bad, seen = 0, set()
    for label, edits in MUTATIONS:
        why = break_it(edits)
        if why:
            print(f"!! {label}: {why} - the evidence would be wrong\n")
            bad += 1
        elif report(label, *run(), seen):
            bad += 1
        restore()
    rc, out, err = run()
    print(f"green again: {'yes' if rc == 0 else 'NO'}; {len(seen)} distinct check(s) seen failing")
    if bad:
        print(f"{bad} mutation(s) proved nothing")
    return 1 if bad or rc else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        restore()
