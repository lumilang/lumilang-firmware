#!/usr/bin/env python3
"""failopencheck — a command whose exit status nobody can read.

    python3 tools/failopencheck.py check     against the committed baseline
    python3 tools/failopencheck.py show      every finding, ranked by file
    python3 tools/failopencheck.py record    rewrite the baseline (a diff)
    python3 tools/failopencheck.py selftest  fixtures built from the real
                                             2026-09-19 defects, proving the
                                             check fires and stays quiet

@req CI-14

WHAT THIS IS FOR. On 2026-09-19 six separate failures in this
repository shared one shape: absence read as success. The two this file can
see mechanically are the two where a command's exit status is thrown away
and its (therefore empty) output is used as data:

  dirty="$(git -C /workspace status --porcelain 2>/dev/null | wc -l)"

A missing `/workspace` makes `git` exit 128 with nothing on stdout; `wc -l`
exits 0 having counted nothing; `dirty` is `0` and the lab reads clean. The
two lines above it in `k8s/esp32-lab/seed-template.yml` both carry an
`|| echo EMPTY` fallback, so the author knew the failure mode — the pipe is
what hid it, because a pipeline's status is its *last* stage's.

  local = subprocess.run(["git", "-C", root, "rev-parse", "HEAD"],
                         capture_output=True, text=True).stdout.strip()

Same defect in Python, and worse: the `CompletedProcess` is discarded on the
same line, so the status is not merely unread, it is unreachable. `local`
becomes `""` and `tools/prgate.py`'s "you graded the wrong tree" warning is
skipped by an `if local and ...` that cannot tell an unreadable HEAD from a
matching one.

WHAT IT DOES NOT CLAIM. This finds a discarded exit status. It cannot find
the general pattern — a parser that returns zero entries without saying
whether the file was empty or unreadable, a test tier configured so it
cannot express the defect it is trusted to catch. `CLAUDE.md`'s rule and
`~/research/reports/fail-open-pattern.md` carry those; this file is only the
enforceable core.

IT IS A RATCHET, NOT A ZERO — `tools/complexcheck.py`'s shape, for its
reason. The findings standing on 2026-09-19 are real and are owned by other
tasks; freezing them keeps the gate honest without a sweep through twelve
files this change has no business editing. The baseline may only shrink.

WHAT IT SEES IS `subprocess.run`, spelled that way. A `from subprocess
import run` would be missed; there is no such call in this tree today, and a
narrow rule that says so beats a broad one nobody can predict.

Exit status of `check`: 0 clean, 1 a real regression (a finding not in the
baseline, or a baselined one gone), 2 no baseline exists yet OR the corpus
could not be read — the convention `commentcheck.py`/`doccheck.py`/
`treecheck.py` already share, and 1 and 2 are kept apart here for the
reason this file exists.
"""

import argparse
import ast
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "tools" / "failopen-baseline.json"

# `complexcheck.py`'s SKIP list, verbatim - vendored, generated, not ours.
SKIP = ("managed_components/", "/build/", "node_modules/",
        "lumilang/engine/theme/", "plugin/host/render/hidpi/fonts/", "lumilang/engine/generated/")

# A command whose non-zero exit means "this did not happen", so an empty
# stdout from it is never a real answer. `grep`, `ls`, `test` and friends are
# deliberately absent: exit 1 is a routine result for them, not a failure.
STATUS_BEARING = ("git", "gh", "kubectl", "docker", "curl", "wget",
                  "idf.py", "cmake", "ninja", "npm", "node",
                  "python3", "python")

_SH_HEAD = "|".join(re.escape(c) for c in STATUS_BEARING)
# `$( cmd ... | ... )` - the substitution takes the LAST stage's status, so
# `cmd`'s is masked. `[^()|]` keeps the match inside one substitution AND
# stops it crossing a `||`, which is the correct handling of this hazard and
# what the two lines above the seed-template one already do: in
# `$(git a || b | wc -l)` the `||` observes git's status and `|` pipes only
# `b`, so there is nothing to report. `(?!\|)` then rejects the `|| echo
# EMPTY` form itself.
SH_PIPE = re.compile(r"\$\(\s*(?:%s)\b[^()|]*\|(?!\|)" % _SH_HEAD)
SET_LINE = re.compile(r"^\s*set\s+-")

SHELL_EXTS = (".sh", ".bash")
EMBEDS_SHELL_EXTS = (".yml", ".yaml")
SOURCE_EXTS = (".py",) + SHELL_EXTS + EMBEDS_SHELL_EXTS

