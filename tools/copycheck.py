#!/usr/bin/env python3
"""copycheck — duplicate code, held to what's already known.

    python3 tools/copycheck.py check                against the committed baseline
    python3 tools/copycheck.py list [--min-lines N]  current duplicates, ranked by size
    python3 tools/copycheck.py record                rewrite the baseline (a diff)
    python3 tools/copycheck.py selftest              build scratch fixtures and
                                                       prove each bucket is caught

WHY THIS EXISTS, why jscpd over a hand-rolled matcher or PMD CPD, and the
reasoning behind the thresholds below, with the sample that chose them:
requirements/CI-10.md. This docstring stays to what that entry does not
carry: implementation.

DETECTION is jscpd (`tools/package.json` pins 5.2.0; `npm ci --prefix
tools` restores it), a mature clone detector wrapped rather than
reimplemented - its own `--baseline`/`--update-baseline` mark each
duplicate pair `isNew` against a committed fingerprint file, and that IS
the ratchet. What this file adds: which files in THIS repository are in
scope, thresholds tuned against CI-10.md's two real cases rather than
jscpd's own defaults (which find neither), diffing a fresh scan against
the baseline into this family's check/record/selftest shape, and printing
findings in reviewdog's `-efm='%f:%l:%c: %m'`.

THRESHOLDS: -l 5 -k 50 (minimum 5 lines, minimum 50 tokens), jscpd's own
defaults. A sample of 60 detections at the old -l 2 -k 8 found 0 in 12
meaningful there and 7 in 12 at 6 lines / 70 tokens (CI-10.md has the table).
The price is the 2-line guard clause that motivated the old bar.

THE BASELINE, tools/copy-baseline.txt, is one `hash<TAB>count` line per
fingerprint, sorted, nothing else, so that `.gitattributes`' `merge=union`
yields a valid file whatever two branches did. A reader takes the largest
count for a hash, `check` ignores a fingerprint no longer found, `record`
rewrites the whole file from an empty scan (deterministic). jscpd itself
reads and writes JSON; that is only ever a scratch file.

COMMENTS ARE SKIPPED (--skip-comments / --mode weak): jscpd's default
tokenises comment text along with code, and at -k 8 -l 2 that means three
lines of ordinary prose clear the bar. Measured on PR #527 (2026-09-12,
~/research/copycheck-counts-comments.md): a 14-line comment explaining one
identifier produced four new duplicate pairs, and all four counterpart
locations were themselves inside unrelated comments, no pair sharing a line
of code. A five-file sample found 56% of all flagged clones were
comment-only (98 of 176). This trades away catching a copy-pasted
explanation for not taxing every PR that writes one, in a tree whose own
doctrine is that comments carry the why - see that report for the other two
options weighed and why they lose to the mature tool doing this natively.

SCOPE: every `.c`/`.h`/`.inc`/`.py`/`.yaml`/`.yml` file `git ls-files`
tracks, except `requirements/`/`research/` (prose, not code), the files in
SKIP_FILES below (which says why) and `complexcheck.SKIP`'s
vendored/generated directories, imported rather than retyped. `.inc` needs
`--formats-exts` - jscpd's `c-header` format ships
without it by default, confirmed by running jscpd on a `.inc` file with
and without the mapping (the same gap `complexcheck.py` already records
for lizard, same file split, #215).

WHAT THIS DOES NOT CATCH: near-duplicates - renamed identifiers, reordered
statements, a reworded comment. jscpd's exact (Type-1) token match is
right for CI-10.md's two verbatim-paste cases and was never asked to do
more; the limit is not hypothetical, either - of `lumilang/uicheck.py`'s four
pasted copies of one guard clause, three are byte-identical and paired by
this check, and the fourth renames a loop variable and is invisible to it.
That same sensitivity is also the cheapest real fix for a coincidental
match: a token-identical accident stops matching the moment either side's
identifiers or shape change even slightly, with no meaning lost.

FIXING IS THE DEFAULT WHEN `check` FINDS SOMETHING NEW. `record` is the
exception, not a second, equally-priced option - written down here after
PR #781 (2026-09-21) recorded ~75 new pairs behind one blanket sentence,
because nothing said recording needed to cost more than fixing did.

  - Fix unless refactoring would make the code WORSE - hiding a
    correspondence that has to stay visible (two passes that must walk one
    structure in the same order because one sizes an allocation the other
    fills), not merely because a fix costs more effort than a `record`
    does. Effort is not a reason.
  - A recorded reason names the actual constraint, specifically. "For
    reviewability" alone is not a reason; "these two must stay in lockstep
    because X sizes what Y allocates" is.
  - One pair's reasoning never covers another. Every recorded finding gets
    its own independently-checked justification - citing an already-
    legitimate pair to wave off an unrelated one is the exact failure #781
    made.
  - Duplication crossing unrelated subsystems (rendering code matching
    probe code, a check script matching an unrelated one) is presumed
    coincidental, not architectural. Fix it - a rename or a small
    restructure on your own side is usually enough, per the paragraph
    above - rather than recording it, absent a specific named reason the
    two sides are actually meant to agree.

Exit status of `check`: 0 clean, 1 a new duplicate pair not in the
baseline, 2 no baseline yet or jscpd not installed (`record` / `npm ci
--prefix tools` fix each - refusing rather than reporting a pass that
didn't measure anything).

@req CI-10
"""

