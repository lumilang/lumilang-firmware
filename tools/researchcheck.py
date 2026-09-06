#!/usr/bin/env python3
"""researchcheck — does every research/ citation the register makes resolve?

`requirements.yml` and `requirements/*.md` cite investigation reports as the
evidence behind a `next`/`done` claim, an accept line, or a corrected
recommendation. Most of those citations are written `~/research/<file>.md` —
a path under a pod-local, uncommitted working directory (see `CLAUDE.md`) —
by habit, even where a committed copy now also exists at `research/<file>.md`
at the repository root. CLAUDE.md's doctrine (the paragraph beginning "The
same rule applies to a narrative finding", extending MEA-1/`benchmarks/`'s
own trigger) says a report a register entry cites is committed to
`research/` once the citation exists. `research/README.md` explains the
directory and carries the citation table this was checked against on
2026-09-04.

What this checks: every `research/<name>` reference this register makes,
however it is spelled (`~/research/X.md` or `research/X.md`), resolves to a
real, non-empty file at `research/<name>` relative to the repository root.
CI cannot see `~/research/` at all — a pod's home directory does not exist on
a GitHub Actions runner — so this is necessarily a check against the
committed copy, not against whichever pod wrote the original.

What it cannot check: that the committed file is an accurate, current, or
faithful copy of whatever a pod's `~/research/` holds today, or that the
citation's surrounding claim is still true of the file it points at. It can
only tell you the file exists, is committed, and is not empty — the same
narrow claim `benchcheck.py` makes about a benchmark record's fields, not
about whether any of it is true.

A register citation can be split across a line by the register's own prose
wrapping (the way `need:`/`note:` blocks wrap words), so the filename itself
can be broken mid-word by a hard line break, e.g.:

    See `~/research/lumilang-render-double-tree-
    fix.md` for the investigation.

A regex applied line by line would silently fail to see that citation at
all — not report it as missing, just never notice it exists, which is worse
than a false positive because a green run then means nothing. So every file
is joined before matching: a line ending in `-` is joined to the next with
no separator (undoing exactly this kind of wrap), everything else is joined
with a single space, and a per-character line map lets a match in the joined
text be reported against its real line in the real file.

Findings are printed as `%f:%l:%c: %m` lines — the simplest errorformat
reviewdog understands (`-efm='%f:%l:%c: %m'`), interleaved with a
human-readable summary that does not match that pattern; reviewdog skips
whatever it cannot parse, so one output serves both readers without a format
flag. rdjson was the other option MEA-1's sibling tools (`benchcheck.py`)
had no need to reach for either, and errorformat is one line of shell to
produce from Python without a JSON writer's ceremony to keep in sync with
the schema, so it stays that.

    researchcheck check       every citation in requirements.yml/requirements/*.md
    researchcheck selftest    build a scratch register, break it three ways,
                              confirm each is caught

`selftest` is here for the reason `benchcheck.py`'s own docstring gives:
a harness must be shown able to fail before a pass from it counts, and this
one checks a scratch register + scratch `research/` directory it builds
itself in a temp dir, not the real tree, so it can break things safely.

Exit status: 0 every citation resolves, 1 at least one does not, 2 the
question could not be asked (no requirements.yml to read). 2 is deliberately
not 0, for the reason idfcheck.py gives: "I could not check" and "I checked
and it is fine" are different answers and CI should be able to tell them
apart.

@req CI-7
"""
import argparse
import re
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RESEARCH = "research"

# `~/research/X.md` or `research/X.md`, with or without a leading path
# segment (`../research/X.md` shows up nowhere today, but a citation moved
# into a deeper prose tree shouldn't silently stop matching). The leading
# negative lookbehind keeps this from firing inside a longer identifier that
# merely ends in "research/" — none exist today, but a check that only works
# because nothing has tried to break it yet is not a check.
#
# The filename group allows nested path segments for the same reason: no
# citation today points below research/ directly, but the pattern should not
# have to change the day one does.
CITATION_RE = re.compile(
    r"(?<![A-Za-z0-9_])(?:~/)?research/((?:[\w.-]+/)*[\w.-]+\.md)"
)


@dataclass(frozen=True)
class Citation:
    path: str        # relative to the scanned root, e.g. "requirements/HW-18.md"
    line: int         # 1-based, in the ORIGINAL file
    filename: str      # what follows "research/", e.g. "mbedtls-psram-offload-fix.md"


def _joined_text_and_linemap(text):
    """The file's text with line-wraps undone, and a same-length list mapping
    each character of the result back to its 1-based line in `text`.

    A line ending in `-` is joined to the next with nothing between them —
    the one shape of wrap that can split a filename mid-word, per the
    docstring's example. Every other line boundary becomes a single space,
    which is enough to keep two citations on adjacent lines from merging
    into one and is not trying to reconstruct readable prose."""
    out_chars = []
    out_lines = []
    prev_ended_hyphen = False
    for lineno, line in enumerate(text.split("\n"), start=1):
        if out_chars and not prev_ended_hyphen:
            out_chars.append(" ")
            out_lines.append(lineno)
        for ch in line:
            out_chars.append(ch)
            out_lines.append(lineno)
        prev_ended_hyphen = line.endswith("-")
    return "".join(out_chars), out_lines


def _register_files(root):
    """requirements.yml and every requirements/*.md under `root`, in the
    order a reader would meet them. Missing pieces contribute nothing rather
    than raising — `find_citations` is what decides whether that absence
    means "could not be asked"."""
    out = []
    reg = root / "requirements.yml"
    if reg.is_file():
        out.append(reg)
    prose_dir = root / "requirements"
    if prose_dir.is_dir():
        out += sorted(prose_dir.glob("*.md"))
    return out