PY_RUN = "py-run-status"
SH_PIPE_ID = "sh-pipe-status"


# --------------------------------------------------------------- the corpus

class Unreadable(Exception):
    """The corpus could not be read, so there is no pass or fail to report.

    Its own exit code (2, not `check`'s 1), because this file exists to say
    that "I could not look" and "I looked and found nothing" are different
    answers, and a checker that conflated them would be the joke.
    """


def tracked():
    """Every tracked file this check grades, as repo-relative paths."""
    out = subprocess.run(["git", "-C", str(ROOT), "ls-files"],
                         capture_output=True, text=True)
    if out.returncode != 0:
        raise Unreadable("`git ls-files` exited %d:\n%s"
                         % (out.returncode, out.stderr.strip()))
    for name in out.stdout.splitlines():
        if name and not any(s in "/" + name for s in SKIP):
            yield name


def _is_shell(rel, text):
    return rel.endswith(SHELL_EXTS) or (text.startswith("#!")
                                        and "sh" in text.split("\n", 1)[0])


# ------------------------------------------------------------ python: AST

def _run_call(node):
    """The `subprocess.run(...)` Call at `node`, or None."""
    if not isinstance(node, ast.Call):
        return None
    f = node.func
    if isinstance(f, ast.Attribute) and f.attr == "run" and \
            isinstance(f.value, ast.Name) and f.value.id == "subprocess":
        return node
    return None


def _checked(call):
    return any(k.arg == "check" and isinstance(k.value, ast.Constant)
               and k.value.value is True for k in call.keywords)


def _own_nodes(scope):
    """Every node in `scope` that is not inside a nested function.

    `ast.walk` would descend into them, and then a name bound in one
    function and a `.returncode` read on the same name in its sibling would
    exempt each other.
    """
    out = []
    stack = list(ast.iter_child_nodes(scope))
    while stack:
        n = stack.pop()
        out.append(n)
        if not isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef)):
            stack.extend(ast.iter_child_nodes(n))
    return out


def _inline_reads(own):
    """`subprocess.run(...).stdout` - the result is dropped on the spot, so
    the status is unreachable, not merely unread."""
    for node in own:
        if not isinstance(node, ast.Attribute) or node.attr not in ("stdout", "stderr"):
            continue
        call = _run_call(node.value)
        if call is not None and not _checked(call):
            yield node.lineno


def _run_binds(own):
    """name -> every line binding it to an unchecked `subprocess.run`.

    Every line, not just the last: `tools/wasmlint.py` reuses `r` for two
    cppcheck invocations in one function and both are the same defect.
    """
    bound = {}
    for n in own:
        if not isinstance(n, ast.Assign) or len(n.targets) != 1:
            continue
        target, call = n.targets[0], _run_call(n.value)
        if isinstance(target, ast.Name) and call is not None and not _checked(call):
            bound.setdefault(target.id, []).append(n.lineno)
    return bound


def _attr_use(own, names):
    """(names whose output is read, names whose status is read).

    Flow-insensitive, and deliberately so: one `returncode` read anywhere in
    the scope exempts every bind of that name, so rebinding `r` and checking
    only the first is a miss. A ratchet would rather under-report than cry
    wolf - but it is a miss, not a guarantee, which is why this is written
    down and not left to be inferred from a green run.
    """
    read, statused = set(), set()
    for n in own:
        if not isinstance(n, ast.Attribute) or not isinstance(n.value, ast.Name):
            continue
        if n.value.id not in names:
            continue
        if n.attr in ("stdout", "stderr"):
            read.add(n.value.id)
        elif n.attr in ("returncode", "check_returncode"):
            statused.add(n.value.id)
    return read, statused


def _bound_reads(own):
    """`r = subprocess.run(...)`, `r.stdout` read, `r.returncode` never."""
    bound = _run_binds(own)
    read, statused = _attr_use(own, bound)
    for name, linenos in bound.items():
        if name in read and name not in statused:
            yield from linenos


def scan_python(rel, text):
    """Findings in one .py file, as (detector, lineno)."""
    if "subprocess" not in text:  # every detector needs a `subprocess.run` Call; skips the parse @req PLAB-37
        return
    try:
        tree = ast.parse(text)
    except SyntaxError:
        return
    scopes = [tree] + [n for n in ast.walk(tree)
                       if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef))]
    seen = set()
    for scope in scopes:
        own = _own_nodes(scope)
        for line_number in list(_inline_reads(own)) + list(_bound_reads(own)):
            if line_number not in seen:
                seen.add(line_number)
                yield (PY_RUN, line_number)


