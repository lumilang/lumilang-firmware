#!/usr/bin/env python3
"""test_flashcost - the flash CSV's ledger, delta table and bisect trigger on fake rows; no build.  @req MEA-1"""
import os
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import flashcost as fc                                     # noqa: E402
import memhistory as mh                                    # noqa: E402


def row(commit, target, text, data=0, bin_bytes=0, status="ok", pr="", subject="t"):
    r = {k: "" for k in fc.COLUMNS}
    r.update(commit=commit, commit_date="2026-09-0" + commit[-1], subject=subject, pr=pr, target=target, set=fc.SET,
             status=status, text=text, data=data, bss=0, bin_bytes=bin_bytes)
    return r


class Flash(unittest.TestCase):
    def test_a_step_under_the_threshold_is_not_a_ledger_row(self):
        rows = [row("c1", "esp32s3", 1000), row("c2", "esp32s3", 1010), row("c3", "esp32s3", 1100, pr="7", subject="fix")]
        self.assertEqual(list(fc.deltas(rows)), ["c3"])

    def test_ledger_is_per_target_and_sorted_by_size(self):
        rows = [row("c1", "esp32s3", 1000), row("c1", "esp32c3", 900),
                row("c2", "esp32s3", 1100, subject="big", pr="9"), row("c2", "esp32c3", 900),
                row("c3", "esp32s3", 1100), row("c3", "esp32c3", 950, subject="small")]
        lines = fc.ledger(rows).splitlines()
        self.assertIn("big", lines[2])
        self.assertIn("+100", lines[2])
        self.assertIn("#9", lines[2])
        self.assertIn("small", lines[3])

    def test_a_step_over_several_commits_is_marked_a_range(self):
        rows = [row("c1", "esp32s3", 1000), row("c2", "esp32s3", 1100)]
        self.assertNotIn("(of", fc.ledger(rows, lambda p, c: 1))
        self.assertIn("+100 (of 5)", fc.ledger(rows, lambda p, c: 5))

    def test_not_ok_rows_never_make_a_delta(self):
        rows = [row("c1", "esp32s3", 1000), row("c2", "esp32s3", 0, status="build_failed"), row("c3", "esp32s3", 1000)]
        self.assertEqual(fc.deltas(rows), {})

    def test_bisect_trigger_is_status_or_bytes(self):
        a, b = {("t", "x"): row("c1", "t", 100)}, {("t", "x"): row("c2", "t", 110)}
        self.assertFalse(fc.differs(a, b))
        b[("t", "x")]["text"] = 200
        self.assertTrue(fc.differs(a, b))
        b[("t", "x")].update(text=100, status="refused")
        self.assertTrue(fc.differs(a, b))

    def test_bisect_steps_past_a_commit_that_does_not_build(self):
        text = {"c0": 100, "c1": 100, "c2": 100, "c3": 0, "c4": 500, "c5": 500, "c6": 500, "c7": 500}

        class Fake:
            store = type("S", (), {"has": lambda _, c: c in seen})()

            def at(self, c):
                return {("t", "x"): seen[c]}

            def measure(self, c):
                if c not in seen:
                    built.append(c)
                    seen[c] = row(c, "t", text[c], status="build_failed" if c == "c3" else "ok")

        seen, built = {}, []
        f = Fake()
        f.measure("c0"), f.measure("c7")
        self.assertEqual(fc.resolve(f, list(text)), [(2, 4)])
        self.assertEqual(built, ["c0", "c7", "c3", "c4", "c2"])

    def test_delta_table_says_when_it_cannot_compare(self):
        t = fc.table("base", "head", {"esp32s3": row("a", "esp32s3", 100, bin_bytes=50)},
                     {"esp32s3": row("b", "esp32s3", 150, bin_bytes=70), "esp32c3": row("b", "esp32c3", 1)})
        self.assertIn("| esp32s3 | text | 100 | 150 | +50 |", t)
        self.assertIn("not comparable", t)

    def test_store_dedupes_on_commit_target_set(self):
        s = mh.Store("/nonexistent/f.csv", None, fc.COLUMNS, fc.key)
        self.assertEqual(s.add([row("c1", "esp32s3", 1), row("c1", "esp32c3", 1)]), 2)
        self.assertEqual(s.add([row("c1", "esp32s3", 9)]), 0)

    def test_two_positional_arguments_mean_diff(self):
        self.assertEqual(fc.normalise(["origin/main", "HEAD", "--md"]), ["diff", "origin/main", "HEAD", "--md"])
        self.assertEqual(fc.normalise(["ledger"]), ["ledger"])
        self.assertEqual(fc.normalise(["--csv", "x", "a", "b"]), ["--csv", "x", "diff", "a", "b"])
        self.assertEqual(fc.normalise(["record", "--pr", "7"]), ["record", "--pr", "7"])


