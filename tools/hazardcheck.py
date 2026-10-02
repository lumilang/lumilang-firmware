#!/usr/bin/env python3
"""hazardcheck — the hazard-map: code that has burned us on glass before.

`@req <ID>` says what a region implements. `@glass-hazard <ID>` says
something narrower and retrospective: this region shipped or was pushed to a
real board with a bug that every host/QEMU tier ran clean on, and only a
real board caught or confirmed it. REG-6 is the requirement this checker
answers to; read it for the three real cases that motivated it
(`samsung_tv.c`'s `tv_info()`, `plugin_manager.c`'s `fetch_job()`/`tick()`,
UI-18's rotation path) and for the marker grammar in full.

    /* @glass-hazard <ID>: <reason> */
    /* @glass-hazard <ID> prior:#N[,#N...]: <reason> */
    /* @glass-hazard <ID> begin prior:#N[,#N...]: <reason> */
    ...
    /* @glass-hazard end */

`<ID>` is an existing requirement id — the hazard is a fact about code that
already traces somewhere, not a new id per bug. `prior:` is optional and, if
present, is a bare comma-separated list of `#`-prefixed pull request numbers:
every prior attempt that claimed to fix this and did not. Structured so a
tool reads the chain, not prose a person has to go find.

    hazardcheck.py list            every marked hazard: file, line, id,
                                   prior PRs, reason - the hazard-map
    hazardcheck.py check           every marker well-formed: id resolves,
                                   prior: entries are `#`-numbers, every
                                   begin has an end and every end a begin
    hazardcheck.py touched <base>  hazards whose region the diff against
                                   <base> (default origin/main) actually
                                   changes - a visible "this PR touches
                                   known-glass-fragile code" signal
    hazardcheck.py selftest        scratch fixtures, not the real tree;
                                   proves check and touched actually catch
                                   what they claim

WHY REUSE REQTRACE RATHER THAN A SECOND SCANNER: `tools/reqtrace.py` already
walks this tree's `SCAN_DIRS` past every vendored/generated/prose directory
and already loads the register to resolve a requirement id. Re-deriving
either here would be the second copy CLAUDE.md's own "less is more" rule
prices - imported instead. `@glass-hazard` stays a distinct tag read by its
own scanner, not a change to what `@req`/`reqtrace check` do, so this file
can be wrong without reqtrace.py being wrong and vice versa.

Exit status of `check`/`touched`: 0 clean (or, for `touched`, no hazard in
the diff), 1 a problem (or a touched hazard) was found, 2 the question could
not be asked (register failed to load, or `touched`'s git diff failed - a
missing/unfetched base ref is the common case, distinct from "no hazard
found").

@req REG-6
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import deepen  # noqa: E402
import reqtrace  # noqa: E402 - ROOT, scan_roots, scannable, load_register

ROOT = reqtrace.ROOT

# Matches a point marker or a `begin` region's opening line. Group 1: the
# requirement id. Group 2: "begin" or None (point marker). Group 3: the raw
# `prior:` list, comma-separated `#N` tokens, or None. Group 4: the reason,
# trimmed of a trailing C-comment close.
TAG = re.compile(
    r"@glass-hazard\s+([A-Za-z][A-Za-z0-9]*-?\d*)"
    r"(\s+begin)?"
    r"(?:\s+prior:(\S+))?"
    r"\s*:\s*(.*?)\s*(?:\*/\s*)?$"
)
END = re.compile(r"@glass-hazard\s+end\b")


def parse_prior(raw):
    """The `prior:` field's tokens as bare ints, or a string saying what is
    wrong with it. `None` in means no `prior:` was written at all - a
    first-time hazard, not a malformed one; that is `[]`, not an error.
    `raw`, when not None, is TAG's `\\S+` capture - at least one non-blank
    character - so a comma-split token is never itself empty; a malformed
    one (no leading `#`, or blank between two commas) always lands in
    `bad` and is reported below. `nums` empty with `bad` empty as well is
    therefore not reachable - there is no separate "present but empty"
    case to report."""
    if raw is None:
        return [], None
    nums, bad = [], []
    for tok in raw.split(","):
        if re.fullmatch(r"#\d+", tok):
            nums.append(int(tok[1:]))
        else:
            bad.append(tok)
    if bad:
        return nums, f"prior: entries not #<digits>: {', '.join(bad)!r}"
    return nums, None


def _scan_lines(rel, lines):
    """The core per-file scan: every `@glass-hazard` marker in `lines`,
    reported against path `rel`. Returns (hazards, faults) - see
    `scan_hazards` for the shape of each. Factored out so `scan_hazards`
    (disk) and `hazards_at_ref` (a git blob, for `touched`) run the same
    marker-parsing code over two different sources of file content."""
    hazards = []
    faults = []
    open_region = None
    for n, line in enumerate(lines, 1):
        if END.search(line):
            if open_region is None:
                faults.append(f"{rel}:{n}: @glass-hazard end with no "
                              f"matching begin")
            else:
                open_region["end"] = n
                hazards.append(open_region)
                open_region = None
            continue
        m = TAG.search(line)
        if not m:
            continue
        rid, begin, prior_raw, reason = m.groups()
        h = {"id": rid, "file": rel, "line": n, "end": None,
             "prior_raw": prior_raw, "reason": reason}
        if begin:
            if open_region is not None:
                faults.append(
                    f"{rel}:{n}: nested @glass-hazard begin - "
                    f"{open_region['file']}:{open_region['line']} "
                    f"never closed")
            h["kind"] = "region"
            open_region = h
        else:
            h["kind"] = "point"
            hazards.append(h)
    if open_region is not None:
        faults.append(f"{rel}:{open_region['line']}: unterminated "
                      f"@glass-hazard begin (no matching end)")
    return hazards, faults


def scan_hazards(files):
    """Every `@glass-hazard` marker in `files` (an iterable of Path), read
    off disk - the working tree's current content.

    Returns (hazards, faults). A hazard is a dict: id, kind ("point" or
    "region"), file (relative to ROOT), line (start line; for a region, the
    `begin` line), end (line of the matching `end`, region only), prior
    (list of ints), prior_raw (the unparsed field, for check to complain
    about), reason. `faults` collects unterminated/unmatched region markers,
    which are a structural problem independent of any one marker's fields."""
    hazards = []
    faults = []
    for f in files:
        try:
            lines = f.read_text(errors="replace").splitlines()
        except OSError:
            continue
        try:
            rel = f.resolve().relative_to(ROOT)
        except ValueError:
            rel = f  # outside ROOT - selftest's own scratch fixtures
        h, ft = _scan_lines(rel, lines)
        hazards += h
        faults += ft
    return hazards, faults