# -------------------------------------------------------------- shell: regex

# A remote script - `kubectl exec ... -- bash -lc '...'` - runs in someone
# else's shell, which the caller's `set -o pipefail` never reaches. The scan
# stops at the opening quote rather than walking to the top of the file.
#
# Positional-only was unstable, not just imprecise: deleting an unrelated
# remote script (PR #702) silently un-flagged four real `labctl` findings.
# Losing findings when an unrelated line moves is this tool's own failure
# mode. CI-14.
REMOTE_OPEN = re.compile(r"-l?c\s+'")


def _scope_floors(lines):
    """The lowest line index the pipefail scan may reach, for each line."""
    floors, floor, inside = [], 0, False
    for i, line in enumerate(lines):
        floors.append(floor)
        odd = line.count("'") % 2 == 1
        if not inside and odd and REMOTE_OPEN.search(line):
            inside, floor = True, i + 1
        elif inside and odd:
            inside, floor = False, 0
    return floors


def _pipefail_before(lines, idx, floor=0):
    """Does the nearest preceding real `set -...` line ask for pipefail?

    Nearest-preceding rather than file-wide, and never below `floor`, which is
    the enclosing remote script when there is one. A heuristic, and it says so:
    a `set -o pipefail` reached by sourcing another file is invisible here.
    """
    for j in range(idx, floor - 1, -1):
        if SET_LINE.match(lines[j]):
            return "pipefail" in lines[j]
    return False


def scan_shell(rel, text):
    """Findings in one shell (or shell-carrying YAML) file."""
    lines = text.split("\n")
    floors = _scope_floors(lines)
    for i, line in enumerate(lines):
        if line.lstrip().startswith("#"):
            continue
        if SH_PIPE.search(line) and not _pipefail_before(lines, i, floors[i]):
            yield (SH_PIPE_ID, i + 1)


# ------------------------------------------------------------------ findings

def _snippet(text, lineno):
    return " ".join(text.split("\n")[lineno - 1].split())[:160]


def key(rel, detector, snippet):
    """Content-keyed, `commentcheck.py`'s reasoning: a line that moves is not
    a new finding, an edited line is. Two byte-identical offending lines in
    one file therefore collapse to one entry - the ratchet's own blind spot,
    stated rather than left to be discovered.
    """
    h = hashlib.sha1(snippet.encode()).hexdigest()[:10]
    return f"{rel}::{detector}::{h}"


def findings():
    """Every finding in the tree, {key: {file, line, detector, snippet}}."""
    out = {}
    for rel in tracked():
        path = ROOT / rel
        try:
            text = path.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError) as e:
            # A tracked `.png` or an LFS pointer is not source and skipping it
            # is an answer. A `.py` this cannot read is not - that is the
            # corpus being short of a file nobody was told about.
            if rel.endswith(SOURCE_EXTS):
                raise Unreadable(f"{rel}: {e}") from e
            continue
        hits = []
        if rel.endswith(".py"):
            hits += scan_python(rel, text)
        if _is_shell(rel, text) or rel.endswith(EMBEDS_SHELL_EXTS):
            hits += scan_shell(rel, text)
        for detector, lineno in hits:
            snip = _snippet(text, lineno)
            out[key(rel, detector, snip)] = {
                "file": rel, "line": lineno,
                "detector": detector, "snippet": snip,
            }
    return out


# ------------------------------------------------------------- subcommands

def load_baseline(path):
    if not path.exists():
        return None
    return json.loads(path.read_text())["findings"]


def write_baseline(path, found):
    body = {k: {"file": v["file"], "detector": v["detector"],
                "snippet": v["snippet"]} for k, v in sorted(found.items())}
    path.write_text(json.dumps({"version": 1, "findings": body},
                               indent=2, sort_keys=True) + "\n")


def _report(new, gone, base):
    for k in sorted(new):
        v = new[k]
        print(f"  {v['file']}:{v['line']}  [{v['detector']}]\n      {v['snippet']}")
    if new:
        print(f"\nNEW ({len(new)}): a command's exit status is discarded and "
              "its output used as data.\nAn empty result here means "
              '"I could not look", not "I looked and found nothing" - '
              "test\nthe status, or `set -o pipefail`. CI-14.")
    if gone:
        print(f"\nFIXED ({len(gone)}), so the baseline is stale - "
              "`record` it in this same change:")
        for k in sorted(gone):
            print(f"  {base[k]['file']}  {base[k]['snippet']}")