import argparse
import json
import re
import subprocess
import sys
import tempfile
from contextlib import contextmanager
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
import complexcheck  # noqa: E402  - complexcheck.SKIP is the authority on
                      # which vendored/generated dirs are not this tree's
                      # problem to fix; reqsplit.py's `import reqtrace` and
                      # mkstore.py's `import plugc` are this repo's existing
                      # precedent for importing a sibling tools/*.py module
                      # as the authority on a fact, rather than retyping it.

BASELINE = ROOT / "tools" / "copy-baseline.txt"
JSCPD_BIN = ROOT / "tools" / "node_modules" / ".bin" / "jscpd"

SCOPE_EXTS = (".c", ".h", ".inc", ".py", ".yaml", ".yml")

# complexcheck.SKIP (imported above) plus the two prose trees this
# repository's comment-density sweep already excluded - code, not comments,
# so they don't belong in complexcheck.SKIP itself.
SKIP = complexcheck.SKIP + ("requirements/", "research/", "boards/experimental/")   # generated: one skeleton per board

# Excluded per file because jscpd's yaml tokenizer matches key STRUCTURE, not
# values: records behind one skeleton duplicate each other with no paste
# (`requirements.yml` BIZ-4 pairs with CI-4, no word in common), and a file
# of identical lines proves nothing. The register is also edited constantly
# (256 commits in 90 days), a child register under `include:` likewise. The
# pinmap table is the same shape: 14 of 20 yaml detections in CI-10.md's
# sample, 103 of 427 fingerprints. k8s manifests and `build.yml` stay in:
# they embed shell scripts, and a pasted script is what CI-10 is for.
SKIP_FILES = ("requirements.yml", "boards/reference/corpus.yaml", "boards/reference/boards/", "boards/documents.yaml")   # link records; a trailing slash skips the directory

MIN_LINES = 5
MIN_TOKENS = 50
FORMATS = "c,c-header,python,yaml"
FORMATS_EXTS = "c-header:h,inc"


def _skipped(s, path_with_slash):
    """Whether `s` (a SKIP entry, always ending in "/") occurs in
    `path_with_slash` at a real path-segment boundary - i.e. immediately
    after a "/" - rather than as a bare substring. `s in path_with_slash`
    alone (complexcheck.py's own SKIP-matching shape, unchanged there)
    would also match `research/` inside `unresearch/foo.py`; every match
    position is checked here rather than only the first, since a later "/"
    boundary can still be a real hit after an earlier false one."""
    start = 0
    while True:
        idx = path_with_slash.find(s, start)
        if idx == -1:
            return False
        if idx == 0 or path_with_slash[idx - 1] == "/":
            return True
        start = idx + 1


def _in_scope(relpath):
    if relpath.startswith(SKIP_FILES):
        return False
    p = "/" + relpath
    return relpath.endswith(SCOPE_EXTS) and not any(_skipped(s, p) for s in SKIP)