def find_citations(root):
    """Every research/ citation in requirements.yml or requirements/*.md
    under `root`, as a list of Citation, in file then line order. Returns
    None if there is no requirements.yml at all — the register could not be
    read, which `cmd_check` turns into exit 2."""
    reg = root / "requirements.yml"
    if not reg.is_file():
        return None
    out = []
    for path in _register_files(root):
        try:
            text = path.read_text(errors="replace")
        except OSError:
            continue
        joined, linemap = _joined_text_and_linemap(text)
        for m in CITATION_RE.finditer(joined):
            out.append(Citation(
                path=str(path.relative_to(root)),
                line=linemap[m.start()],
                filename=m.group(1),
            ))
    return out


def unresolved(root, citations):
    """{filename: reason} for every cited filename with no real, non-empty
    file at research/<filename>. Checked once per unique filename — the
    reason a ten-line register citing the same missing report five times
    should read as one gap, not five."""
    bad = {}
    for filename in dict.fromkeys(c.filename for c in citations):
        target = root / RESEARCH / filename
        if not target.is_file():
            bad[filename] = f"no file at {RESEARCH}/{filename}"
        elif not target.read_text(errors="replace").strip():
            bad[filename] = f"{RESEARCH}/{filename} exists but is empty"
    return bad


def cmd_check(_args):
    citations = find_citations(ROOT)
    if citations is None:
        print(f"researchcheck: could not check — no {ROOT / 'requirements.yml'}",
              file=sys.stderr)
        return 2
    if not citations:
        print("researchcheck: ok — 0 research/ citations found in the register")
        return 0

    bad = unresolved(ROOT, citations)
    if not bad:
        names = len(set(c.filename for c in citations))
        print(f"researchcheck: ok — {len(citations)} citation(s) of {names} "
              f"file(s), all resolve under {RESEARCH}/")
        return 0

    for c in citations:
        if c.filename in bad:
            print(f"{c.path}:{c.line}:1: research citation not committed — "
                  f"{bad[c.filename]} (cited here as `research/{c.filename}` "
                  f"or `~/research/{c.filename}`)")

    print(f"\nresearchcheck: {len(bad)} of "
          f"{len(set(c.filename for c in citations))} cited file(s) do not "
          f"resolve under {RESEARCH}/:")
    for filename, reason in bad.items():
        sites = [c for c in citations if c.filename == filename]
        cited_at = ", ".join(f"{c.path}:{c.line}" for c in sites)
        print(f"  {filename}: {reason} (cited at {cited_at})")
    print(f"\n  A citation to research/<name> needs a committed copy at "
          f"that path before it merges —\n  see research/README.md and "
          f"CLAUDE.md's \"same rule applies to a narrative finding\"\n  "
          f"paragraph (MEA-1's trigger, extended to reports).")
    return 1


# --- selftest --------------------------------------------------------------
# A scratch register + scratch research/ this builds itself, in a temp dir,
# so breaking it is safe. The rule this answers is the one this project's own
# tools state everywhere: a harness passing on the first run is evidence it
# ran, not evidence it works. @req CI-7

def _build_good_tree(root):
    (root / "requirements").mkdir()
    (root / RESEARCH).mkdir()
    (root / "requirements.yml").write_text(
        "# scratch register for researchcheck's own selftest\n"
        "meta:\n  project: scratch\n"
    )
    (root / "requirements" / "GOOD-1.md").write_text(
        "# GOOD-1 — scratch entry\n\n"
        "## need\n\n"
        "The measurement behind this is `~/research/scratch-good.md`, taken "
        "on a real pod.\n"
    )
    (root / RESEARCH / "scratch-good.md").write_text(
        "Real findings, not a placeholder.\n"
    )


BREAKS = (
    ("a citation to a file that was never committed",
     lambda root: (root / RESEARCH / "scratch-good.md").unlink()),
    ("a citation to a file that was committed empty",
     lambda root: (root / RESEARCH / "scratch-good.md").write_text("")),
    ("a citation split across a wrapped line, naming a file that does not "
     "exist",
     lambda root: (root / "requirements" / "GOOD-1.md").write_text(
         "# GOOD-1 — scratch entry\n\n"
         "## need\n\n"
         "The measurement behind this is `~/research/scratch-wrapped-\n"
         "missing.md`, filed the same week and never committed.\n"
     )),
)


def cmd_selftest(_args):
    bad = 0

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        _build_good_tree(root)
        gap = unresolved(root, find_citations(root))
        if gap:
            bad += 1
            print(f"  FAIL  the unmodified scratch register does not pass — "
                  f"the control itself is broken: {gap}")
        else:
            print("  ok    the unmodified scratch register passes")

    for what, mutate in BREAKS:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _build_good_tree(root)
            mutate(root)
            gap = unresolved(root, find_citations(root))
            if gap:
                print(f"  ok    caught: {what}")
            else:
                bad += 1
                print(f"  FAIL  not caught: {what}")

    if bad:
        print(f"\n{bad} control(s) failed — a pass from `check` means "
              f"nothing until this is green")
        return 1
    print(f"\nok — {len(BREAKS)} deliberate breaks, all caught")
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="cmd")
    sub.add_parser("check").set_defaults(fn=cmd_check)
    sub.add_parser("selftest").set_defaults(fn=cmd_selftest)
    args = p.parse_args()
    if not getattr(args, "fn", None):
        p.print_help()
        return 2
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
