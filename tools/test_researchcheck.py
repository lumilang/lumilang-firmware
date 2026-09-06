#!/usr/bin/env python3
"""test_researchcheck — the gate that says a cited report is committed, checked.

`researchcheck check` is a gate, and a gate's whole value is that it is known
to close. `researchcheck selftest` covers the parsing half — it builds a
scratch register and proves `unresolved()` notices three shapes of break — but
it stops one layer short of what CI actually depends on. The job step is named
"researchcheck.py's own exit code gates this job, not reviewdog's", and nothing
proved either half of that sentence: not that `cmd_check` returns 1 rather than
printing a complaint and exiting 0, and not that the line it prints is one
reviewdog's `-efm='%f:%l:%c: %m'` can parse into a comment on the right file
and line. A finding reviewdog cannot parse is a finding nobody sees.

That was demonstrated once, by hand, on the PR that introduced CI-7: HW-16's
citation was pointed at `research/spi-flash-trim-fix-DOES-NOT-EXIST.md`, the
job went red, reviewdog posted on `requirements/HW-16.md:45`, and the commit
was reverted. A demonstration that has to be remembered and re-done is not a
check. The same break lives here instead, against a scratch tree, and runs on
every push.

No network, no register: the real tree is replaced by a temporary directory,
so this can break things safely.  @req CI-7
"""

import re
import sys
import tempfile
import unittest
from contextlib import redirect_stdout, redirect_stderr
from io import StringIO
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import researchcheck                                        # noqa: E402

# reviewdog's errorformat, as the workflow spells it: `%f:%l:%c: %m`. A
# finding is only a finding if this matches it.
EFM = re.compile(r"^([^:]+):(\d+):(\d+): (.+)$")

# The paragraph the demonstration was performed on, wrapped exactly the way
# requirements/HW-16.md wraps it. The filename is the real one; the tests that
# want the break substitute the name that was used for it.
HW16 = """# HW-16 — flash placement

## note

A Winbond-flash board falls back to the generic driver without IDF's named
warning; the `detected chip:` line still says `generic`, so the substitution
is visible, but the vendor is not named. Measured and read out of the linked
image in
`~/research/{name}`; the other five vendors do not have
this property.
"""


class Tree:
    """A scratch repository root: requirements.yml, requirements/, research/."""

    def __init__(self, tmp):
        self.root = Path(tmp)
        (self.root / "requirements").mkdir()
        (self.root / "research").mkdir()
        (self.root / "requirements.yml").write_text(
            "# scratch register\nmeta:\n  project: scratch\n")

    def requirement(self, name, text):
        (self.root / "requirements" / name).write_text(text)

    def report(self, name, text="Measured on a real board.\n"):
        (self.root / "research" / name).write_text(text)


class Gate(unittest.TestCase):
    """`cmd_check` against a scratch tree, exit code and printed lines both."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.tree = Tree(self.tmp.name)
        saved = researchcheck.ROOT
        researchcheck.ROOT = self.tree.root
        self.addCleanup(lambda: setattr(researchcheck, "ROOT", saved))

    def check(self):
        """(exit code, every line that reviewdog would parse as a finding)."""
        out, err = StringIO(), StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            code = researchcheck.cmd_check(None)
        findings = [m.groups() for m in
                    (EFM.match(ln) for ln in out.getvalue().splitlines()) if m]
        return code, findings, out.getvalue()

    # -- the control: the truthful tree the demonstration was reverted to ----

    def test_a_committed_citation_passes(self):
        self.tree.requirement("HW-16.md",
                              HW16.format(name="spi-flash-trim-fix.md"))
        self.tree.report("spi-flash-trim-fix.md")
        code, findings, _ = self.check()
        self.assertEqual(code, 0)
        self.assertEqual(findings, [],
                         "a green run must print nothing reviewdog would post")

    # -- the demonstration, kept ---------------------------------------------

    def test_the_demonstration_a_citation_with_no_committed_file(self):
        """CI-7's own proof: the exact break performed by hand on PR #159."""
        missing = "spi-flash-trim-fix-DOES-NOT-EXIST.md"
        self.tree.requirement("HW-16.md", HW16.format(name=missing))
        self.tree.report("spi-flash-trim-fix.md")     # the real one is there

        code, findings, text = self.check()

        # The job is gated on this number, so this is the assertion that
        # matters most. 1, specifically: 2 means "could not ask".
        self.assertEqual(code, 1, f"gate did not close:\n{text}")

        # Exactly one finding, parseable by the workflow's errorformat...
        self.assertEqual(len(findings), 1, f"reviewdog sees: {findings}")
        path, line, col, msg = findings[0]

        # ...pointing at the file and the real line the citation is written
        # on, which is what puts reviewdog's comment beside it. The citation
        # is on the line holding the backtick, not the line the sentence
        # started on.
        self.assertEqual(path, "requirements/HW-16.md")
        wanted = next(i for i, ln in enumerate(
            (self.tree.root / "requirements" / "HW-16.md")
            .read_text().splitlines(), start=1) if missing in ln)
        self.assertEqual(int(line), wanted)
        self.assertEqual(int(col), 1)
        self.assertIn(missing, msg)
        self.assertIn("not committed", msg)

    def test_a_citation_committed_empty_is_not_a_pass(self):
        self.tree.requirement("HW-16.md",
                              HW16.format(name="spi-flash-trim-fix.md"))
        self.tree.report("spi-flash-trim-fix.md", "")
        code, findings, _ = self.check()
        self.assertEqual(code, 1)
        self.assertIn("empty", findings[0][3])

    def test_a_citation_wrapped_mid_filename_is_still_found(self):
        """The register wraps prose, and a wrap can split a filename. A check
        that stops seeing a citation reports nothing, which reads as a pass."""
        self.tree.requirement("PLAB-20.md",
                              "# PLAB-20\n\n## note\n\n"
                              "See `~/research/lumilang-render-double-tree-\n"
                              "fix.md` for the investigation.\n")
        code, findings, text = self.check()
        self.assertEqual(code, 1, f"the wrapped citation was never seen:\n{text}")
        self.assertEqual(findings[0][0], "requirements/PLAB-20.md")
        self.assertIn("lumilang-render-double-tree-fix.md", findings[0][3])

    def test_every_site_of_one_missing_file_is_reported(self):
        """Two entries citing the same absent report are two comments, because
        reviewdog posts per line and both lines are wrong."""
        for name in ("HW-16.md", "HW-18.md"):
            self.tree.requirement(name, HW16.format(name="gone.md"))
        code, findings, _ = self.check()
        self.assertEqual(code, 1)
        self.assertEqual(sorted(f[0] for f in findings),
                         ["requirements/HW-16.md", "requirements/HW-18.md"])

    # -- "I could not check" is not "I checked and it is fine" ---------------

    def test_no_register_at_all_is_exit_2_not_0(self):
        (self.tree.root / "requirements.yml").unlink()
        code, findings, _ = self.check()
        self.assertEqual(code, 2)
        self.assertEqual(findings, [])

    def test_a_register_citing_nothing_passes(self):
        self.tree.requirement("HW-16.md", "# HW-16\n\nNo citation here.\n")
        code, findings, _ = self.check()
        self.assertEqual(code, 0)
        self.assertEqual(findings, [])


class Selftest(unittest.TestCase):
    """`researchcheck selftest` is itself a control, and it must pass."""

    def test_selftest_passes(self):
        out = StringIO()
        with redirect_stdout(out):
            self.assertEqual(researchcheck.cmd_selftest(None), 0, out.getvalue())


if __name__ == "__main__":
    unittest.main(verbosity=2)