def hazards_at_ref(ref, relpaths):
    """The same scan as `scan_hazards`, but reading each of `relpaths` at
    git ref `ref` (`git show <ref>:<path>`) rather than off disk. `touched`
    uses this instead of `scan_hazards(tree_files())`: its hunk ranges come
    from `git diff <base>...HEAD`, which is committed-content-relative:
    scanning the working tree's disk content instead would silently
    misalign line numbers whenever the tree has uncommitted edits relative
    to HEAD. A path `git show` cannot resolve (deleted at `ref`) is skipped
    - nothing to scan there."""
    hazards, faults = [], []
    for rel in relpaths:
        r = subprocess.run(["git", "-C", str(ROOT), "show", f"{ref}:{rel}"],
                           capture_output=True, text=True, timeout=60)
        if r.returncode != 0:
            continue
        h, ft = _scan_lines(Path(rel), r.stdout.splitlines())
        hazards += h
        faults += ft
    return hazards, faults


def tree_files():
    """Every file `reqtrace.py` itself would scan for `@req` - the same
    tree, so a hazard marker placed anywhere reqtrace already opens is seen,
    and one placed outside it is exactly as invisible as a stray `@req`
    would be (reqtrace.py's own `stray_markers`).

    Deduplicated by resolved path: `SCAN_DIRS` lists both `panel/main` and
    `panel`, so a file under the first is walked again as part of the
    second - harmless to reqtrace.py's own set-keyed `scan_code` (a
    duplicate hit just overwrites an identical one in the same list), but
    this file's own `check`/`touched` treat every file once, and `list` is
    a report a person reads - a hazard printed twice reads as two hazards."""
    seen = set()
    for base in reqtrace.scan_roots():
        for f in sorted(base.rglob("*")):
            if not reqtrace.scannable(f):
                continue
            rf = f.resolve()
            if rf == Path(__file__).resolve() or rf in seen:
                continue
            seen.add(rf)
            yield f


