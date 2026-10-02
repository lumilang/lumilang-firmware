#!/usr/bin/env python3
"""doccheck — agent-facing prose, held to the size it was recorded at.

    python3 tools/doccheck.py check              against the committed baseline
    python3 tools/doccheck.py top [N]             the longest files, ranked
    python3 tools/doccheck.py top --since <rev>   how the baseline moved since <rev>
    python3 tools/doccheck.py record              rewrite the baseline (a diff)
    python3 tools/doccheck.py selftest            build scratch fixtures and
                                                  prove each bucket is caught

WHAT THIS IS FOR. `CLAUDE.md`, the per-directory `CLAUDE.md`s, every skill's
`SKILL.md` and `lumilang/*.md` are what an agent reads before doing anything
else — orientation, not a log. Nothing measured whether that orientation was
growing, and prose grows the way code does: a paragraph added to explain one
incident outlives the incident, two files restate the same fact because
neither links to the other, and six months later the next agent pays to read
all of it before every task, whether or not any of it is still needed. This
measures that cost and refuses to let it get worse.

IT IS A RATCHET, NOT A ZERO — `tools/complexcheck.py`'s shape, for the same
reason: these files carry real, load-bearing content today (`CLAUDE.md`
alone is several thousand words), and nothing honest gets that to some
target size soon. So whatever is recorded is the baseline, it may only go
DOWN, and a tracked file with no baseline entry may not exist without one.

THE METRIC IS `len(text.split())`, THE SAME SPLIT `wc -w` USES. Not a
readability score, not a sentence or heading count — the plainest possible
count, chosen so a number this prints is eyeball-checkable against `wc -w
<file>` by anyone, the same way this session's own minification reports
already quote word counts.

WHAT IS TRACKED, and why this set and no other: `CLAUDE.md`, `*/CLAUDE.md`,
`.claude/skills/*/SKILL.md`, `lumilang/*.md` — discovered the way
`complexcheck.measure()` discovers source files, through `git ls-files`
filtered to these globs, not through a hand-maintained list that goes stale
the day a new skill is added. Unlike `complexcheck`'s `SKIP` list, there is
no over-gate filtering here: this set is already curated by hand — one
`CLAUDE.md` per directory that has one, one `SKILL.md` per skill — not
generated code a vendor drop could flood, so every tracked file gets a
baseline entry, full stop.

INDEX VALIDATION IS FOLDED IN HERE rather than given its own tool, for
`researchcheck.py`'s reason: a `## Files` heading in a `CLAUDE.md` is a
promise that a path resolves, and a promise nobody checks rots exactly the
way an unchecked `research/` citation does — "a claim about nothing [that]
survives" whatever moved the file out from under it. The format is a flat
bullet list, `` - `path` — description ``, one entry per line, paths
resolved relative to that `CLAUDE.md`'s own directory (a small per-directory
index naming its own neighbours, the same way a directory's own README
would). No file carries one yet — this bucket is a no-op today and stays
that way until somebody writes a `## Files` section, which is fine: a check
that has never fired is not the same as a check that cannot fire, and
`selftest` proves the difference on a scratch fixture.

BROKEN LINKS ARE CHECKED MORE WIDELY, added per the owner's follow-up on this
issue: every tracked file, not just a `## Files` index, is scanned for a
markdown link (`[text](path)`) or a backtick-quoted path
(`` `some/file.md` ``) that looks like a real path — has both a recognised
extension AND at least one `/` — and isn't a URL, an anchor, or a
`~/`-rooted pod-local reference (the same carve-out `researchcheck.py`
already makes for `~/research/`). Both conditions are required on purpose:
an extension alone let a bare filename this prose mentions in passing
("lumilang.c", "board.h") read as a path missing its directory, and a slash
alone let an MQTT topic (`up/health`), a git ref (`origin/main`) or a CIDR
block (`10.43.0.0/16`) read as one too — measured against this repository's
own docs while building this tool, not guessed at. "Where practical" is
doing real work in that sentence: this is a heuristic over prose, not a
parser, and it is tuned to avoid flagging ordinary backticked commands,
flags and directory-only mentions, not to catch every possible reference.
A candidate is resolved two ways — relative
to the citing file's own directory first (the literal rule this issue
states), then relative to the repository root — and only reported broken if
neither resolves. The fallback is deliberate and is a departure from a
strict single-basis reading: this codebase's own convention, stated
explicitly in `researchcheck.py`'s docstring, is that a prose path is
written relative to the repository root regardless of which file cites it —
`panel/CLAUDE.md` citing `tools/reqtrace.py` means the real
`tools/reqtrace.py`, not `panel/tools/reqtrace.py`. Checking only the
citing-file-relative basis would flag most of today's real cross-references
as broken on day one and teach every reader to ignore this bucket; checking
both is what makes a red result worth reading.

WHAT THIS DOES NOT CATCH, said plainly so a green run is not read as more
than it is: a broken link/path is a MECHANICAL, PARTIAL proxy for staleness
— a doc citing something that moved or was deleted — not staleness itself.
A number that is still technically present but has drifted wrong (the exact
failure `MEASURING.md`'s WAMR case describes) is invisible to this, the same
way `tools/reqtrace.py check`/`tools/researchcheck.py check` only catch
their own mechanical proxies (`DOCS.md`'s "Stay current, not just small").
Content DUPLICATED across files — the other half of "link, don't
duplicate" — is not attempted here either; a `top --duplicates`-style
heuristic is a plausible future extension, not this tool's job today.

WHY NO REQUIREMENT ID. `complexcheck.py` — the tool this most directly
mirrors — carries none either: a scheduling ratchet that gates nothing yet
is not itself a claim about the product, so there is nothing here for
`requirements.yml` to accept. This lands with `check` unwired from CI and no
baseline committed (issue #310, deliberately, so a baseline is not recorded
against pre-minification word counts); the moment `check` starts gating a
real merge is the moment there is an enforced property worth a register
entry, and that decision belongs to whoever wires it up.

Exit status of `check`: 0 clean, 1 a real regression (worse, a tracked file
missing a baseline entry, a baselined file gone, a broken index or link), 2
no baseline file exists yet (`record` writes one) — `treecheck.py`'s and
`researchcheck.py`'s "could not be asked" convention, not a pass.
"""