def tracked_files(root):
    """Every scoped path `root` tracks, sorted - `git ls-files`, the same
    discovery mechanism complexcheck.py and doccheck.py already use."""
    out = subprocess.run(["git", "-C", str(root), "ls-files"],
                          capture_output=True, text=True, check=True).stdout.split()
    return sorted(f for f in out if _in_scope(f))


def _jscpd_bin():
    if not JSCPD_BIN.exists():
        sys.exit("copycheck: jscpd is not installed (npm ci --prefix tools). "
                 "Refusing rather than reporting a pass it did not measure.")
    return str(JSCPD_BIN)


def _run(root, files, out_dir, baseline=None, update_baseline=False):
    """Run jscpd over `files` (relative to `root`); the JSON report, parsed.

    `--workers 1` is load-bearing, not a performance knob: jscpd's default
    is "auto", sized off the running machine's core count, and which of
    several occurrences sharing one fingerprint gets recorded as the
    baseline's "first" varies with how many workers raced to find it -
    confirmed directly: a tinylab (16 cores) and this CI's `ubuntu` runner
    (500m CPU, ci-runners/ubuntu-runner.yml) produced two different clone
    pairings, and therefore two different `record`s, for the identical
    committed tree. One worker makes the scan (and so the baseline it
    produces) reproducible regardless of which machine runs it."""
    cmd = [_jscpd_bin(), "--format", FORMATS, "--formats-exts", FORMATS_EXTS,
           "-k", str(MIN_TOKENS), "-l", str(MIN_LINES), "--workers", "1",
           "--skip-comments", "--absolute",  # else names are relative to the first input, or bare basenames (#686)
           "--reporters", "json", "-o", str(out_dir), "--silent"]
    if baseline is not None:
        cmd += ["--baseline", str(baseline)]
    if update_baseline:
        cmd += ["--update-baseline"]
    cmd += [str(root / f) for f in files]
    r = subprocess.run(cmd, cwd=root, capture_output=True, text=True)
    report_path = Path(out_dir) / "jscpd-report.json"
    if not report_path.exists():
        sys.exit("copycheck: jscpd failed (%d): %s"
                  % (r.returncode, (r.stderr or r.stdout).strip()))
    return json.loads(report_path.read_text())


def read_baseline(path):
    """{hash: count} from the text baseline; {} if absent. The largest count
    wins for a hash listed twice, which is what a union merge leaves behind."""
    fp = {}
    if Path(path).exists():
        for n, line in enumerate(Path(path).read_text().splitlines(), 1):
            if not line.strip():
                continue
            h, _, c = line.partition("\t")
            if not re.fullmatch(r"[0-9a-f]+", h) or not c.isdigit():
                sys.exit("copycheck: %s:%d is not `hash<TAB>count`: %r" % (path, n, line))
            fp[h] = max(fp.get(h, 0), int(c))
    return fp


def write_baseline(path, fp):
    Path(path).write_text("".join("%s\t%d\n" % (h, fp[h]) for h in sorted(fp)))


def _scan(root, files, fp):
    """One jscpd run against baseline `fp` ({hash: count}), kept in a scratch
    JSON file that is also where jscpd writes the updated one. Returns
    (report, updated {hash: count})."""
    with tempfile.TemporaryDirectory() as tmp:
        scratch = Path(tmp) / "baseline.json"
        scratch.write_text(json.dumps({"version": 1, "fingerprints": fp}))
        report = _run(root, files, Path(tmp) / "report", baseline=scratch,
                       update_baseline=True)
        return report, json.loads(scratch.read_text())["fingerprints"]


def _rel(root, files, name):
    """jscpd's absolute `name` -> the input path in `files` it names; refuses any other."""
    p = Path(name)
    rel = p.resolve().relative_to(Path(root).resolve()).as_posix() if p.is_absolute() else name
    if rel not in files:
        sys.exit("copycheck: jscpd reported %s, none of the files it was given" % name)
    return rel


