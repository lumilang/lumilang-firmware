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
    check            every requirement traced, every marker resolvable,
                     every reference between requirements resolvable, and
                     obsolete requirements reported with what still uses them
    show   <ID>      one requirement with its code regions
    impact <ID>      what to revisit if this requirement is retired
    cost             measured penalties, per requirement
    map              the whole matrix
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
REG = ROOT / "requirements.yml"
SCAN_DIRS = ["panel/main", "panel", "plugin", "plugin-host", "waveshare-ui/main", "ui-client/main", "waveshare-ui/tools",
             "ui-client/tools", "lumilang", "tools", "probe/main", "netconsole", "netscout/netscout",
             "netscout/tests", "boards", ".github/workflows", "probe/test",
             "mcp"]
# .js is here for one reason: the flashing page is the only capability in
# this tree whose implementation is a string constant and whose test is a
# JavaScript file, and leaving both outside the trace meant WEB-2 pointed
# at the generator and at nothing that checks it.
SCAN_EXT = {".c", ".h", ".py", ".sh", ".yml", ".js"}

# The vocabulary requirements.yml documents in its header. A status outside
# this set is a typo, and a typo silently exempts a requirement from checking.
STATUSES = ("done", "next", "open", "gap", "parked", "obsolete")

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
                    # Skip over any further markers: stacked @req lines used to
                    # quote each other as "the code this requirement put here",
                    # which made `impact` name the wrong requirement's line.
                    ctx = next((l.strip() for l in lines[n:n + 5]
                                if l.strip() and "@req" not in l), "")
                    hits.setdefault(mo.group(1), []).append(
                        (f.relative_to(ROOT), n, "point", ctx[:64]))
            if open_at:
                print(f"warning: unterminated @req {open_at[0]} region in "
                      f"{f.relative_to(ROOT)}:{open_at[1]}", file=sys.stderr)
    return hits


def stray_markers():
    """Markers in tracked files that `scan_code` never opens.

    SCAN_DIRS is an allowlist, so a marker written anywhere else is invisible:
    the requirement looks untraced and the code looks unconstrained. Best
    effort — needs git, and stays quiet without it."""
    try:
        r = subprocess.run(["git", "-C", str(ROOT), "ls-files"],
                           capture_output=True, text=True, timeout=30)
        if r.returncode != 0:
            return []
    except (OSError, subprocess.SubprocessError):
        return []
    scanned = tuple(d + "/" for d in SCAN_DIRS)
    out = []
    for rel in r.stdout.splitlines():
        if not rel or rel.startswith(scanned) or rel == "requirements.yml":
            continue
        f = ROOT / rel
        if f.suffix not in SCAN_EXT or not f.is_file():
            continue
        for n, line in enumerate(f.read_text(errors="replace").splitlines(), 1):
            m = MARK_ONE.search(line) or MARK_BEGIN.search(line)
            if m:
                out.append((rel, n, m.group(1)))
    return out


def cmd_check(reqs, hits, _):
    ids = {r["id"] for r in reqs}
    bad = 0

    def report(heading, rows):
        nonlocal bad
        if not rows:
            return
        bad += 1
        print(("\n" if bad > 1 else "") + heading)
        for row in rows:
            print(f"  {row}")

    seen, dupes = set(), []
    for r in reqs:
        if r["id"] in seen:
            dupes.append(f"{r['id']:<8} defined more than once — "
                         f"only the first is ever found")
        seen.add(r["id"])
    report("the same id is used twice:", dupes)

    report("markers pointing at requirements that do not exist:",
           [f"{p}:{n}  @req {u}"
            for u in sorted(set(hits) - ids) for p, n, _k, _t in hits[u]])

    report("markers in files the scan never opens (add the directory to "
           "SCAN_DIRS):",
           [f"{rel}:{n}  @req {rid}" for rel, n, rid in stray_markers()])

    report("requirements claimed implemented but not traceable to any code:",
           [f"{r['id']:<8} {r.get('title', '')}" for r in reqs
            if r["id"] not in hits and r.get("status") in ("done", "gap")])

    report("requirements with no acceptance criteria (not reconstructible):",
           [f"{r['id']:<8} {r.get('title', '')}"
            for r in reqs if not r.get("accepts")])

    # The register's own links were never checked — only code -> requirement
    # was. A superseded_by that resolves to nothing breaks the retirement path.
    dangling = []
    for r in reqs:
        for field, target in ([("superseded_by", r["superseded_by"])]
                              if r.get("superseded_by") else []) + \
                             [("depends_on", d) for d in (r.get("depends_on") or [])]:
            if target not in ids:
                dangling.append(f"{r['id']:<8} {field}: {target} — no such requirement")
    report("references between requirements that resolve to nothing:", dangling)

    report(f"status outside the documented vocabulary "
           f"({', '.join(STATUSES)}):",
           [f"{r['id']:<8} status: {r.get('status', '(missing)')}"
            for r in reqs if r.get("status") not in STATUSES])

    # Not a failure: an obsolete requirement keeping its markers is how the
    # removal backlog is recorded. It just has to be visible.
    retiring = [r for r in reqs
                if r.get("status") == "obsolete" and hits.get(r["id"])]
    if retiring:
        print(("\n" if bad else "")
              + "obsolete, still shaping the code — the removal backlog:")
        for r in retiring:
            print(f"  {r['id']:<8} {len(hits[r['id']]):>2} traced site(s), "
                  f"superseded by {r.get('superseded_by', '(nothing named)')}"
                  f"   — reqtrace impact {r['id']}")
            live = [x["id"] for x in reqs
                    if r["id"] in (x.get("depends_on") or [])
                    and x.get("status") != "obsolete"]
            if live:
                print(f"           still depended on by {', '.join(live)}")

    if not bad:
        print(f"{chr(10) if retiring else ''}ok — {len(reqs)} requirements, "
              f"{sum(len(v) for v in hits.values())} markers, all resolvable")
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
    if r.get("superseded_by"):
        print(f"  superseded by {r['superseded_by']}")
    if r.get("issue"):
        print(f"  issue        #{r['issue']}")
    if r.get("note"):
        print("\n  note")
        for line in wrap(r["note"]):
            print(f"    {line}")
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
    if r.get("superseded_by"):
        print(f"  superseded by {r['superseded_by']} — "
              f"the sites below are what is left to remove\n")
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
    """`!` marks a row where the status and the code disagree — the only rows
    worth looking at. `next` with no code is the expected state, not a defect;
    `obsolete` with code is the removal backlog and gets its own mark."""
    print(f"{'ID':<8} {'STATUS':<8} {'SITES':>5}  REQUIREMENT")
    for r in reqs:
        n = len(hits.get(r["id"], []))
        st = r.get("status")
        if st == "obsolete" and n:
            flag = "-"
        elif st in ("done", "gap") and not n:
            flag = "!"
        elif st in ("next", "parked") and n:
            flag = "!"
        else:
            flag = " "
        print(f"{r['id']:<8} {r.get('status', '?'):<8} {n:>5}{flag} {r.get('title', '')}")
    print("\n  !  status and code disagree     "
          "-  obsolete but still in the code (reqtrace impact)")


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