import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import deepen

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "tools" / "doc-baseline.json"

# Every tracked file matching one of these, via `git ls-files -- <globs>` —
# git's own glob matching, the same discovery mechanism complexcheck.measure()
# uses one level up (a full `git ls-files` filtered in Python). Passing the
# globs straight to `ls-files` is equivalent here and is what git already
# does correctly: verified to return exactly {CLAUDE.md, lumilang/CLAUDE.md,
# panel/CLAUDE.md, plugin/CLAUDE.md, probe/CLAUDE.md,
# k8s/esp32-lab/CLAUDE.md, every .claude/skills/*/SKILL.md, every
# lumilang/*.md} on this tree, with no duplicate when a path matches two globs
# at once (lumilang/CLAUDE.md matches both `*/CLAUDE.md` and `lumilang/*.md`).
PATTERNS = ("CLAUDE.md", "*/CLAUDE.md", ".claude/skills/*/SKILL.md", "lumilang/*.md")


def tracked_files(root):
    """Every path `root` tracks that matches PATTERNS, sorted, deduplicated
    by git itself."""
    out = subprocess.run(
        ["git", "-C", str(root), "ls-files", "--"] + list(PATTERNS),
        capture_output=True, text=True, check=True,
    ).stdout.split()
    return sorted(out)


def measure(root):
    """{path: word count} for every file `tracked_files` names, read from
    the working tree so an uncommitted edit is seen before it is staged."""
    out = {}
    for rel in tracked_files(root):
        p = root / rel
        if not p.is_file():
            continue
        out[rel] = len(p.read_text(errors="replace").split())
    return out


def compare(now, base):
    """(worse, entered, gone, better) — four lists of one-line strings, over
    {path: word count} dicts. Same shape as complexcheck.compare(), scalar
    instead of a (ccn, length) pair."""
    worse, entered, gone, better = [], [], [], []
    for path, wc in sorted(now.items()):
        if path not in base:
            entered.append("%s: %d words, no baseline entry" % (path, wc))
            continue
        bw = base[path]
        if wc > bw:
            worse.append("%s: %d -> %d words (+%d)" % (path, bw, wc, wc - bw))
        elif wc < bw:
            better.append("%s: %d -> %d words (%d)" % (path, bw, wc, wc - bw))
    for path in sorted(set(base) - set(now)):
        gone.append("%s: was %d words" % (path, base[path]))
    return worse, entered, gone, better


