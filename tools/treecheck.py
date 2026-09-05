#!/usr/bin/env python3
"""treecheck — does every tree in this repository say whether it ships?

`requirements.yml`'s `trees:` block classifies every top-level directory into
exactly one of four buckets — `ships`, `supports`, `neither`, `unclear` — and
its `projects:` block states, per project, whether that project ships at all.
This holds the repository to both, and the point of it is the failure rather
than the report.

The failure it exists to catch is silent by construction. Nothing errors when
somebody adds a directory: the tree simply grows, the new tree looks exactly
like the twenty-two already there, and six months later nobody can tell an
experiment from a product without reading every CMakeLists.txt in the
repository. That is the state this repository was actually in — two superseded
reference firmwares, a merged-away second application, a spike's residue and
two directories with no source in them, none of them distinguishable from the
four products from outside. A red check is what makes the next one cost an
edit to the register, and therefore an admission in a diff.

The reverse rots too, so it is checked in both directions: a classification
naming a directory that is no longer there is a claim about nothing, and it is
the kind of claim that survives a deletion PR and misleads the next reader.

`projects:` rots the same way and nothing was watching it. Its `code:` fields
name individual files as well as directories, and `reqtrace check` does not
open them - three tools referenced there were deleted in a trial run and it
stayed green, and `projects.esp32-lab` has claimed `tools/espsim.py` since the
copy on PATH became `panel/tools/espsim.py`. A register that names code which
is not there is the same failure one level down, so it is checked here.

    treecheck check      every top-level directory is classified, every
                         classification names a directory that is there, and
                         every path a project claims as its code is there too
    treecheck show       the classification, by bucket
    treecheck selftest   break the classification the ways `check` claims to
                         catch, and confirm each one is caught

`selftest` is here rather than in a test file for MEASURING.md's reason, which
`tools/benchcheck.py` states first: a harness must be shown able to fail before
a pass from it counts, and `check` passed this tree on its first run — which is
exactly what a check that asserts nothing also does.

Exit status: 0 they agree, 1 they do not, 2 the question could not be asked
(no register, no `trees:` block). 2 is deliberately not 0, for the reason
tools/idfcheck.py gives: "I could not check" and "I checked and it is fine" are
different answers and CI should be able to tell them apart.

@req REG-2
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
REG = ROOT / "requirements.yml"

# The vocabulary. It is closed on purpose: a fifth bucket is a decision about
# what this repository is, and it should cost an edit here.
CLASSES = ("ships", "supports", "neither", "unclear")

# Which of them may claim a project that does not ship. `ships` may not — that
# is the rule binding the two halves of the register together, and without it
# the per-project statement and the per-directory statement can contradict each
# other with nothing to notice.
NEEDS_SHIPPING_PROJECT = ("ships",)

# Every entry needs these. `why` is required because a classification with no
# evidence written beside it is a label rather than a claim, and a label is
# what the next person changes without argument.
REQUIRED = ("classification", "project", "why")

# What a project's `ships:` may say. The text after it is the argument; only
# the first word is read.
SHIPS_WORDS = ("yes", "no")

# Never a tree of this repository's own, whatever the filesystem says.
ALWAYS_SKIP = {".git"}


# --- the same deliberately small YAML reader reqtrace.py, idfcheck.py and
# --- benchcheck.py have, and for the same reason: nothing in this tree's
# --- images ships PyYAML, and a check that cannot run in the lab it is about
# --- is no check. This one differs from reqtrace's load_block in one way, and
# --- it is the point: an entry name may start with a dot, because `.github`
# --- and `.claude` are trees like any other and leaving them unclassifiable
# --- would put the two directories that decide how everything is built
# --- outside the only block that says what this repository is.
def load_block(text, name):
    """A top-level `name:` block -> {entry: {field: str}}, in file order."""
    out, cur, key, inside = {}, None, None, False
    for raw in text.splitlines():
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
        m = re.match(r"  ([A-Za-z0-9._][\w.-]*):\s*$", raw)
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


def names(field):
    """`probe, lumilang` or `none` -> a set of project names. `none` is a stated
    answer — nothing owns this — and not the absence of one."""
    v = (field or "").strip()
    if not v or v == "none":
        return set()
    return {x.strip() for x in v.split(",") if x.strip()}


def code_paths(field):
    """A project's `code:` -> the paths it claims, in order.

    Every comma-separated path in the field is returned, because a project
    routinely claims several — `projects.probe` names a directory and five
    files. Only the FIRST word is used to detect the one special case:
    `none yet` is a stated answer and not a path — `projects.server` uses it
    to say the server owns no tree, which is a fact worth writing down rather
    than an omission — and that first-word test is the same one `ships:`
    applies to its own field."""
    v = (field or "").strip()
    if not v or v.split()[0].rstrip(",-").lower() == "none":
        return []
    return [x.strip().rstrip("/") for x in v.split(",") if x.strip()]


def ships(project):
    """Does this project ship? The first word of its `ships:` field, or None
    when it does not have one — which is itself a fault."""
    w = (project.get("ships") or "").strip().split()
    return w[0].rstrip(",-").lower() if w else None


def tracked_dirs():
    """The top-level directories this repository is answerable for.

    Read from the filesystem rather than from git's index, because a directory
    somebody has added and not yet committed still has to be classified — the
    check should fail before the commit rather than after it. What git is asked
    is the narrower question of what is *ignored*: a gitignored scratch tree is
    not part of this repository and classifying it would be noise.
    """
    here = sorted(p.name for p in ROOT.iterdir()
                  if p.is_dir() and p.name not in ALWAYS_SKIP)
    if not here:
        return here
    try:
        r = subprocess.run(["git", "-C", str(ROOT), "check-ignore", "--stdin"],
                           input="\n".join(here) + "\n",
                           capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.SubprocessError):
        return here                          # no git: classify everything
    ignored = {x.strip().rstrip("/") for x in r.stdout.splitlines() if x.strip()}
    return [d for d in here if d not in ignored]


def faults(dirs, trees, projects, exists=None):
    """Every complaint, as text. One function, so `check` and `selftest` are
    the same code path over different inputs — a selftest that exercises a
    copy of the checker proves something about the copy.

    `exists` answers "is this path in the tree?" and defaults to asking the
    filesystem. It is a parameter for the same reason `dirs` is one: the
    controls below hand this function an invented register, and they should
    not have to write files to do it."""
    bad = []
    if exists is None:
        def exists(rel):
            return (ROOT / rel).exists()

    for name, p in sorted(projects.items()):
        s = ships(p)
        if s is None:
            bad.append(f"project {name}: no `ships:` — a project that does "
                       f"not say whether it ships leaves its trees "
                       f"unanswerable")
        elif s not in SHIPS_WORDS:
            bad.append(f"project {name}: ships: {s} — not one of "
                       f"{', '.join(SHIPS_WORDS)}")
        if not (p.get("code") or "").strip():
            bad.append(f"project {name}: no `code:` — a project that does not "
                       f"say where its code lives cannot be checked against "
                       f"the tree at all")
        for rel in code_paths(p.get("code")):
            if not exists(rel):
                bad.append(f"project {name}: code: {rel} — not in the tree. "
                           f"Either the path moved, or it was deleted and the "
                           f"register still claims it")

    for d in dirs:
        if d not in trees:
            bad.append(f"{d}/ is in no classification — add it to "
                       f"requirements.yml's `trees:` block and say whether "
                       f"it ships")

    for name, e in sorted(trees.items()):
        if name not in dirs:
            bad.append(f"{name}/ is classified but is not in the tree — a "
                       f"claim about nothing; remove the entry")
        for f in REQUIRED:
            if not (e.get(f) or "").strip():
                bad.append(f"{name}/: no `{f}:` — required of every entry")
        c = (e.get("classification") or "").strip()
        if c and c not in CLASSES:
            bad.append(f"{name}/: classification: {c} — not one of "
                       f"{', '.join(CLASSES)}")
        owners = names(e.get("project"))
        for pn in sorted(owners - set(projects)):
            bad.append(f"{name}/: project: {pn} — no such project in "
                       f"requirements.yml's `projects:` block")
        known = owners & set(projects)
        if c in NEEDS_SHIPPING_PROJECT and known and \
                not any(ships(projects[p]) == "yes" for p in known):
            bad.append(f"{name}/: classified `{c}`, but every project it "
                       f"names ({', '.join(sorted(known))}) says it does not "
                       f"ship — one of the two statements is wrong")
        if c in NEEDS_SHIPPING_PROJECT and not owners:
            bad.append(f"{name}/: classified `{c}` and owned by no project — "
                       f"something that ships is somebody's product")
        if c == "neither" and not (e.get("retire") or "").strip():
            bad.append(f"{name}/: classified `neither` with no `retire:` — "
                       f"say what has to happen before it goes, or `keep` if "
                       f"it is held on purpose. Without it the bucket is a "
                       f"parking bay")
    return bad


def load(text=None):
    """(trees, projects) from the register, or (None, None) if it cannot be
    asked."""
    if text is None:
        if not REG.exists():
            return None, None
        text = REG.read_text()
    trees = load_block(text, "trees")
    return (trees or None), load_block(text, "projects")


def cmd_check(_a):
    trees, projects = load()
    if trees is None:
        print(f"could not ask: no `trees:` block in "
              f"{REG.relative_to(ROOT) if REG.exists() else REG}")
        return 2
    if not projects:
        print("could not ask: no `projects:` block in requirements.yml")
        return 2
    dirs = tracked_dirs()
    bad = faults(dirs, trees, projects)

    # Printed on every run, the way PLAB-4 prints an image size and
    # test_boundaries.py prints its defect count: a number nobody prints is a
    # number nobody defends, so a bucket can only grow deliberately.
    counts = {c: sum(1 for e in trees.values()
                     if (e.get("classification") or "").strip() == c)
              for c in CLASSES}
    print("  ".join(f"{c}: {counts[c]}" for c in CLASSES)
          + f"   ({len(dirs)} top-level director"
            f"{'y' if len(dirs) == 1 else 'ies'})")

    if bad:
        print()
        for row in bad:
            print(f"  {row}")
        print(f"\ntreecheck: {len(bad)} fault(s). requirements.yml's `trees:` "
              f"block is where this is answered;\nthe header above it says "
              f"what each classification means.")
        return 1

    # Not a failure, and for the reason reqtrace check lists an unobserved
    # hypothesis rather than failing on it: an open question written down is
    # doing its job. One nobody is shown is not.
    unclear = sorted(n for n, e in trees.items()
                     if (e.get("classification") or "").strip() == "unclear")
    if unclear:
        print("\nunclear — the evidence does not settle these, and a guess "
              "would read as settled:")
        for n in unclear:
            print(f"  {n:<16} {trees[n].get('why', '')[:56]}")
    opens = sorted((n, e["open"]) for n, e in trees.items() if e.get("open"))
    if opens:
        print("\nopen questions about a tree that is otherwise classified:")
        for n, q in opens:
            print(f"  {n:<16} {q[:60]}")

    print(f"\nok — {len(dirs)} top-level directories, every one classified, "
          f"every classification in the tree")
    return 0


def cmd_show(_a):
    trees, projects = load()
    if trees is None:
        print("could not ask: no `trees:` block in requirements.yml")
        return 2
    for c in CLASSES:
        rows = [(n, e) for n, e in sorted(trees.items())
                if (e.get("classification") or "").strip() == c]
        if not rows:
            continue
        print(f"\n=== {c}  ({len(rows)}) ===")
        for n, e in rows:
            owners = e.get("project", "")
            print(f"  {n + '/':<16} {owners}")
            print(f"      {e.get('why', '')}")
            if e.get("retire"):
                print(f"      retire: {e['retire']}")
            if e.get("open"):
                print(f"      open:   {e['open']}")
    print("\nprojects:")
    for n, p in sorted(projects.items()):
        print(f"  {n:<14} ships: {p.get('ships', '(unstated)')}")
    return 0


# --- the controls -----------------------------------------------------------
#
# Each of these is one `accepts` line of REG-2, broken deliberately. They run
# against an in-memory copy of the real classification through the same
# faults() the check uses, so nothing is written to the tree and the thing
# proved able to fail is the checker itself.

def cmd_selftest(_a):
    trees, projects = load()
    if trees is None or not projects:
        print("could not ask: no register to break")
        return 2

    def drop_entry(d, t, p):
        t.pop(sorted(t)[0], None)                 # a directory nobody claims

    def stale_entry(d, t, p):
        t["a-tree-that-is-not-here"] = dict(
            classification="supports", project="none", why="invented")

    def bad_word(d, t, p):
        t[sorted(t)[0]]["classification"] = "probably-fine"

    def no_evidence(d, t, p):
        t[sorted(t)[0]]["why"] = ""

    def unknown_project(d, t, p):
        t[sorted(t)[0]]["project"] = "a-project-that-does-not-exist"

    def ships_without_a_shipping_project(d, t, p):
        n = next(n for n, e in t.items()
                 if e.get("classification") == "ships")
        for owner in names(t[n]["project"]):
            if owner in p:
                p[owner] = dict(p[owner], ships="no - broken for the control")

    def neither_without_retire(d, t, p):
        n = next(n for n, e in t.items()
                 if e.get("classification") == "neither")
        t[n] = {k: v for k, v in t[n].items() if k != "retire"}

    def project_without_ships(d, t, p):
        n = sorted(p)[0]
        p[n] = {k: v for k, v in p[n].items() if k != "ships"}

    def project_code_that_is_not_there(d, t, p):
        n = sorted(p)[0]
        p[n] = dict(p[n], code=p[n].get("code", "") + ", tools/gone.py")

    def project_without_code(d, t, p):
        n = sorted(p)[0]
        p[n] = {k: v for k, v in p[n].items() if k != "code"}

    breaks = [
        ("a top-level directory in no classification", drop_entry),
        ("a classification naming a directory that is not there", stale_entry),
        ("a classification outside the vocabulary", bad_word),
        ("a classification with no evidence behind it", no_evidence),
        ("a tree owned by a project that does not exist", unknown_project),
        ("a tree that ships whose projects all say they do not",
         ships_without_a_shipping_project),
        ("a `neither` that does not say what has to happen first",
         neither_without_retire),
        ("a project that does not say whether it ships", project_without_ships),
        ("a project claiming code that is not in the tree",
         project_code_that_is_not_there),
        ("a project that does not say where its code lives",
         project_without_code),
    ]

    dirs = tracked_dirs()
    bad = 0
    if faults(dirs, trees, projects):
        bad += 1
        print("  FAIL  the unmodified tree does not pass — fix `check` before "
              "reading anything below")
    else:
        print("  ok    the unmodified tree passes")
    for what, fn in breaks:
        t = {n: dict(e) for n, e in trees.items()}
        p = {n: dict(e) for n, e in projects.items()}
        d = list(dirs)
        fn(d, t, p)
        if faults(d, t, p):
            print(f"  ok    caught: {what}")
        else:
            bad += 1
            print(f"  FAIL  not caught: {what}")
    if bad:
        print(f"\n{bad} control(s) failed — a pass from `check` means nothing "
              f"until this is green")
        return 1
    print(f"\nok — {len(breaks)} deliberate breaks, all caught")
    return 0


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.splitlines()[0],
        formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd")
    for name, fn, helptext in (
            ("check", cmd_check, "every top-level directory is classified"),
            ("show", cmd_show, "the classification, by bucket"),
            ("selftest", cmd_selftest, "break it, and confirm each break is "
                                       "caught")):
        sub.add_parser(name, help=helptext).set_defaults(fn=fn)
    args = ap.parse_args()
    if not getattr(args, "fn", None):
        args.fn = cmd_check
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