def _pair(root, files, d):
    return " <-> ".join("%s:%d" % (_rel(root, files, d[k]["name"]), d[k]["startLoc"]["line"])
                        for k in ("firstFile", "secondFile"))


def _diff_against_baseline(root, files, baseline_path):
    """Scan, comparing against `baseline_path` and never mutating it. Returns
    (new_pairs, gone_fingerprints, old_fingerprints, new_fingerprints, report)."""
    old_fp = read_baseline(baseline_path)
    report, new_fp = _scan(root, files, old_fp)
    new_pairs = [d for d in report["duplicates"] if d.get("isNew")]
    gone = sorted(set(old_fp) - set(new_fp))
    return new_pairs, gone, old_fp, new_fp, report


def _record_at(root, files, baseline_path):
    """Write exactly what the tree holds now, from an empty start."""
    report, fp = _scan(root, files, {})
    write_baseline(baseline_path, fp)
    return report


def _new_occurrence_lines(root, files, new_pairs):
    """[(relpath, line, message), ...] for every occurrence of a new
    duplicate pair - both directions, so whichever file a PR actually
    touched gets a reviewdog comment under `-filter-mode=added`. Formatted
    by the caller as `path:line:1: message`, reviewdog's own
    `-efm='%f:%l:%c: %m'`. A standalone function so `selftest` can prove
    this parses correctly without depending on the real tree's ROOT/
    BASELINE - the same reason researchcheck.py's test suite tests its
    -efm line shape directly rather than only through a live `check`."""
    occ = []
    for d in new_pairs:
        for this, other in (("firstFile", "secondFile"), ("secondFile", "firstFile")):
            f, o = d[this], d[other]
            occ.append((_rel(root, files, f["name"]), f["startLoc"]["line"],
                "new duplicate block (%d lines, %d tokens, also at %s:%d)"
                % (d["lines"], d["tokens"], _rel(root, files, o["name"]), o["startLoc"]["line"])))
    return sorted(occ)


def cmd_check(_a):
    if not BASELINE.exists():
        print("copycheck: no baseline at %s. `record` writes one."
              % BASELINE.relative_to(ROOT))
        return 2
    files = tracked_files(ROOT)
    new_pairs, gone, old_fp, _new_fp, report = _diff_against_baseline(
        ROOT, files, BASELINE)

    for path, line, msg in _new_occurrence_lines(ROOT, files, new_pairs):
        print("%s:%d:1: %s" % (path, line, msg))

    if new_pairs:
        print("NEW (%d duplicate pair(s), none previously baselined):" % len(new_pairs))
        for d in new_pairs:
            print("  %s (%d lines, %d tokens)" % (_pair(ROOT, files, d), d["lines"], d["tokens"]))
    if gone:
        print("%d baselined fingerprint(s) no longer found (stale, harmless; "
              "`record` drops them)" % len(gone))

    if not new_pairs:
        print("ok - %d duplicate pair(s) measured, %d fingerprint(s) baselined, none new"
              % (len(report["duplicates"]), len(old_fp)))
        return 0
    print()
    print("A new exact-duplicate block was found (jscpd, >=%d tokens, >=%d lines). "
          "Give the copies a shared home instead of a second paste, or say in "
          "the PR why it has to stay duplicated and `record` it."
          % (MIN_TOKENS, MIN_LINES))
    return 1


def cmd_list(a):
    files = tracked_files(ROOT)
    with tempfile.TemporaryDirectory() as tmp:
        report = _run(ROOT, files, Path(tmp) / "report")
    known = set(files)
    dups = [d for d in report["duplicates"] if d["lines"] >= a.min_lines]
    dups.sort(key=lambda d: (-d["lines"] * d["tokens"], -d["lines"]))
    print("%5s %6s  %s" % ("lines", "tokens", "locations"))
    for d in dups:
        print("%5d %6d  %s" % (d["lines"], d["tokens"], _pair(ROOT, known, d)))
    print()
    print("total: %d duplicate pair(s)" % len(dups))
    return 0


def cmd_record(_a):
    files = tracked_files(ROOT)
    report = _record_at(ROOT, files, BASELINE)
    fp = read_baseline(BASELINE)
    print("wrote %s: %d duplicate pair(s), %d fingerprint(s)"
          % (BASELINE.relative_to(ROOT), len(report["duplicates"]), len(fp)))
    return 0