class Stale(unittest.TestCase):
    def test_all_zero_with_changed_inputs_is_refused(self):
        a = {"esp32s3": row("a", "esp32s3", 100, bin_bytes=5)}
        a["esp32s3"]["flash_bytes"] = 7
        b = {"esp32s3": dict(a["esp32s3"], commit="b")}
        with self.assertRaises(SystemExit) as e:
            fc.refuse_all_zero("a", "b", a, b, " 1 file changed\n lumilang/engine/luminode.c | 2 +-")
        self.assertIn("stale", str(e.exception))
        fc.refuse_all_zero("a", "b", a, b, "")                      # nothing changed: zero is the right answer
        b["esp32s3"]["flash_bytes"] = 1031
        fc.refuse_all_zero("a", "b", a, b, "x")                     # a real +1 KB passes

    def test_checkout_makes_changed_files_newer_than_the_build(self):
        import tempfile
        import time
        with tempfile.TemporaryDirectory() as d:
            wt = Path(d)
            g = lambda *x: mh.sh(["git", *x], cwd=wt, check=True).stdout          # noqa: E731
            g("init", "-q")
            g("config", "user.email", "a@b")
            g("config", "user.name", "a")
            (wt / "f.c").write_text("1")
            g("add", "f.c")
            g("commit", "-qm", "one")
            (wt / "f.c").write_text("2")
            g("commit", "-qam", "two")
            built = time.time()                                   # an object compiled just now
            fc.touch_changed(wt, "HEAD~1", "HEAD")
            self.assertGreater((wt / "f.c").stat().st_mtime, built + 1)

    def test_refuse_all_zero_needs_at_least_one_ok_pair_to_call_it_stale(self):
        """#3149: all() over zero (status, status) pairs that are both "ok" is vacuously True, so a
        pair that never built at all (both build_failed, or one left as stale_build) must not be
        read as "identical figures" - there is nothing to compare, which table() says more plainly."""
        a = {"esp32s3": row("a", "esp32s3", 100, status="build_failed")}
        b = {"esp32s3": row("b", "esp32s3", 100, status="build_failed")}
        fc.refuse_all_zero("a", "b", a, b, " 1 file changed\n panel/main/x.c | 2 +-")   # does not raise

    def test_an_ok_build_whose_elf_predates_the_build_is_rebuilt_clean(self):
        """#3149: build_image must not trust an "ok" status at face value - ninja can report success
        while leaving the previous commit's panel.elf untouched. A forced clean rebuild that does
        relink recovers a real, comparable measurement rather than a stale one."""
        import tempfile
        import time
        import unittest.mock
        with tempfile.TemporaryDirectory() as tmp:
            stale, fresh = Path(tmp) / "stale", Path(tmp) / "fresh"
            for d, mtime in ((stale, time.time() - 3600), (fresh, time.time() + 10)):
                d.mkdir()
                (d / "panel.elf").write_text("x")
                os.utime(d / "panel.elf", (mtime, mtime))
            calls = []

            def fake_run(wt, target):
                calls.append((wt, target))
                return ("ok", stale if len(calls) == 1 else fresh, 1.0, "")

            with unittest.mock.patch.object(fc, "_run_idf_build", fake_run):
                status, bdir, secs, why = fc.build_image(Path(tmp), "esp32s3")
            self.assertEqual(status, "ok")
            self.assertEqual(bdir, fresh)
            self.assertEqual(len(calls), 2)                        # the stale result forced one retry
            self.assertFalse(stale.exists())                       # wiped, not left to fool the next build

    def test_a_build_still_stale_after_a_clean_rebuild_is_refused_not_reported(self):
        """If even a from-scratch rebuild leaves panel.elf predating the build, flashcost must give
        up loudly (status stale_build, no builddir) rather than hand back a row that looks real."""
        import tempfile
        import unittest.mock
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp) / "set"

            def fake_run(wt, target):                              # every attempt still comes back stale
                d.mkdir(exist_ok=True)
                (d / "panel.elf").write_text("x")
                os.utime(d / "panel.elf", (1000, 1000))
                return ("ok", d, 1.0, "")

            with unittest.mock.patch.object(fc, "_run_idf_build", fake_run):
                status, bdir, secs, why = fc.build_image(Path(tmp), "esp32s3")
            self.assertEqual(status, "stale_build")
            self.assertIsNone(bdir)
            self.assertIn("did not change", why)


if __name__ == "__main__":
    unittest.main()
