#!/usr/bin/env python3
"""test_memhistory - the CSV append/dedupe, the status of a render, and the bisect attribution, on fake data.

No compiler, no git history, no network: the renderer is a function and the history a list.  @req MEA-1
"""
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import memhistory as mh                                    # noqa: E402


def row(commit, date, doc="d", board="480x320", source="tree", sha="aaa", status="ok", **kw):
    r = {k: "" for k in mh.COLUMNS}
    r.update(commit=commit, commit_date=date, subject='fix "x", y', doc=doc, board=board,
             doc_source=source, doc_sha=sha, status=status, renderer_build="wasm32")
    r.update(kw)
    return r


LUMILANG = '@@LUMILANG {"ok":true,"nodes":6,"unknown_types":0,"ignored_props":0,"truncated":0%s}\n'
MEM = ('@@MEM {"tag":"%s","used":%d,"free":1,"max_used":%d,"biggest":1,"total":96000,"frag_pct":0,"used_cnt":1}\n')
OUT = MEM % ("boot", 5000, 5000) + "%s" + MEM % ("open", 6000, 6100) + MEM % ("drawn", 6000, 6500) + "@@W {}\n@@W {}\n"


class Status(unittest.TestCase):
    def test_ok_carries_numbers(self):
        s, n = mh.row_from_output(OUT % (LUMILANG % ',"heap_peak":900,"heap_live":800'))
        self.assertEqual((s, n["pool_used"], n["pool_high_water"], n["heap_live"], n["widgets"]), ("ok", 6000, 6500, 800, 2))
        self.assertEqual(n["pool_per_widget"], "500.0")

    def test_no_heap_when_the_renderer_does_not_count(self):
        self.assertEqual(mh.row_from_output(OUT % (LUMILANG % ""))[0], "no_heap")

    def test_partial_on_unknown_types(self):
        t = (LUMILANG % ',"heap_peak":1,"heap_live":1').replace('"unknown_types":0', '"unknown_types":2')
        self.assertEqual(mh.row_from_output(OUT % t)[0], "partial")

    def test_refused_by_lumilang_or_by_stderr(self):
        self.assertEqual(mh.row_from_output('@@LUMILANG {"ok":false,"err":"x"}\n')[0], "refused")
        self.assertEqual(mh.row_from_output(MEM % ("boot", 1, 1), "lumilang_load: ESP_ERR_NO_MEM")[0], "refused")

    def test_nothing_is_not_zero(self):
        self.assertEqual(mh.row_from_output("")[0], "render_failed")
        self.assertEqual(mh.row_from_output(LUMILANG % "")[0], "no_counters")

    def test_identity(self):
        i = mh.doc_identity('{"a":[1,2,{"b":null}]}')
        self.assertEqual((i["doc_values"], i["doc_bytes"]), (6, 22))


class PanelForm(unittest.TestCase):
    def test_a_document_naming_no_lowered_kind_is_rendered_as_written(self):
        text = json.dumps({"lumilang": 1, "id": "plain", "root": {"type": "box"}})
        with tempfile.TemporaryDirectory() as work:
            self.assertEqual(mh.panel_form("plain", text, Path(work)), text)

    def test_no_commit_but_the_checked_out_one_is_lowered(self):
        self.assertEqual(mh.lowered("d", "{}", Path("/nonexistent"), current=False), "{}")
        self.assertIsNone(mh.lowered("d", None, Path("/nonexistent"), current=True))