# --- "## Files" index validation --------------------------------------------
# A flat bullet list directly under a level-2 "## Files" heading in a
# CLAUDE.md: `- `path` — description`, one entry per line, `path` resolved
# relative to that CLAUDE.md's own directory. Ends at the next heading of any
# level, or end of file.

_FILES_HEADING_RE = re.compile(r"^##\s+Files\s*$")
_ANY_HEADING_RE = re.compile(r"^#{1,6}\s+\S")
_INDEX_BULLET_RE = re.compile(r"^-\s+`([^`]+)`\s+—\s+\S.*$")


def files_index_faults(root):
    """[(relpath, line, message)] for every "## Files" section problem in a
    tracked CLAUDE.md. Empty on a tree with no such heading at all — the
    honest state of this repository today."""
    faults = []
    for rel in tracked_files(root):
        if Path(rel).name != "CLAUDE.md":
            continue
        path = root / rel
        try:
            lines = path.read_text(errors="replace").splitlines()
        except OSError:
            continue
        in_section = False
        for i, line in enumerate(lines, start=1):
            if _FILES_HEADING_RE.match(line):
                in_section = True
                continue
            if not in_section:
                continue
            if _ANY_HEADING_RE.match(line):
                in_section = False
                continue
            if not line.strip():
                continue
            m = _INDEX_BULLET_RE.match(line)
            if not m:
                faults.append((rel, i,
                    "## Files entry is not a flat `- `path` — description` "
                    "bullet: %r" % line))
                continue
            target = m.group(1)
            if not (path.parent / target).exists():
                faults.append((rel, i,
                    "## Files entry `%s` does not resolve relative to %s/"
                    % (target, path.parent.relative_to(root) or ".")))
    return faults


# --- broken-link scanning ---------------------------------------------------
# Every tracked file, every markdown link and backtick span that looks like a
# path, resolved relative to the citing file's directory or the repository
# root (see the module docstring for why both). A heuristic over prose, not a
# parser — see WHAT THIS DOES NOT CATCH above.

_MD_LINK_RE = re.compile(r"\[[^\]]*\]\(([^)\s]+)")
_BACKTICK_RE = re.compile(r"`([^`\n]+)`")
_PATH_EXT_RE = re.compile(
    r"^[\w.\-]+(?:/[\w.\-]+)*\.(?:md|py|sh|json|ya?ml|c|h|cpp|hpp|txt|js|ts"
    r"|html|toml|cfg|ini)(?::\d+)?$", re.I)
_LINE_REF_RE = re.compile(r"^(.*\.\w+):(\d+)$")


def _looks_like_path(token):
    """The trailing-punctuation-stripped token if it looks like a real path,
    else None — returning the cleaned form (not just a bool) so a caller
    can't re-check the original, still-punctuated token and resolve a path
    that never existed (`panel/CLAUDE.md.`, period glued inside the
    backticks, resolving neither with nor without a fix)."""
    t = token.strip().rstrip(".,;:)")
    if not t or " " in t or "\t" in t:
        return None
    if t.startswith(("http://", "https://", "mailto:", "#", "~", "/")):
        return None
    if any(c in t for c in "*<>{}"):
        return None
    # A "/" is required, not just a recognised extension. Without it, every
    # bare source filename this repository's prose mentions in passing -
    # "lumilang.c", "board.h", "main.c" - reads as a candidate path even though
    # the reader is trusted to know which directory from context; requiring
    # one directory separator is what keeps "lumilang.c" out and
    # "panel/main/lumilang.c" in. It is also what keeps a bare identifier that
    # merely contains a slash - an MQTT topic (`up/health`, `dn/ota`), a git
    # ref (`origin/main`), a CIDR block (`10.43.0.0/16`), a component name
    # (`espressif/idf`) - from being treated as a path just because it has
    # one: those still need the recognised-extension match below, which none
    # of them have.
    return t if "/" in t and _PATH_EXT_RE.match(t) else None