def format_hazard(h):
    where = f"{h['file']}:{h['line']}" + (f"-{h['end']}" if h["end"] else "")
    prior, err = parse_prior(h["prior_raw"])
    tag = ("prior:" + ",".join(f"#{p}" for p in prior)) if prior else ""
    bits = [h["id"], tag] if tag else [h["id"]]
    return f"{where}  [{' '.join(bits)}]  {h['reason']}"


def cmd_list(a):
    hazards, faults = scan_hazards(tree_files())
    if not hazards:
        print("no @glass-hazard markers in the tree")
        return 0
    by_id = {}
    for h in hazards:
        by_id.setdefault(h["id"], []).append(h)
    for rid in sorted(by_id):
        print(f"{rid}")
        for h in sorted(by_id[rid], key=lambda h: (str(h["file"]), h["line"])):
            print(f"  {format_hazard(h)}")
    for f in faults:
        print(f"warning: {f}", file=sys.stderr)
    return 0


def evaluate(hazards, faults, known_ids):
    """The well-formedness problems in a scanned `(hazards, faults)` pair:
    an id `check` cannot resolve against `known_ids`, a malformed `prior:`,
    or a marker with no reason text - plus `faults` itself (unterminated/
    unmatched regions), passed through unchanged. Shared by `cmd_check` and
    `cmd_selftest`'s fixture checks so selftest proves this exact code, not
    a second copy of it that could silently drift from what `check` does."""
    problems = list(faults)
    for h in hazards:
        where = f"{h['file']}:{h['line']}"
        if h["id"] not in known_ids:
            problems.append(f"{where}: @glass-hazard cites {h['id']!r}, "
                            f"not a requirement in the register")
        _, err = parse_prior(h["prior_raw"])
        if err:
            problems.append(f"{where}: {err}")
        if not h["reason"]:
            problems.append(f"{where}: @glass-hazard with no reason text")
    return problems


def cmd_check(a):
    reqs = reqtrace.load_register()
    if reqtrace.FAULTS:
        for f in reqtrace.FAULTS:
            print(f"hazardcheck: register: {f}", file=sys.stderr)
        return 2
    known_ids = {r["id"] for r in reqs}
    hazards, faults = scan_hazards(tree_files())
    for f in reqtrace.FAULTS:            # scan_roots: a submodule not checked out
        print(f"hazardcheck: tree: {f}", file=sys.stderr)
    if reqtrace.FAULTS:
        return 2
    problems = evaluate(hazards, faults, known_ids)
    if problems:
        for p in problems:
            print(f"FAIL  {p}")
        return 1
    print(f"ok — {len(hazards)} hazard marker(s), all well-formed")
    return 0


