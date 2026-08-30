#!/usr/bin/env python3
"""
reqtrace — keep the code and the requirements pointing at each other.

The register (`requirements.yml`) is the source of truth for the shape of the
software. Code carries `@req <ID>` markers back to it:

    /* @req ID */                     one function or declaration
    /* @req ID begin */ ... /* @req end */    an explicit region

Two directions matter, and the second is the one that is usually missing:

  forward   given a requirement, what does it demand?      -> show
  backward  given a requirement, what did it put here?     -> impact

`impact` is what makes a requirement retractable. When a constraint stops
being true, it names every region that exists only because of it, so the code
can shrink back instead of accreting.

Commands:
    check            every requirement traced, every marker resolvable
    show   <ID>      one requirement with its code regions
    impact <ID>      what to revisit if this requirement is retired
    cost             measured penalties, per requirement
    map              the whole matrix
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
REG = ROOT / "requirements.yml"
SCAN_DIRS = ["waveshare-ui/main", "ui-client/main", "waveshare-ui/tools",
             "ui-client/tools", "lumilang", "tools", "probe/main", "netconsole", "netscout/netscout",
             ".github/workflows"]
SCAN_EXT = {".c", ".h", ".py", ".sh", ".yml"}

MARK_ONE = re.compile(r"@req\s+([A-Z]+-?\d*)\s*(?:\*/|$|#)")
MARK_BEGIN = re.compile(r"@req\s+([A-Z]+-?\d*)\s+begin")
MARK_END = re.compile(r"@req\s+end")


# --- a deliberately small YAML reader: the register's shape is fixed, and a
# --- dependency here would be one more thing to install in every environment.
def load_register():
    reqs, cur, key, buf = [], None, None, []

    def flush():
        nonlocal key, buf
        if cur is not None and key and buf:
            cur[key] = " ".join(x.strip() for x in buf).strip()
        key, buf = None, []

    for raw in REG.read_text().splitlines():
        if not raw.strip() or raw.lstrip().startswith("#"):
            continue
        if raw.startswith("  - id:"):
            flush()
            cur = {"id": raw.split(":", 1)[1].strip()}
            reqs.append(cur)
            continue
        if cur is None:
            continue
        m = re.match(r"    (\w+):\s*(.*)$", raw)
        if m:
            flush()
            k, v = m.group(1), m.group(2).strip()
            if v in (">", "|"):
                key = k
            elif v.startswith("{"):
                cur[k] = dict(
                    (p.split(":")[0].strip(), p.split(":")[1].strip())
                    for p in v.strip("{}").split(",") if ":" in p)
            elif v.startswith("["):
                cur[k] = [x.strip() for x in v.strip("[]").split(",") if x.strip()]
            elif v:
                cur[k] = v
            else:
                cur[k] = []
        elif raw.startswith("      - ") and isinstance(cur.get(list(cur)[-1]), list):
            cur[list(cur)[-1]].append(raw.split("- ", 1)[1].strip().strip('"'))
        elif key:
            buf.append(raw)
    flush()
    return reqs


def scan_code():
    """Every @req marker in the tree -> {req_id: [(path, line, kind, text)]}"""
    hits = {}
    for d in SCAN_DIRS:
        base = ROOT / d
        if not base.exists():
            continue
        for f in sorted(base.rglob("*")):
            if f.suffix not in SCAN_EXT or not f.is_file():
                continue
            if f.resolve() == Path(__file__).resolve():
                continue          # the scanner must not trace its own examples
            lines = f.read_text(errors="replace").splitlines()
            open_at = None
            for n, line in enumerate(lines, 1):
                if MARK_END.search(line) and open_at:
                    rid, start = open_at
                    hits.setdefault(rid, []).append(
                        (f.relative_to(ROOT), start, "region", f"lines {start}-{n}"))
                    open_at = None
                    continue
                mb = MARK_BEGIN.search(line)
                if mb:
                    open_at = (mb.group(1), n)
                    continue
                mo = MARK_ONE.search(line)
                if mo:
                    ctx = next((l.strip() for l in lines[n:n + 3] if l.strip()), "")
                    hits.setdefault(mo.group(1), []).append(
                        (f.relative_to(ROOT), n, "point", ctx[:64]))
            if open_at:
                print(f"warning: unterminated @req {open_at[0]} region in "
                      f"{f.relative_to(ROOT)}:{open_at[1]}", file=sys.stderr)
    return hits


def cmd_check(reqs, hits, _):
    ids = {r["id"] for r in reqs}
    bad = 0

    unknown = sorted(set(hits) - ids)
    if unknown:
        bad += 1
        print("markers pointing at requirements that do not exist:")
        for u in unknown:
            for p, n, _k, _t in hits[u]:
                print(f"  {p}:{n}  @req {u}")

    untraced = [r for r in reqs
                if r["id"] not in hits
                and r.get("status") in ("done", "gap")]
    if untraced:
        bad += 1
        print("\nrequirements claimed implemented but not traceable to any code:")
        for r in untraced:
            print(f"  {r['id']:<8} {r.get('title', '')}")

    vague = [r for r in reqs if not r.get("accepts")]
    if vague:
        bad += 1
        print("\nrequirements with no acceptance criteria (not reconstructible):")
        for r in vague:
            print(f"  {r['id']:<8} {r.get('title', '')}")

    if not bad:
        print(f"ok — {len(reqs)} requirements, {sum(len(v) for v in hits.values())} "
              f"markers, all resolvable")
    return 1 if bad else 0


def find(reqs, rid):
    for r in reqs:
        if r["id"] == rid:
            return r
    sys.exit(f"reqtrace: no requirement {rid!r}")


def cmd_show(reqs, hits, a):
    r = find(reqs, a.id)
    print(f"{r['id']}  {r.get('title', '')}   [{r.get('status', '?')}]")
    if r.get("need"):
        print("\n  need")
        for line in wrap(r["need"]):
            print(f"    {line}")
    if r.get("accepts"):
        print("\n  accepted when")
        for acc in r["accepts"]:
            print(f"    - {acc}")
    if r.get("depends_on"):
        print(f"\n  depends on   {', '.join(r['depends_on'])}")
    if r.get("costs"):
        print("\n  measured cost")
        for k, v in r["costs"].items():
            print(f"    {k:<22} {v}")
    print("\n  in the code")
    for p, n, kind, text in hits.get(r["id"], []):
        print(f"    {str(p) + ':' + str(n):<38} {text}")
    if r["id"] not in hits:
        print("    (nothing yet)")


def cmd_impact(reqs, hits, a):
    r = find(reqs, a.id)
    dependents = [x["id"] for x in reqs if a.id in (x.get("depends_on") or [])]
    regions = hits.get(a.id, [])

    print(f"If {r['id']} ({r.get('title', '')}) is retired:\n")
    print(f"  {len(regions)} code region(s) exist only to satisfy it —")
    for p, n, kind, text in regions:
        print(f"    {str(p) + ':' + str(n):<38} {text}")
    if not regions:
        print("    (none traced — either not built, or not annotated)")
    if dependents:
        print(f"\n  {len(dependents)} requirement(s) depend on it and would need "
              f"re-examining:")
        for d in dependents:
            print(f"    {d:<8} {find(reqs, d).get('title', '')}")
    if r.get("costs"):
        print("\n  reclaimed:")
        for k, v in r["costs"].items():
            print(f"    {k:<22} {v}")


def cmd_cost(reqs, _hits, __):
    rows = [r for r in reqs if r.get("costs")]
    print(f"{'ID':<8} {'REQUIREMENT':<38} MEASURED PENALTY")
    for r in rows:
        costs = "  ".join(f"{k}={v}" for k, v in r["costs"].items())
        print(f"{r['id']:<8} {r.get('title', '')[:38]:<38} {costs}")


def cmd_map(reqs, hits, _):
    print(f"{'ID':<8} {'STATUS':<8} {'SITES':>5}  REQUIREMENT")
    for r in reqs:
        n = len(hits.get(r["id"], []))
        flag = " " if n or r.get("status") in ("open", "parked") else "!"
        print(f"{r['id']:<8} {r.get('status', '?'):<8} {n:>5}{flag} {r.get('title', '')}")


def cmd_graphs(reqs, hits, _):
    """Group requirements by their project graph, and surface the edges that
    cross from one graph into another — those are where the projects couple."""
    by = {}
    of = {}
    for r in reqs:
        g = r.get("graph", "ungrouped")
        by.setdefault(g, []).append(r)
        of[r["id"]] = g

    order = ["lumilang", "firmware", "server", "lab", "delivery", "network", "parked"]
    graphs = [g for g in order if g in by] + [g for g in by if g not in order]

    for g in graphs:
        rows = by[g]
        done = sum(1 for r in rows if r.get("status") == "done")
        print(f"\n=== {g}  ({done}/{len(rows)} done) ===")
        for r in rows:
            n = len(hits.get(r["id"], []))
            print(f"  {r['id']:<8} {r.get('status','?'):<9} {r.get('title','')}")
        # edges leaving this graph
        crossing = []
        for r in rows:
            for d in (r.get("depends_on") or []):
                if of.get(d) and of[d] != g:
                    crossing.append(f"{r['id']} -> {d} ({of[d]})")
        if crossing:
            print(f"  couples to: {', '.join(crossing)}")


def wrap(text, width=72):
    words, line, out = text.split(), "", []
    for w in words:
        if len(line) + len(w) + 1 > width:
            out.append(line)
            line = w
        else:
            line = f"{line} {w}".strip()
    if line:
        out.append(line)
    return out


def main():
    p = argparse.ArgumentParser(prog="reqtrace", description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("check").set_defaults(fn=cmd_check)
    sub.add_parser("cost").set_defaults(fn=cmd_cost)
    sub.add_parser("map").set_defaults(fn=cmd_map)
    sub.add_parser("graphs").set_defaults(fn=cmd_graphs)
    s = sub.add_parser("show"); s.add_argument("id"); s.set_defaults(fn=cmd_show)
    s = sub.add_parser("impact"); s.add_argument("id"); s.set_defaults(fn=cmd_impact)
    a = p.parse_args()
    sys.exit(a.fn(load_register(), scan_code(), a) or 0)


if __name__ == "__main__":
    main()