def _strip_line_ref(token):
    m = _LINE_REF_RE.match(token)
    return m.group(1) if m else token


def _candidate_paths(line):
    cands = []
    for pat in (_MD_LINK_RE, _BACKTICK_RE):
        for m in pat.finditer(line):
            cleaned = _looks_like_path(m.group(1))
            if cleaned is not None:
                cands.append(_strip_line_ref(cleaned))
    return cands


def _resolves(root, citing_file, target):
    return (citing_file.parent / target).exists() or (root / target).exists()


def broken_link_faults(root):
    """[(relpath, line, message)] for every candidate path/link in a tracked
    file that resolves neither against the citing file's own directory nor
    against the repository root."""
    faults = []
    for rel in tracked_files(root):
        path = root / rel
        try:
            lines = path.read_text(errors="replace").splitlines()
        except OSError:
            continue
        for i, line in enumerate(lines, start=1):
            for target in _candidate_paths(line):
                if not _resolves(root, path, target):
                    faults.append((rel, i,
                        "link/path `%s` does not resolve" % target))
    return faults


def _fmt_faults(faults):
    return ["%s:%d: %s" % f for f in faults]


def explain(worse, entered, gone, idx_faults, link_faults):
    """Why each kind of failure is a failure. One paragraph each, at most."""
    if worse:
        yield ("A baselined file's word count rose. The numbers in %s may "
               "only go down." % BASELINE.relative_to(ROOT))
    if entered:
        yield ("A tracked file has no baseline entry. `record` it once its "
               "size is a deliberate one, or say in the PR why it has to "
               "grow past what's recorded.")
    if gone:
        yield ("A baselined file is no longer tracked. Deleting or renaming "
               "it is good news either way - but so is a rename, and a "
               "rename is how a regression hides. `record` it, so the diff "
               "says which happened.")
    if idx_faults:
        yield ("A `## Files` index entry doesn't parse as a flat bullet, or "
               "names a path that doesn't resolve next to it — a claim "
               "about nothing, same reasoning as researchcheck.py's "
               "research/ citations.")
    if link_faults:
        yield ("A link or backtick-quoted path doesn't resolve relative to "
               "its citing file or to the repository root — the doc is "
               "citing something that moved or was deleted.")


def cmd_check(_a):
    if not BASELINE.exists():
        print("doccheck: no baseline at %s. `record` writes one — issue "
              "#310 owns doing that for real once the current doc work has "
              "settled." % BASELINE.relative_to(ROOT))
        return 2

    base = json.loads(BASELINE.read_text())["files"]
    now = measure(ROOT)
    worse, entered, gone, better = compare(now, base)
    idx_faults = files_index_faults(ROOT)
    link_faults = broken_link_faults(ROOT)

    sections = (
        ("WORSE", worse),
        ("NOT IN BASELINE", entered),
        ("NO LONGER TRACKED", gone),
        ("BROKEN INDEX", _fmt_faults(idx_faults)),
        ("BROKEN LINK", _fmt_faults(link_faults)),
    )
    for label, rows in sections:
        if rows:
            print("%s:" % label)
            for r in rows:
                print("  %s" % r)
    if better:
        print("shrank (%d) - run `record` to bank it:" % len(better))
        for r in better[:10]:
            print("  %s" % r)

    if not any(rows for _, rows in sections):
        print("ok - %d files measured, %d baselined, none worse, no broken "
              "index/links" % (len(now), len(base)))
        return 0
    print()
    for line in explain(worse, entered, gone, idx_faults, link_faults):
        print(line)
    return 1


def cmd_top(a):
    if a.since:
        return cmd_top_since(a)
    now = measure(ROOT)
    rows = sorted(now.items(), key=lambda kv: -kv[1])
    print("%7s  %s" % ("words", "file"))
    for path, wc in rows[:a.n]:
        print("%7d  %s" % (wc, path))
    print()
    print("total: %d words across %d files" % (sum(now.values()), len(now)))
    return 0


