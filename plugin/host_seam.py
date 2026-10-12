#!/usr/bin/env python3
"""host_seam - PLG-30's one question, asked one way.

PLG-30 says the seam between the panel and the host is `board.h` and the shim
headers. A host conditional in `panel/main` means the sources the host tier
compiles are not the sources the panel runs, which is the one way a harness
can be green and worthless at the same time.

Two programs ask that question - `plugin/host/harness.py doctor` reports it
as part of its environment report, `plugin/test/test_boundaries.py` fails the
build on it - and they asked it differently, in both halves:

  * THE FILE LIST. harness.py read (".c", ".inc"); test_boundaries.py read
    (".c", ".h", ".inc"). So panel/main's 17 headers were policed by one and
    not the other, and a conditional in lumilang_internal.h or panel.h would
    have failed the build while the harness reported it absent.

  * THE EXPRESSION. harness.py tested for the substrings "ifdef HOST" and
    "ifndef HOST"; test_boundaries.py matched a regex. They disagree in both
    directions, which `selftest` below demonstrates rather than asserts:
      - `#if defined(HOST)` is a host conditional the substring test cannot
        see (the regex catches it: `(n?def)?` matches empty, `\\s+` the
        space, `.*\\bHOST\\b` the rest);
      - `#ifdef HOSTNAME` is not one, and the substring test flags it,
        because "ifdef HOST" is a substring of "ifdef HOSTNAME".

One rule, one predicate, one list, here. Both programs call this, so a reader
can see they enforce the same thing without comparing two expressions.

The regex is the one test_boundaries.py has been running in CI, character for
character. Between two live expressions the stronger one is the safe thing to
unify on, and an expression nobody has run is not a third option.

Known limit, stated rather than quietly widened: `#elif defined(HOST)` is
matched by neither the old pair nor this. Widening it changes what the rule
refuses, which belongs in a commit that says so and re-reads panel/main.

@req PLG-30
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PANEL_MAIN = ROOT / "panel" / "main"
LUMILANG_DIRS = (ROOT / "lumilang" / "engine", ROOT / "lumilang" / "include")   # the engine, moved out of panel/main

# What this rule reads. `.h` because a conditional in a header reaches every
# file that includes it, and `.inc` because lumilang.c is an amalgamation whose
# parts are compiled only through it (#215) - on `.c` alone this scan lost
# most of the renderer without failing.
SUFFIXES = (".c", ".h", ".inc")

# Verbatim from test_boundaries.py, which is where it has been enforced.
CONDITIONAL = re.compile(r"#\s*if(n?def)?\s+.*\bHOST\b")


def sources(base=None):
    """Every panel/main and LumiLang engine source this rule reads, sorted.

    Top level only, as both callers have always scanned it: `theme/` is
    lv_font_conv output and `generated/` is lumilanggen.py's, and neither is
    hand-written code anybody could put a conditional in.
    """
    bases = (PANEL_MAIN, *LUMILANG_DIRS) if base is None else (base,)
    return sorted(f for b in bases for f in b.glob("*") if f.suffix in SUFFIXES and f.is_file())


def offenders(paths):
    """Those of `paths` that carry a host conditional."""
    return [f for f in paths if CONDITIONAL.search(f.read_text())]


def selftest():
    """The unification, demonstrated on constructed input.

    It has to be constructed: panel/main carries no host conditional at all,
    so the guilty count is 0 under both expressions and a count that does not
    move is not evidence that the predicate widened.

    Each case is (text, what the old substring test said, what this says).
    """
    def substring(text):                    # what harness.py asked before #234
        return "ifdef HOST" in text or "ifndef HOST" in text

    cases = [
        ("#ifdef HOST\n", True, True),
        ("#ifndef HOST\n", True, True),
        ("  #  ifdef HOST\n", True, True),
        # Caught now and missed before: the false negative that made the
        # harness's "no host conditional" claim weaker than it sounded.
        ("#if defined(HOST)\n", False, True),
        ("#if !defined(HOST)\n", False, True),
        ("#  if defined (HOST)\n", False, True),
        ("#if PANEL_SIM && defined(HOST)\n", False, True),
        # Refused now and flagged before: the false positive on the other
        # side of the same disagreement.
        ("#ifdef HOSTNAME\n", True, False),
        # Neither, and neither said otherwise.
        ("static int host_pins;\n", False, False),
        ("/* HOST is not a conditional here */\n", False, False),
    ]

    bad, widened, narrowed = 0, [], []
    for text, was, now in cases:
        got_old, got_new = substring(text), bool(CONDITIONAL.search(text))
        if (got_old, got_new) != (was, now):
            bad += 1
            print(f"  {text.strip()!r}: substring {got_old} (wanted {was}), "
                  f"host_seam {got_new} (wanted {now})")
        elif now and not was:
            widened.append(text.strip())
        elif was and not now:
            narrowed.append(text.strip())

    if bad:
        print(f"host_seam selftest: {bad} case(s) disagree - the predicate is "
              f"not what this file says it is.")
        return 1
    print(f"host_seam selftest: {len(cases)} cases, "
          f"{len(sources())} panel/main source(s) this rule reads.\n"
          f"  now caught, missed by the substring test: {', '.join(widened)}\n"
          f"  now refused, flagged by the substring test: {', '.join(narrowed)}")
    return 0


if __name__ == "__main__":
    sys.exit(selftest())