# --- selftest ---------------------------------------------------------------
# Scratch fixtures in a plain temp directory - jscpd needs no git repository
# to scan a path, so unlike doccheck.py's/researchcheck.py's own selftests
# there is nothing to `git init` here. A harness must be shown able to fail
# before a pass from it counts (MEASURING.md's rule).

_PARA_A = ("    # shared header paragraph ONE, long enough for the token floor\n"
           "    # second line of paragraph one\n"
           "    # third line of paragraph one, still long enough\n"
           "    # fourth line finishing paragraph one\n")
_PARA_OTHER = ("    # a completely different shared paragraph, added later\n"
               "    # second line of the other paragraph\n"
               "    # third line of the other paragraph, still long enough\n"
               "    # fourth line finishing the other paragraph\n")
_GUARD = ("    for slot in w.graded:\n"
          "        if slot.realiser is not None:\n"
          "            slot.mark(seen=True, owner=w.name, retries=w.retries + 1)\n"
          "            continue\n"
          "        slot.release(owner=w.name, reason=\"superseded by the template\")\n"
          "        w.graded.remove(slot)\n")
# uicheck.py's original case, two lines: below the bar since the move to 5/50,
# and `selftest` says so, so the price is not forgotten.
_TINY = ("    if w.seen is not None:\n"
         "        continue  # tiny guard, matches the shared template note\n")
# A real-code duplicate distinct from _GUARD, for the checks below that must
# inject a brand new pair after --skip-comments made _PARA_OTHER invisible
# on purpose - two lines of code, not comment, so it still clears the floor.
_CODE_OTHER = ("    for slot in w.pending:\n"
               "        if slot.owner is None:\n"
               "            slot.assign(owner=w.name, retries=w.retries + 1)\n"
               "            continue\n"
               "        slot.finish(owner=w.name, reason=\"retry template\")\n"
               "        w.pending.remove(slot)\n")


def _build_control(root):
    (root / "a.py").write_text("def alpha():\n" + _PARA_A + "    return 1\n")
    (root / "b.py").write_text("def beta():\n" + _PARA_A + "    return 2\n")
    (root / "c.py").write_text("def gamma():\n" + _GUARD + "    return 3\n")
    (root / "d.py").write_text("def delta():\n" + _GUARD + "    return 4\n")
    (root / "e.py").write_text("def epsilon():\n" + _GUARD + "    return 5\n")
    (root / "t1.py").write_text("def theta():\n" + _TINY + "    return 8\n")
    (root / "t2.py").write_text("def iota():\n" + _TINY + "    return 9\n")


def _py_files(root):
    return [p.relative_to(root).as_posix() for p in sorted(root.rglob("*.py"))]


def _selftest_finds_both_real_shapes():
    """--skip-comments makes this a check of the opposite of its old name:
    the control tree's comment-paragraph pair (plugc.py's original case)
    must now stay invisible on purpose, and a six-line code guard must still
    be caught - proving the skip actually narrows to code, not that it broke
    detection outright. The two-line guard (uicheck.py's case) is below the
    5/50 bar and must stay unseen: that is the accepted price, pinned."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        _build_control(root)
        with tempfile.TemporaryDirectory() as out:
            report = _run(root, _py_files(root), Path(out))
        pairs = report["duplicates"]
        para = [d for d in pairs if "paragraph ONE" in d["fragment"]]
        guard = [d for d in pairs if "realiser" in d["fragment"]]
        tiny = [d for d in pairs if "tiny guard" in d["fragment"]]
        return len(para) == 0 and len(guard) >= 2 and not tiny


@contextmanager
def _recorded_control():
    """A control tree with its own baseline already `record`ed - the shared
    setup three of the checks below open with, once rather than pasted
    three times in the one file whose purpose is catching exactly that."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        _build_control(root)
        baseline = root / "baseline.txt"
        _record_at(root, _py_files(root), baseline)
        yield root, baseline