def _resolve_rev(since):
    """A commit-ish for `since`, tried as a git rev first and then as a date
    (the last commit at or before it on HEAD). None if neither works."""
    r = subprocess.run(
        ["git", "-C", str(ROOT), "rev-parse", "--verify", "%s^{commit}" % since],
        capture_output=True, text=True)
    if r.returncode == 0:
        return r.stdout.strip()
    deepen.deepen("before", since, root=ROOT)
    r = subprocess.run(
        ["git", "-C", str(ROOT), "rev-list", "-1", "--before=%s" % since, "HEAD"],
        capture_output=True, text=True)
    sha = r.stdout.strip()
    return sha if r.returncode == 0 and sha else None


def cmd_top_since(a):
    """A report, not a gate: how the committed baseline moved between `rev`
    and now. Diffs the baseline FILE at each point, not a fresh measurement —
    "as recorded", the same thing `record`'s own diff shows."""
    rev = _resolve_rev(a.since)
    if rev is None:
        print("doccheck: could not resolve --since %r to a commit or date"
              % a.since, file=sys.stderr)
        return 2
    r = subprocess.run(
        ["git", "-C", str(ROOT), "show", "%s:tools/doc-baseline.json" % rev],
        capture_output=True, text=True)
    if r.returncode != 0:
        print("doccheck: no tools/doc-baseline.json at %s (%s)" % (rev, a.since))
        return 2
    if not BASELINE.exists():
        print("doccheck: no current %s to compare against"
              % BASELINE.relative_to(ROOT))
        return 2
    old = json.loads(r.stdout)["files"]
    new = json.loads(BASELINE.read_text())["files"]
    worse, entered, gone, better = compare(new, old)
    print("baseline at %s (%s) vs now:" % (rev[:12], a.since))
    for label, rows in (("worse", worse), ("new", entered),
                        ("gone", gone), ("better", better)):
        if rows:
            print("%s:" % label)
            for r_ in rows:
                print("  %s" % r_)
    if not (worse or entered or gone or better):
        print("no change")
    return 0


def cmd_record(_a):
    now = measure(ROOT)
    BASELINE.write_text(json.dumps({
        "why": "Word counts for agent-facing prose, so tomorrow's may not "
               "be worse without a decision behind it. See "
               "tools/doccheck.py. These numbers may only go down.",
        "measured": len(now),
        "files": dict(sorted(now.items())),
    }, indent=1, sort_keys=True) + "\n")
    print("wrote %s: %d files, %d words total"
          % (BASELINE.relative_to(ROOT), len(now), sum(now.values())))
    return 0


# --- selftest ---------------------------------------------------------------
# A scratch git tree this builds itself in a temp dir, so breaking it is
# safe — MEASURING.md's rule, the same shape treecheck.py/researchcheck.py
# already carry: a harness must be shown able to fail before a pass from it
# counts.

def _git(root, *args):
    subprocess.run(["git", "-C", str(root)] + list(args),
                   check=True, capture_output=True, text=True)


_GOOD_FILES = {
    "CLAUDE.md": "one two three four five six seven eight nine ten\n",
    "sub/CLAUDE.md": "one two three four five six seven eight\n",
    ".claude/skills/demo/SKILL.md": "one two three four five six\n",
    "lumilang/SPEC.md": "one two three four five six seven eight nine ten "
                     "eleven twelve\n",
}
_GOOD_BASELINE = {k: len(v.split()) for k, v in _GOOD_FILES.items()}


def _build_good_tree(root):
    for rel, text in _GOOD_FILES.items():
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text)
    _git(root, "init", "-q")
    _git(root, "add", "-A")