def cmd_check(_args):
    base = load_baseline(BASELINE)
    if base is None:
        print(f"failopencheck: no baseline at {BASELINE}. `record` writes one.")
        return 2
    found = findings()
    new = {k: v for k, v in found.items() if k not in base}
    gone = [k for k in base if k not in found]
    _report(new, gone, base)
    if new or gone:
        return 1
    print(f"ok - {len(found)} discarded exit status(es), all baselined, "
          "none new")
    return 0


def cmd_show(_args):
    found = findings()
    for k in sorted(found, key=lambda k: (found[k]["file"], found[k]["line"])):
        v = found[k]
        print(f"{v['file']}:{v['line']}  [{v['detector']}]  {v['snippet']}")
    print(f"\n{len(found)} finding(s)")
    return 0


def cmd_record(_args):
    found = findings()
    write_baseline(BASELINE, found)
    print(f"wrote {BASELINE}: {len(found)} finding(s)")
    return 0


# ------------------------------------------------------------------ selftest

# Each fixture is a real 2026-09-19 defect or its corrected form, so a green
# selftest means the check fires on the cases that motivated it rather than
# on something invented to be easy.
FIXTURES = [
    ("seed-template (the lab read clean)", "sh", True, """set -e
dirty="$(git -C /workspace status --porcelain 2>/dev/null | wc -l)"
"""),
    ("the same line, under pipefail", "sh", False, """set -euo pipefail
dirty="$(git -C /workspace status --porcelain 2>/dev/null | wc -l)"
"""),
    ("the fallback the two neighbouring lines had", "sh", False, """set -e
head="$(git -C /workspace rev-parse --short HEAD 2>/dev/null || echo EMPTY)"
"""),
    ("prgate's unreachable status", "py", True, """import subprocess
def f(root):
    return subprocess.run(["git", "-C", root, "rev-parse", "HEAD"],
                          capture_output=True, text=True).stdout.strip()
"""),
    ("bound, and the status never read", "py", True, """import subprocess
def f(tool, archive):
    r = subprocess.run([tool, "-A", archive], capture_output=True, text=True)
    return [ln for ln in r.stdout.splitlines()]
"""),
    ("bound, and the status read", "py", False, """import subprocess
def f(tool, archive):
    r = subprocess.run([tool, "-A", archive], capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit("could not measure")
    return [ln for ln in r.stdout.splitlines()]
"""),
    ("check=True, so it raises", "py", False, """import subprocess
def f(root):
    r = subprocess.run(["git", "-C", root, "status"], check=True,
                       capture_output=True, text=True)
    return r.stdout
"""),
    ("a comment is not code", "sh", False, """set -e
# dirty="$(git status --porcelain | wc -l)" - what we used to do
"""),
]


def _fixture_hits(kind, body):
    if kind == "py":
        return list(scan_python("fixture.py", body))
    return list(scan_shell("fixture.sh", body))


def cmd_selftest(_args):
    bad = 0
    for name, kind, should_fire, body in FIXTURES:
        hits = _fixture_hits(kind, body)
        ok = bool(hits) == should_fire
        bad += 0 if ok else 1
        want = "fires" if should_fire else "quiet"
        print(f"{'ok  ' if ok else 'FAIL'} {want:5}  {name}"
              f"{'' if ok else f'  -> {hits}'}")
    # NOT `if real.exists():`. That was the first draft, and it is this file's
    # own subject matter: a missing fixture would have skipped the one
    # assertion that reads committed code, and the selftest would have gone
    # green having tested nothing but its own string literals.
    real = ROOT / "k8s" / "esp32-lab" / "seed-template.yml"
    try:
        hits = list(scan_shell(str(real), real.read_text()))
    except OSError as e:
        hits, note = [], f"  -> could not read it: {e}"
    else:
        note = "" if hits else "  -> fixed? `record`, and move this fixture"
    bad += 0 if hits else 1
    print(f"{'ok  ' if hits else 'FAIL'} fires  the real "
          f"k8s/esp32-lab/seed-template.yml line{note}")
    if bad:
        print(f"\n{bad} selftest failure(s)")
        return 1
    print("\nselftest: the check fires on the real defects and stays quiet "
          "on their corrected forms")
    return 0


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    for name, fn in (("check", cmd_check), ("show", cmd_show),
                     ("record", cmd_record), ("selftest", cmd_selftest)):
        sub.add_parser(name).set_defaults(fn=fn)
    args = p.parse_args(argv)
    try:
        return args.fn(args)
    except Unreadable as e:
        print(f"failopencheck: {e}\nRefusing rather than reporting a pass it "
              "did not measure.", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
