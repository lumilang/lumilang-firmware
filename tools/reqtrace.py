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

This tree is several projects, not one, and a constraint binds some of them
and not others. `requirements.yml` names the projects once and every
requirement says which it binds, so "what is this project actually under?" is
a question with an answer instead of a reading exercise.

Commands:
    check            every requirement traced, every marker resolvable,
                     every reference between requirements resolvable, every
                     requirement naming projects that exist, and obsolete
                     requirements reported with what still uses them
    show   <ID>      one requirement with its code regions
    impact <ID>      what to revisit if this requirement is retired
    cost             measured penalties, per requirement
    map              the whole matrix
    projects         the projects, and where they couple
    project <name>   one project's whole constraint set
    driver <name>    one driver, and every requirement serving it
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
             "mcp", "plugin-labs", "k8s/esp32-lab", ".claude/skills", "android",
             "benchmarks"]
# .claude/skills is here for the same reason k8s/esp32-lab is: a skill is not
# documentation about the code, it is the procedure the code is built by, and
# the plugin skill's redact.py and compare.py implement PLAB-7's recording,
# PLAB-9's mock and BIZ-4's redaction as much as any .c does. They carried
# @req markers into a directory the scan never opened, which reads as
# "requirement satisfied" to a person and as nothing at all to the check.
# android/ is here for the same reason again: it compiles panel/main's own
# sources against Bionic, so a requirement it satisfies is satisfied by code
# in this tree, not by a description of it.
# k8s/esp32-lab/ is where the esp32-lab project's code actually lives - the
# registry has said so all along - but it sat outside the scan, so a
# requirement whose implementation is a manifest could never be traced to it.
# benchmarks/ is here for the same reason once more, and it is the clearest
# case of it: a benchmark record is not documentation about a measurement, it
# is the measurement - the artefact MEA-1 requires to exist, and the thing a
# requirement's figure is supposed to point at. Left outside the scan its
# markers were invisible and MEA-1 could only ever trace to the checker, never
# to a record the checker passed.
# .js is here for one reason: the flashing page is the only capability in
# this tree whose implementation is a string constant and whose test is a
# JavaScript file, and leaving both outside the trace meant WEB-2 pointed
# at the generator and at nothing that checks it.
SCAN_EXT = {".c", ".h", ".py", ".sh", ".yml", ".js"}


def scannable(f):
    """A file the trace opens: a known source extension, or an extensionless
    file that starts with a shebang.

    The second half is for programs whose name IS their command name.
    k8s/esp32-lab/bin/labctl is a shell program that lives on PATH as `labctl`;
    calling it labctl.sh so a suffix test would notice it would be a lie about
    how it is invoked. On the extension rule alone its five @req markers were
    opened by nothing, and PLAB-15 traced to the manifests labctl renders but
    never to labctl."""
    if not f.is_file():
        return False
    if f.suffix:
        return f.suffix in SCAN_EXT
    try:
        with f.open("rb") as fh:
            return fh.read(2) == b"#!"
    except OSError:
        return False

# The vocabulary requirements.yml documents in its header. A status outside
# this set is a typo, and a typo silently exempts a requirement from checking.
STATUSES = ("done", "next", "open", "gap", "parked", "obsolete")

# Same argument as STATUSES: a kind outside this set is a typo, and two of
# them had drifted into being statuses in disguise (`kind: parked`).
KINDS = ("constraint", "capability", "budget")

# `projects: all` binds every project in the registry. Written out rather than
# implied by an empty field, because binding everything is a claim.
ALL = "all"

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


def load_block(name):
    """A top-level `name:` registry -> {entry: {field: text}}.

    Same deliberately small reader as the register itself. The block sits
    between `name:` at column zero and the next key at column zero, each entry
    is a name at two spaces, and its fields are at four with continuations
    further in. Both `projects:` and `drivers:` are this shape."""
    out, cur, key, inside = {}, None, None, False
    for raw in REG.read_text().splitlines():
        if raw.startswith("#"):
            continue
        if raw and not raw[0].isspace():
            if raw.rstrip() == f"{name}:":
                inside = True
                continue
            if inside:
                break                       # the next top-level key ends it
            continue
        if not inside or not raw.strip():
            continue
        m = re.match(r"  ([A-Za-z][\w-]*):\s*$", raw)
        if m:
            cur, key = {}, None
            out[m.group(1)] = cur
            continue
        if cur is None:
            continue
        m = re.match(r"    (\w+):\s*(.*)$", raw)
        if m:
            key = m.group(1)
            cur[key] = m.group(2).strip()
        elif key:
            cur[key] = f"{cur[key]} {raw.strip()}".strip()
    return out