def _selftest_control_tree():
    """Build the unmodified scratch tree and confirm it passes untouched —
    every subsequent check assumes this baseline is trustworthy."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        _build_good_tree(root)
        now = measure(root)
        worse, entered, gone, better = compare(now, _GOOD_BASELINE)
        idx = files_index_faults(root)
        link = broken_link_faults(root)
        ok = not (now != _GOOD_BASELINE or worse or entered or gone or idx
                  or link)
        return ok, (now, worse, entered, gone, idx, link)


def _selftest_check_worse():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        _build_good_tree(root)
        (root / "CLAUDE.md").write_text(
            "one two three four five six seven eight nine ten eleven "
            "twelve thirteen\n")
        _git(root, "add", "-A")
        worse, _, _, _ = compare(measure(root), _GOOD_BASELINE)
        return any(r.startswith("CLAUDE.md:") for r in worse)


def _selftest_check_entered():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        _build_good_tree(root)
        (root / "lumilang" / "NEW.md").write_text("brand new content here\n")
        _git(root, "add", "-A")
        _, entered, _, _ = compare(measure(root), _GOOD_BASELINE)
        return any(r.startswith("lumilang/NEW.md:") for r in entered)


def _selftest_check_gone():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        _build_good_tree(root)
        (root / "sub" / "CLAUDE.md").unlink()
        _git(root, "add", "-A")
        _, _, gone, _ = compare(measure(root), _GOOD_BASELINE)
        return any(r.startswith("sub/CLAUDE.md:") for r in gone)


def _selftest_check_better():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        _build_good_tree(root)
        (root / "lumilang" / "SPEC.md").write_text("one two three\n")
        _git(root, "add", "-A")
        worse, entered, gone, better = compare(measure(root), _GOOD_BASELINE)
        return (any(r.startswith("lumilang/SPEC.md:") for r in better)
                and not worse and not entered and not gone)


def _selftest_check_broken_index():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        _build_good_tree(root)
        p = root / "CLAUDE.md"
        p.write_text(p.read_text() +
                     "\n## Files\n\n- `does-not-exist.md` — nothing "
                     "here resolves to this\n")
        _git(root, "add", "-A")
        return bool(files_index_faults(root))


def _selftest_check_broken_index_malformed():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        _build_good_tree(root)
        p = root / "CLAUDE.md"
        p.write_text(p.read_text() +
                     "\n## Files\n\n* not a flat bullet at all\n")
        _git(root, "add", "-A")
        return bool(files_index_faults(root))


def _selftest_check_broken_link():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        _build_good_tree(root)
        p = root / "lumilang" / "SPEC.md"
        p.write_text(p.read_text() +
                     "\nSee `lumilang/nonexistent-report.md` for detail.\n")
        _git(root, "add", "-A")
        return bool(broken_link_faults(root))


def cmd_selftest(_a):
    bad = 0

    ok, detail = _selftest_control_tree()
    if ok:
        print("  ok    the unmodified scratch tree passes")
    else:
        bad += 1
        print("  FAIL  the unmodified scratch tree does not pass — the "
              "control itself is broken: %r" % (detail,))

    breaks = (
        ("a baselined file's word count rose", _selftest_check_worse),
        ("a tracked file with no baseline entry", _selftest_check_entered),
        ("a baselined file no longer tracked", _selftest_check_gone),
        ("a baselined file that shrank (hinted, not a failure, but "
         "reported and not misfiled as worse/entered/gone)",
         _selftest_check_better),
        ("a `## Files` entry naming a path that doesn't resolve",
         _selftest_check_broken_index),
        ("a `## Files` entry that isn't a flat bullet",
         _selftest_check_broken_index_malformed),
        ("a backtick-quoted path that doesn't resolve anywhere",
         _selftest_check_broken_link),
    )
    for what, fn in breaks:
        if fn():
            print("  ok    caught: %s" % what)
        else:
            bad += 1
            print("  FAIL  not caught: %s" % what)

    if bad:
        print("\n%d control(s) failed — a pass from `check` means nothing "
              "until this is green" % bad)
        return 1
    print("\nok — %d deliberate breaks, all caught" % len(breaks))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd")
    sub.add_parser("check").set_defaults(fn=cmd_check)
    t = sub.add_parser("top")
    t.add_argument("n", nargs="?", type=int, default=20)
    t.add_argument("--since", default=None,
                   help="compare the baseline as of this rev or date "
                        "against the one committed now")
    t.set_defaults(fn=cmd_top)
    sub.add_parser("record").set_defaults(fn=cmd_record)
    sub.add_parser("selftest").set_defaults(fn=cmd_selftest)
    a = ap.parse_args(argv)
    if not getattr(a, "fn", None):
        a.fn = cmd_check
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