def diff_hunks(base, paths=None):
    """{relpath: [(start, end), ...]} of changed line ranges, HEAD-side, of
    each file touched in `git diff <base>...HEAD`. `--unified=0` so each
    hunk is exactly the changed lines, no context to over-count. Returns
    None if the diff itself could not be produced (a base ref this
    checkout never fetched is the common case).

    The `@@ -a,b +c,d @@` header is parsed with a regex rather than a
    diff-parsing library: no such package is vendored in this tree (a
    fresh check, not assumed) and the header's grammar is a stable, tiny
    piece of the unified-diff format `git diff` itself has emitted
    unchanged for decades - the same size/churn tradeoff `plugc.py`'s own
    hand-parsing exception (CLAUDE.md) already accepts for a comparably
    narrow, stable format."""
    deepen.deepen("merge-base", base, "HEAD", root=ROOT)
    cmd = ["git", "-C", str(ROOT), "diff", "--unified=0", f"{base}...HEAD"]
    if paths:
        cmd += ["--"] + [str(p) for p in paths]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    if r.returncode != 0:
        return None
    hunks = {}
    cur = None
    for line in r.stdout.splitlines():
        if line.startswith("+++ "):
            p = line[4:]
            cur = None if p == "/dev/null" else p[2:] if p.startswith("b/") else p
        elif line.startswith("@@ ") and cur:
            m = re.search(r"\+(\d+)(?:,(\d+))?", line)
            if m:
                start = int(m.group(1))
                count = int(m.group(2) or "1")
                if count:  # count 0 means a pure deletion - no new lines to flag
                    hunks.setdefault(cur, []).append((start, start + count - 1))
    return hunks


def overlaps(a_start, a_end, b_start, b_end):
    return a_start <= b_end and b_start <= a_end


def cmd_touched(a):
    hunks = diff_hunks(a.base)
    if hunks is None:
        print(f"hazardcheck: could not diff against {a.base!r} "
              f"(unfetched ref? not a git checkout?)", file=sys.stderr)
        return 2
    # HEAD's committed content, not disk: `hunks`' line numbers are HEAD-
    # relative (from `git diff <base>...HEAD`), so scanning the working
    # tree instead would misalign whenever it holds uncommitted edits.
    # This file itself is excluded exactly as `tree_files()` excludes it:
    # `selftest`'s own scratch-fixture text contains fake `@glass-hazard`
    # markers as string literals, which the same regex would otherwise
    # match as real hazards whenever a diff happens to touch this file.
    self_rel = str(Path(__file__).resolve().relative_to(ROOT))
    hazards, _faults = hazards_at_ref(
        "HEAD", [p for p in hunks.keys() if p != self_rel])
    hit = []
    for h in hazards:
        ranges = hunks.get(str(h["file"]))
        if not ranges:
            continue
        h_end = h["end"] or h["line"]
        for s, e in ranges:
            if overlaps(h["line"], h_end, s, e):
                hit.append(h)
                break
    if not hit:
        print(f"no @glass-hazard region touched relative to {a.base}")
        return 0
    print(f"touches known glass-only hazard(s), relative to {a.base}:")
    for h in hit:
        print(f"  {format_hazard(h)}")
    return 1


# --------------------------------------------------------------- selftest --

def _write(d, name, text):
    p = d / name
    p.write_text(text)
    return p


def _selftest_fixtures(d):
    """The scratch `.c` files `cmd_selftest` proves `check`/`touched` against
    - not the real tree. Returns a dict of name -> Path. Split out of
    `cmd_selftest` itself so that function stays short: this is fixture
    data, not control flow."""
    return {
        # 1. a well-formed point marker, no prior - passes.
        "clean": _write(d, "clean.c",
            "/* @glass-hazard REG-1: a fine, resolvable hazard */\n"
            "int x;\n"),
        # 2. a well-formed marker with a valid prior list - passes.
        "clean_prior": _write(d, "clean_prior.c",
            "/* @glass-hazard REG-1 prior:#302,#411: repeat failure */\n"
            "int y;\n"),
        # 3. an unresolvable requirement id - check must catch it.
        "bad_id": _write(d, "bad_id.c",
            "/* @glass-hazard ZZZ-999: no such requirement */\n"
            "int z;\n"),
        # 4. a malformed prior: list (missing '#') - check must catch it.
        "bad_prior": _write(d, "bad_prior.c",
            "/* @glass-hazard REG-1 prior:302: missing hash */\n"
            "int w;\n"),
        # 5. an unterminated begin region - check must catch it.
        "unterminated": _write(d, "unterminated.c",
            "/* @glass-hazard REG-1 begin: never closed */\n"
            "int v;\n"),
        # 6. a well-formed region, properly closed - passes, and `end`
        #    resolves back to it (region math, not just point math).
        "region": _write(d, "region.c",
            "int before;\n"
            "/* @glass-hazard REG-1 begin prior:#413: a real region */\n"
            "int inside_a;\n"
            "int inside_b;\n"
            "/* @glass-hazard end */\n"
            "int after;\n"),
        # 7. a marker with no reason text - check must catch it.
        "no_reason": _write(d, "no_reason.c",
            "/* @glass-hazard REG-1: */\n"
            "int u;\n"),
    }