def load_projects():
    return load_block("projects")


def load_drivers():
    """The guiding ideas the products grow towards. Deliberately not held to
    the well-formedness bar the requirements are - a driver rewritten until it
    reads like an acceptance criterion is no longer a driver."""
    return load_block("drivers")


def serves_of(req):
    v = req.get("serves")
    if isinstance(v, str):
        return {v} if v else set()
    return set(v or ())


def projects_of(req, registry):
    """Which projects a requirement binds. `all` is expanded here so every
    caller sees a set of real names and none of them has to know the keyword."""
    v = req.get("projects")
    if v == ALL:
        return set(registry)
    if isinstance(v, str):
        return {v} if v else set()
    return set(v or ())


def scan_code():
    """Every @req marker in the tree -> {req_id: [(path, line, kind, text)]}"""
    hits = {}
    for d in SCAN_DIRS:
        base = ROOT / d
        if not base.exists():
            continue
        for f in sorted(base.rglob("*")):
            if not scannable(f):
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
        if not scannable(f):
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

    report(f"kind outside the documented vocabulary "
           f"({', '.join(KINDS)}):",
           [f"{r['id']:<8} kind: {r.get('kind', '(missing)')}"
            for r in reqs if r.get("kind") not in KINDS])

    # --- which project is this a constraint on?
    #
    # The register is several codebases sharing one file, and before this
    # field existed nothing recorded which of them a given requirement bound.
    # A new project therefore inherited everything or nothing depending on who
    # was reading it, and neither answer was written down anywhere it could be
    # disagreed with. These three checks are what stop the field rotting back
    # into that: it cannot be omitted, it cannot name a project that does not
    # exist, and a project nothing binds is surfaced rather than left to be
    # noticed.
    registry = load_projects()
    report("the projects registry is missing or empty "
           "(requirements.yml needs a `projects:` block):",
           ["requirements.yml has no projects: block"] if not registry else [])
    report("projects registered without saying what they are or where "
           "their code lives:",
           [f"{n:<12} missing: {', '.join(k for k in ('is', 'code') if not v.get(k))}"
            for n, v in sorted(registry.items())
            if not (v.get("is") and v.get("code"))])

    report("requirements that do not say which project they bind:",
           [f"{r['id']:<8} {r.get('title', '')}" for r in reqs
            if not projects_of(r, registry)])

    unknown = []
    for r in reqs:
        for name in sorted(projects_of(r, registry) - set(registry)):
            unknown.append(f"{r['id']:<8} projects: {name} — no such project")
    report("requirements naming a project the registry does not define:",
           unknown)

    bound = set()
    for r in reqs:
        bound |= projects_of(r, registry) & set(registry)
    report("projects no requirement binds — either the project is undescribed "
           "or the registry entry is stale:",
           [f"{n:<12} {registry[n].get('is', '')[:60]}"
            for n in sorted(set(registry) - bound)])

    # --- and why does any of it exist?
    #
    # Drivers are the other half of the same question. `projects` says what a
    # requirement binds; `serves` says what it is for. The relation is many to
    # many in both directions, so this is a loose field on purpose: a
    # requirement may serve no driver, and a driver may be served by nothing
    # yet and still be worth keeping. What must not happen is a `serves:`
    # naming something that is not in the register, because then the relation
    # silently stops being readable in the direction that matters.
    drivers = load_drivers()
    unknown_d = []
    for r in reqs:
        for name in sorted(serves_of(r) - set(drivers)):
            unknown_d.append(f"{r['id']:<8} serves: {name} — no such driver")
    report("requirements naming a driver the register does not define:",
           unknown_d)

    served = set()
    for r in reqs:
        served |= serves_of(r) & set(drivers)
    unserved = sorted(set(drivers) - served)
    if unserved:
        print(("\n" if bad else "")
              + "drivers nothing serves yet — not a defect, a driver may "
                "shape something later:")
        for n in unserved:
            print(f"  {n:<18} {drivers[n].get('is', '')[:58]}")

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