def _selftest_clean_after_record():
    with _recorded_control() as (root, baseline):
        new_pairs, gone, _o, _n, _r = _diff_against_baseline(
            root, _py_files(root), baseline)
        return not new_pairs and not gone


def _selftest_catches_new_duplicate():
    with _recorded_control() as (root, baseline):
        (root / "f.py").write_text("def zeta():\n" + _CODE_OTHER + "    return 6\n")
        (root / "g.py").write_text("def eta():\n" + _CODE_OTHER + "    return 7\n")
        new_pairs, _gone, _o, _n, _r = _diff_against_baseline(
            root, _py_files(root), baseline)
        return any(d["firstFile"]["name"].endswith(("f.py", "g.py"))
                   or d["secondFile"]["name"].endswith(("f.py", "g.py"))
                   for d in new_pairs)


def _selftest_efm_lines_parse_and_resolve():
    """The reviewdog line shape `cmd_check` prints - `path:line:1: message`,
    `-efm='%f:%l:%c: %m'` - built and checked directly against a scratch
    tree, the way researchcheck.py's own test suite proves its -efm shape
    without depending on the real tree's ROOT/BASELINE: a jscpd JSON field
    renamed out from under `_new_occurrence_lines` should fail here, not
    only surface as a malformed line reviewdog silently drops in CI. The pair
    shares a basename in two subdirectories, and jscpd names a file relative
    to its first input's directory, or by bare basename (#686)."""
    efm_re = re.compile(r"^(\S+):(\d+):(\d+): .+$")
    with _recorded_control() as (root, baseline):
        for sub, name in (("x", "zeta"), ("y", "eta")):
            (root / sub).mkdir()
            (root / sub / "f.py").write_text("def %s():\n" % name + _CODE_OTHER + "    return 6\n")
        files = sorted(_py_files(root), key=lambda f: "/" not in f)  # first input in a subdirectory, as in the repo
        new_pairs = _diff_against_baseline(root, files, baseline)[0]
        occ = _new_occurrence_lines(root, files, new_pairs)
        lines = ["%s:%d:1: %s" % o for o in occ]
        if not lines:
            return False
        for line in lines:
            m = efm_re.match(line)
            if not m:
                return False
            path, lineno = m.group(1), int(m.group(2))
            if not (root / path).is_file():
                return False
            text = (root / path).read_text().splitlines()
            if not (1 <= lineno <= len(text)):
                return False
        return {p for p, _l, _m in occ} == {"x/f.py", "y/f.py"}


def _selftest_baseline_format_and_stale_superset():
    """`record` is deterministic and sorted `hash<TAB>count`; a baseline holding
    what a union merge leaves - extra stale lines, a hash twice with two counts
    - still checks clean, and a malformed line is refused, not skipped."""
    with _recorded_control() as (root, baseline):
        text = baseline.read_text()
        lines = text.splitlines()
        if not lines or lines != sorted(lines) or not all(
                re.fullmatch(r"[0-9a-f]+\t[1-9][0-9]*", ln) for ln in lines):
            return False
        _record_at(root, _py_files(root), baseline)
        if baseline.read_text() != text:
            return False
        h = lines[0].split("\t")[0]
        baseline.write_text(text + "%s\t1\n%s\t%d\n%s\t3\n" % (h, h, 9, "f" * 16))
        new_pairs, gone, _o, _n, _r = _diff_against_baseline(
            root, _py_files(root), baseline)
        if new_pairs or gone != ["f" * 16]:
            return False
        baseline.write_text(text + "not a fingerprint\n")
        try:
            read_baseline(baseline)
        except SystemExit:
            return True
        return False


def _selftest_catches_gone():
    with _recorded_control() as (root, baseline):
        # b.py's pairing with a.py was the comment paragraph, invisible on
        # purpose now - strip d.py's _GUARD (real code) instead, so a
        # baselined code pair genuinely vanishes.
        (root / "d.py").write_text("def delta():\n    return 4\n")
        _new_pairs, gone, _o, _n, _r = _diff_against_baseline(
            root, _py_files(root), baseline)
        return bool(gone)