class Csv(unittest.TestCase):
    def test_append_dedupes_and_sorts(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "m.csv"
            s = mh.Store(p)
            self.assertEqual(s.add([row("b", "2026-09-02"), row("a", "2026-09-01")]), 2)
            self.assertEqual(s.add([row("b", "2026-09-02"), row("c", "2026-09-03")]), 1)
            s.save()
            t = mh.Store(p)
            self.assertEqual([r["commit"] for r in t.rows], ["a", "b", "c"])
            self.assertEqual(t.rows[0]["subject"], 'fix "x", y')
            self.assertEqual(t.add([row("c", "2026-09-03")]), 0)
            self.assertEqual(p.read_text().splitlines()[0], ",".join(mh.COLUMNS))

    def test_other_doc_sha_or_source_is_a_new_row(self):
        s = mh.Store("/nonexistent/x.csv")
        s.add([row("a", "2026-09-01")])
        self.assertEqual(s.add([row("a", "2026-09-01", sha="bbb"), row("a", "2026-09-01", source="cross")]), 2)

    def test_order_is_the_mainline_not_the_date(self):
        s = mh.Store("/nonexistent/x.csv", {"a": 0, "b": 1, "c": 2})
        s.add([row("a", "2026-09-01"), row("c", "2026-09-02"), row("b", "2026-09-03")])
        self.assertEqual(s.commits(), ["a", "b", "c"])

    def test_a_squashed_branch_commit_sorts_by_date_among_the_mainline(self):
        store = mh.Store("/nonexistent/x.csv", {"a": 0, "c": 1})
        store.add([row("x", "2026-09-02"), row("c", "2026-09-05"), row("a", "2026-09-01")])
        self.assertEqual(store.commits(), ["a", "x", "c"])

    def test_backfilled_commit_lands_between_neighbours(self):
        s = mh.Store("/nonexistent/x.csv")
        s.add([row("a", "2026-09-01"), row("c", "2026-09-03")])
        s.add([row("b", "2026-09-02")])
        self.assertEqual(s.commits(), ["a", "b", "c"])


class Bisect(unittest.TestCase):
    def run_fake(self, values, tol=0.01):
        calls = []

        def ensure(i, j):
            m = (i + j) // 2
            calls.append(m)
            return m

        def differs(i, j):
            return abs(values[i] - values[j]) / max(values[i], values[j]) > tol

        out = []
        if differs(0, len(values) - 1):
            mh.attribute(differs, ensure, 0, len(values) - 1, out)
        return out, calls

    def test_each_step_is_one_commit(self):
        v = [100] * 64
        for i in range(20, 64):
            v[i] = 150
        for i in range(45, 64):
            v[i] = 120
        out, calls = self.run_fake(v)
        self.assertEqual(out, [(19, 20), (44, 45)])
        self.assertLess(len(calls), 16)

    def test_no_change_costs_nothing(self):
        out, calls = self.run_fake([5] * 30)
        self.assertEqual((out, calls), ([], []))

    def test_a_commit_that_cannot_be_measured_leaves_a_range(self):
        out = []
        v = [1, 1, 1, 9]
        mh.attribute(lambda i, j: v[i] != v[j], lambda i, j: None, 0, 3, out)
        self.assertEqual(out, [(0, 3)])

    def test_small_steps_that_add_up_are_still_reported(self):
        out, _ = self.run_fake([100, 100, 100, 100, 100, 100, 100, 102], tol=0.01)
        self.assertEqual(out, [(6, 7)])

    def test_rows_differ_status_and_tolerance(self):
        a = {("d", "b", "tree"): row("a", "x", pool_used="1000", status="ok")}
        b = {("d", "b", "tree"): row("b", "x", pool_used="1005", status="ok")}
        self.assertFalse(mh.rows_differ(a, b))
        b[("d", "b", "tree")]["pool_used"] = "1100"
        self.assertTrue(mh.rows_differ(a, b))
        b[("d", "b", "tree")].update(pool_used="1000", status="refused")
        self.assertTrue(mh.rows_differ(a, b))


class Ratchet(unittest.TestCase):
    TOL = {"rel": 0.005, "abs": 16}

    def test_both_directions_are_caught(self):
        base = {"a/480x320/heap_live": 10000, "b/480x320/heap_live": 10000, "c/480x320/heap_live": 10000}
        now = {"a/480x320/heap_live": 10100, "b/480x320/heap_live": 9900, "c/480x320/heap_live": 10040}
        kinds = {k: kind for k, _, _, kind in mh.ratchet(base, now, self.TOL)}
        self.assertEqual(kinds, {"a/480x320/heap_live": "regressed", "b/480x320/heap_live": "improved"})

    def test_a_small_figure_gets_the_absolute_slack(self):
        self.assertEqual(mh.ratchet({"x/b/heap_live": 100}, {"x/b/heap_live": 112}, self.TOL), [])
        self.assertEqual(len(mh.ratchet({"x/b/heap_live": 100}, {"x/b/heap_live": 120}, self.TOL)), 1)

    def test_new_and_vanished_figures(self):
        kinds = [k for *_, k in mh.ratchet({"old/b/x": 1}, {"new/b/x": 1}, self.TOL)]
        self.assertEqual(sorted(kinds), ["gone", "new"])

    def test_figures_skip_missing_and_report_not_ok(self):
        rows = [row("c", "d", doc="a", pool_high_water="5", heap_live="6", heap_peak="7"),
                row("c", "d", doc="gone", status="missing"),
                row("c", "d", doc="r", status="refused"),
                row("c", "d", doc="f", source="fixture", pool_high_water="1", heap_live="2", heap_peak="3"),
                row("c", "d", doc="a", source="cross", pool_high_water="9", heap_live="9", heap_peak="9")]
        got, bad = mh.figures(rows)
        self.assertEqual(got["a/480x320/heap_live"], 6)
        self.assertEqual(got["f~fixture/480x320/heap_peak"], 3)
        self.assertEqual((len(got), bad), (6, {"r/480x320": "refused"}))

    def test_verify_wants_the_baseline_to_cover_the_csv_rows(self):
        base = {"figures": {"a/480x320/heap_live": 600}}
        self.assertEqual(mh.disagreements(base, [row("c", "d", doc="a", heap_live="600")]), [])
        self.assertEqual(mh.disagreements(base, [row("c", "d", doc="a", heap_live="605")]), [])   # inside the tolerance
        self.assertEqual(len(mh.disagreements(base, [row("c", "d", doc="a", heap_live="900")])), 1)   # a raise not recorded
        self.assertEqual(mh.disagreements(base, [row("c", "d", doc="a", heap_live="300")]), [])   # a saving: the scheduled run's
        self.assertEqual(len(mh.disagreements(base, [])), 1)

    def test_a_pr_row_is_found_by_content_not_commit(self):
        s = mh.Store("/nonexistent/x.csv")
        s.add([row("pr-head", "2026-09-02", content_key="k1")])
        self.assertTrue(s.has_content("k1"))
        self.assertFalse(s.has_content("k2"))

    def test_pr_number_from_a_squash_title(self):
        self.assertEqual(mh.pr_of("LumiLang: a thing (UI-88) (#1405)"), "1405")
        self.assertEqual(mh.pr_of("Merge branch x"), "")


class Saving(unittest.TestCase):
    TOLERANCE = {"rel": 0.005, "abs": 16}
    BASE = {"a/480x320/heap_live": 10000, "b/480x320/heap_live": 10000}

    def judged(self, now, bad=()):
        problems = mh.ratchet(self.BASE, now, self.TOLERANCE)
        return mh.blocking(problems, bad), mh.lowering(problems, bad)

    def test_a_saving_only_warns_and_is_lowered(self):
        self.assertEqual(self.judged({"a/480x320/heap_live": 9000, "b/480x320/heap_live": 10000}), ([], True))

    def test_growth_still_fails(self):
        self.assertEqual(self.judged({"a/480x320/heap_live": 10200, "b/480x320/heap_live": 10000})[0], ["a/480x320/heap_live"])

    def test_a_saving_next_to_growth_still_fails_and_is_not_lowered(self):
        self.assertEqual(self.judged({"a/480x320/heap_live": 9000, "b/480x320/heap_live": 10200}),
                         (["b/480x320/heap_live"], False))

    def test_a_series_not_ok_or_a_vanished_figure_fails(self):
        self.assertTrue(self.judged({"a/480x320/heap_live": 9000, "b/480x320/heap_live": 10000}, {"c": "refused"})[0])
        self.assertTrue(self.judged({"a/480x320/heap_live": 9000})[0])

    def test_nothing_moved_lowers_nothing(self):
        self.assertEqual(self.judged(dict(self.BASE)), ([], False))


class Recording(unittest.TestCase):
    """A pull request records what grew, the scheduled run what saved; neither touches the other's figures or `measured_at`."""
    BASE = {"measured_at": "old", "tolerance": {"rel": 0.005, "abs": 16},
            "figures": {"a/b/heap_live": 10000, "c/b/heap_live": 10000, "d/b/heap_live": 10000, "e/b/heap_live": 10000,
                        "f/b/heap_live": 10000}}
    NOW = {"a/b/heap_live": 10400, "c/b/heap_live": 9000, "d/b/heap_live": 10040, "e/b/heap_live": 10000, "g/b/heap_live": 5}

    def test_a_pull_request_records_growth_the_new_and_the_vanished_only(self):
        got = mh.baseline_with(self.BASE, self.NOW, mh.RAISES)
        self.assertEqual(got["figures"], {"a/b/heap_live": 10400, "c/b/heap_live": 10000, "d/b/heap_live": 10000,
                                          "e/b/heap_live": 10000, "g/b/heap_live": 5})   # c saved, d moved inside, f gone
        self.assertEqual((got["measured_at"], got["tolerance"]), ("old", self.BASE["tolerance"]))

    def test_the_scheduled_run_records_the_saving_only(self):
        got = mh.baseline_with(self.BASE, {"a/b/heap_live": 10400, "c/b/heap_live": 9000, "d/b/heap_live": 10040}, mh.SAVINGS)
        self.assertEqual(got["figures"]["c/b/heap_live"], 9000)
        self.assertEqual([got["figures"][figure] for figure in ("a/b/heap_live", "d/b/heap_live", "e/b/heap_live")], [10000] * 3)
        self.assertEqual(got["measured_at"], "old")

    def test_a_pull_request_baseline_fails_a_regression_and_holds_a_saving(self):
        with tempfile.TemporaryDirectory() as scratch:
            path = Path(scratch, "baseline.json")
            mh.write_document(self.BASE, path)
            rows = [row("new", "d", doc=doc, board="b", pool_high_water="1", heap_live=str(live), heap_peak="1")
                    for doc, live in (("a", 10400), ("c", 9000))]
            mh.write_recorded(rows, "new", type("Args", (), {"baseline_file": str(path), "all": False}))
            after = json.loads(path.read_text())
            self.assertEqual((after["figures"]["a/b/heap_live"], after["figures"]["c/b/heap_live"], after["measured_at"]),
                             (10400, 10000, "old"))
            mh.write_recorded(rows, "new", type("Args", (), {"baseline_file": str(path), "all": True}))
            self.assertEqual(json.loads(path.read_text())["measured_at"], "new")
            self.assertTrue(mh.blocking(mh.ratchet(self.BASE["figures"], {"a/b/heap_live": 10400}, self.BASE["tolerance"]), {}))


class ContentKey(unittest.TestCase):
    """content_key must move when a commit touches a renderer input; #3254 (01008a1, #3208 shared its parent's key)."""

    def repo(self, d):
        mh.git("init", "-q", repo=d)
        mh.git("config", "user.email", "t@t", repo=d)
        mh.git("config", "user.name", "t", repo=d)

    def commit(self, d, msg):
        mh.git("add", "-A", repo=d)
        mh.git("commit", "-q", "-m", msg, repo=d)
        return mh.git("rev-parse", "HEAD", repo=d).strip()

    def test_an_engine_only_change_moves_the_key(self):
        with tempfile.TemporaryDirectory() as d:
            self.repo(d)
            engine = Path(d) / "lumilang" / "engine"
            engine.mkdir(parents=True)
            (engine / "lumilang_shapes.inc").write_text("a")
            (Path(d) / "unrelated.txt").write_text("x")
            parent = self.commit(d, "base")
            (engine / "lumilang_shapes.inc").write_text("b")
            child = self.commit(d, "engine only (#3208)")
            self.assertIn("lumilang/engine", mh.INPUT_PATHS)
            self.assertNotEqual(mh.content_key(parent, repo=d), mh.content_key(child, repo=d))

    def test_a_change_outside_every_input_path_keeps_the_key(self):
        with tempfile.TemporaryDirectory() as d:
            self.repo(d)
            (Path(d) / "unrelated.txt").write_text("x")
            parent = self.commit(d, "base")
            (Path(d) / "unrelated.txt").write_text("y")
            child = self.commit(d, "unrelated only")
            self.assertEqual(mh.content_key(parent, repo=d), mh.content_key(child, repo=d))


class Report(unittest.TestCase):
    def test_cause_is_split_with_a_cross_row(self):
        rows = [row("a", "2026-09-01", sha="old", pool_used="1000", heap_live="500"),
                row("b", "2026-09-02", sha="new", pool_used="1300", heap_live="600"),
                row("b", "2026-09-02", source="cross", sha="old", pool_used="1100", heap_live="500")]
        c = [x for x in mh.changes(rows) if x["metric"] == "pool_used"][0]
        self.assertEqual((c["delta"], c["cause"]), (300, "renderer +100, document +200"))

    def test_without_a_cross_row_the_cause_is_not_claimed(self):
        rows = [row("a", "2026-09-01", sha="old", pool_used="1000"), row("b", "2026-09-02", sha="new", pool_used="1300")]
        self.assertIn("not separable", mh.changes(rows)[0]["cause"])

    def test_unchanged_document_is_renderer(self):
        rows = [row("a", "2026-09-01", pool_used="1000"), row("b", "2026-09-02", pool_used="900")]
        self.assertEqual(mh.changes(rows)[0]["cause"], "renderer")


if __name__ == "__main__":
    unittest.main()