def cmd_projects(reqs, hits, _):
    """The projects, and the edges that cross between them — a dependency
    leaving a project is where two of them are coupled, and those are the
    edges that make a change in one land in another."""
    registry = load_projects()
    of = {r["id"]: projects_of(r, registry) for r in reqs}

    for name in sorted(registry):
        rows = [r for r in reqs if name in of[r["id"]]]
        done = sum(1 for r in rows if r.get("status") == "done")
        binds_all = [r["id"] for r in rows if r.get("projects") == ALL]
        print(f"\n=== {name}  ({done}/{len(rows)} done) ===")
        print(f"  {registry[name].get('is', '')}")
        print(f"  code: {registry[name].get('code', '')}")
        for r in rows:
            shared = sorted(of[r["id"]] - {name})
            tail = ("   (binds every project)" if r.get("projects") == ALL
                    else f"   (also {', '.join(shared)})" if shared else "")
            print(f"  {r['id']:<8} {r.get('status','?'):<9} "
                  f"{r.get('title','')}{tail}")
        if binds_all:
            print(f"  binds every project: {', '.join(binds_all)}")
        crossing = []
        for r in rows:
            for d in (r.get("depends_on") or []):
                if d in of and name not in of[d]:
                    crossing.append(f"{r['id']} -> {d} ({'/'.join(sorted(of[d]))})")
        if crossing:
            print(f"  couples out to: {', '.join(crossing)}")


def cmd_driver(reqs, hits, a):
    """One driver, and everything serving it. The register already answers
    "what did this constraint put in the tree"; this answers "and why is the
    constraint there", which is the same question one level up."""
    drivers = load_drivers()
    if a.name not in drivers:
        print(f"no such driver: {a.name}\n"
              f"registered: {', '.join(sorted(drivers))}")
        return 2
    print(f"{a.name}\n  {drivers[a.name].get('is', '')}\n")
    rows = [r for r in reqs if a.name in serves_of(r)]
    if not rows:
        print("  nothing serves this yet.")
        return 0
    for r in rows:
        also = sorted(serves_of(r) - {a.name})
        print(f"  {r['id']:<8} {r.get('status','?'):<9} {r.get('title','')}")
        if also:
            print(f"           also serves: {', '.join(also)}")
    return 0


def cmd_project(reqs, hits, a):
    """One project's whole constraint set — the point of the exercise, because
    "these constraints apply to that project" is only true if somebody can ask
    for the list and read it."""
    registry = load_projects()
    if a.name not in registry:
        print(f"no such project: {a.name}\n"
              f"registered: {', '.join(sorted(registry))}")
        return 2
    of = {r["id"]: projects_of(r, registry) for r in reqs}
    rows = [r for r in reqs if a.name in of[r["id"]]]

    print(f"{a.name} — {registry[a.name].get('is', '')}")
    print(f"code: {registry[a.name].get('code', '')}")
    print(f"\n{len(rows)} requirement(s) bind this project.\n")
    for r in rows:
        n = len(hits.get(r["id"], []))
        scope = ("every project" if r.get("projects") == ALL
                 else "shared with " + ", ".join(sorted(of[r["id"]] - {a.name}))
                 if len(of[r["id"]]) > 1 else "this project only")
        print(f"  {r['id']:<8} {r.get('status','?'):<9} {r.get('kind','?'):<11} "
              f"{r.get('title','')}")
        print(f"           {scope}; {n} traced site(s)")

    outside = []
    for r in rows:
        for d in (r.get("depends_on") or []):
            if d in of and a.name not in of[d]:
                outside.append(f"{r['id']} depends on {d} "
                               f"({'/'.join(sorted(of[d]))})")
    if outside:
        print("\nwhat this project rests on from outside it:")
        for line in outside:
            print(f"  {line}")
    return 0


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
    sub.add_parser("projects", help="the projects, and where they couple"
                   ).set_defaults(fn=cmd_projects)
    s = sub.add_parser("driver", help="one driver, and what serves it")
    s.add_argument("name")
    s.set_defaults(fn=cmd_driver)
    s = sub.add_parser("project", help="one project's whole constraint set")
    s.add_argument("name")
    s.set_defaults(fn=cmd_project)
    s = sub.add_parser("show"); s.add_argument("id"); s.set_defaults(fn=cmd_show)
    s = sub.add_parser("impact"); s.add_argument("id"); s.set_defaults(fn=cmd_impact)
    a = p.parse_args()
    sys.exit(a.fn(load_register(), scan_code(), a) or 0)


if __name__ == "__main__":
    main()