def _selftest_scope_excludes_prose_and_vendor():
    return (not _in_scope("requirements/foo.py")
            and not _in_scope("research/bar.py")
            and not _in_scope("managed_components/vendor/c.py")
            and not _in_scope("lumilang/engine/generated/x.c")
            and _in_scope("lumilang/engine/lumilang.c")
            # `_skipped`'s path-boundary check, not a bare substring test:
            # a real directory that merely CONTAINS "research/" as part of a
            # longer segment name is not the `research/` prose tree.
            and _in_scope("unresearch/foo.py")
            and _in_scope("presearch/bar.py")
            # SKIP_FILES is per file and does not follow from an
            # extension: the register is out, and another packed .yml that
            # is not in the tuple is still in scope.
            and not _in_scope("requirements.yml")
            and _in_scope("benchmarks/wasm-closure-esp32c3.yml")
            and not _in_scope("boards/reference/boards/esp32_s3_box.yaml")
            and not _in_scope("boards/reference/corpus.yaml")
            and not _in_scope("boards/documents.yaml")
            and not _in_scope("boards/experimental/wt32_sc01.yml")
            and _in_scope(".github/workflows/build.yml"))


def _selftest_extension_scope():
    return not _in_scope("notes.txt") and _in_scope("a.py") and _in_scope("a.inc")


def _selftest_whitespace_insensitive():
    """jscpd compares tokens, not text: the same guard clause, indented one
    level deeper inside an added `if` wrapper, still matches."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "a.py").write_text("def alpha():\n" + _GUARD + "    return 1\n")
        reindented = "".join("    " + line for line in _GUARD.splitlines(keepends=True))
        (root / "b.py").write_text(
            "def beta():\n    if True:\n" + reindented + "    return 2\n")
        with tempfile.TemporaryDirectory() as out:
            report = _run(root, _py_files(root), Path(out))
        return any("realiser" in d["fragment"] for d in report["duplicates"])


def cmd_selftest(_a):
    bad = 0
    checks = (
        ("a 6-line guard x3 is caught; a 4-line comment paragraph and a "
         "2-line guard are not",
         _selftest_finds_both_real_shapes),
        ("the control tree checks clean immediately after `record`",
         _selftest_clean_after_record),
        ("a brand new duplicate pair", _selftest_catches_new_duplicate),
        ("the reviewdog -efm line parses and resolves to a real path:line",
         _selftest_efm_lines_parse_and_resolve),
        ("a baselined duplicate reduced to one copy", _selftest_catches_gone),
        ("the text baseline is sorted and reproducible; a stale superset "
         "checks clean, a malformed line is refused",
         _selftest_baseline_format_and_stale_superset),
        ("requirements/, research/, requirements.yml, the pinmap table and a vendored dir are "
         "out of scope; build.yml and benchmarks are not",
         _selftest_scope_excludes_prose_and_vendor),
        ("a non-scoped extension (.txt) is never in scope, .inc is",
         _selftest_extension_scope),
        ("a re-indented copy still matches (token, not text, comparison)",
         _selftest_whitespace_insensitive),
    )
    for what, fn in checks:
        if fn():
            print("  ok    caught: %s" % what)
        else:
            bad += 1
            print("  FAIL  not caught: %s" % what)
    if bad:
        print("\n%d control(s) failed -- a pass from `check` means nothing "
              "until this is green" % bad)
        return 1
    print("\nok -- %d deliberate checks, all caught" % len(checks))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd")
    cmds = (("check", cmd_check, "fail on a duplicate pair not in tools/copy-baseline.txt"),
            ("list", cmd_list, "current duplicates, ranked by size"),
            ("record", cmd_record, "rewrite tools/copy-baseline.txt from the tree (a reviewed diff)"),
            ("selftest", cmd_selftest, "prove each bucket is caught on scratch fixtures"))
    for name, fn, text in cmds:
        p = sub.add_parser(name, help=text)
        if name == "list":
            p.add_argument("--min-lines", type=int, default=MIN_LINES)
        p.set_defaults(fn=fn)
    a = ap.parse_args(argv)
    if not getattr(a, "fn", None):
        a.fn = cmd_check
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