def _region_ok(hz, probs):
    """The `region` fixture's own assertion: one region hazard, no
    problems, `begin`/`end` resolved to the right lines, `prior:` parsed.
    A named predicate rather than another inline lambda - this one needs
    more than `hz`/`probs` alone to read cleanly."""
    hits = [h for h in hz if h["kind"] == "region"]
    return (len(hits) == 1 and not probs and hits[0]["line"] == 2 and
            hits[0]["end"] == 5 and
            parse_prior(hits[0]["prior_raw"])[0] == [413])


# (fixture key, description, predicate over (hazards, problems)) for every
# fixture `_selftest_fixtures` builds - one table instead of a repeated
# "check_files, then assert" block per case.
_SELFTEST_CASES = [
    ("clean", "clean point marker passes",
     lambda hz, probs: len(hz) == 1 and not probs),
    ("clean_prior",
     "clean marker with valid prior: list passes and parses both PR numbers",
     lambda hz, probs: len(hz) == 1 and not probs and
                        parse_prior(hz[0]["prior_raw"])[0] == [302, 411]),
    ("bad_id", "unresolvable requirement id is caught",
     lambda hz, probs: any("ZZZ-999" in p for p in probs)),
    ("bad_prior", "malformed prior: (no '#') is caught",
     lambda hz, probs: any("prior:" in p for p in probs)),
    ("unterminated", "unterminated begin region is caught",
     lambda hz, probs: any("unterminated" in p for p in probs)),
    ("region", "closed region resolves begin+end and its prior:", _region_ok),
    ("no_reason", "marker with no reason text is caught",
     lambda hz, probs: any("no reason text" in p for p in probs)),
]


def _selftest_checks(d):
    """(name, passed) for every deliberate control `cmd_selftest` runs
    against the fixtures in `d`. Split out of `cmd_selftest` itself so
    that function stays a thin print loop - this is the actual proof
    that `check`'s failure modes are caught, sharing `evaluate()` with
    `cmd_check` rather than a second copy of its logic."""
    f = _selftest_fixtures(d)
    known_ids = {"REG-1"}

    def check_files(files):
        hazards, faults = scan_hazards(files)
        return hazards, evaluate(hazards, faults, known_ids)

    checks = [(desc, pred(*check_files([f[key]])))
              for key, desc, pred in _SELFTEST_CASES]

    # `touched`'s own overlap math: a hunk inside the region's line range
    # must hit; one entirely outside it must not.
    checks.append(("touched: a hunk inside a region's lines overlaps",
                   overlaps(2, 5, 3, 3)))
    checks.append(("touched: a hunk outside a region's lines does not",
                   not overlaps(2, 5, 20, 21)))

    return checks


def cmd_selftest(a):
    import tempfile
    with tempfile.TemporaryDirectory() as td:
        checks = _selftest_checks(Path(td))

    bad = 0
    for name, ok in checks:
        print(f"  {'ok' if ok else 'FAIL'}  {name}")
        bad += 0 if ok else 1
    if bad:
        print(f"\n{bad} control(s) failed — a pass from `check` means "
              f"nothing until this is green")
        return 1
    print(f"\nok — {len(checks)} deliberate checks, all caught")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd")
    sub.add_parser("list").set_defaults(fn=cmd_list)
    sub.add_parser("check").set_defaults(fn=cmd_check)
    touched = sub.add_parser("touched")
    touched.add_argument("base", nargs="?", default="origin/main")
    touched.set_defaults(fn=cmd_touched)
    sub.add_parser("selftest").set_defaults(fn=cmd_selftest)
    a = ap.parse_args(argv)
    if not getattr(a, "fn", None):
        a.fn = cmd_check
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
