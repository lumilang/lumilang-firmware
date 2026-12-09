#!/usr/bin/env python3
"""benchset's arithmetic: the callgrind parts a `--dump-before=ph_*` run leaves, the greedy cover, a replayed change and the report lines.
@req MEA-13
"""
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import benchset  # noqa: E402

PART = """version: 1
desc: Trigger: --dump-before={trigger}
positions: line
events: Ir
fl=(1) a.c
fn=(1) {fn}
10 {own}
cfn=(2) {callee}
calls=1 20
10 {inner}
fn=(2)
20 {inner}
"""


def write_part(path, trigger, function, own, callee, inner):
    path.write_text(PART.format(trigger=trigger, fn=function, own=own, callee=callee, inner=inner))


class Parts(unittest.TestCase):
    def test_a_call_line_is_inclusive_and_not_self_cost(self):
        with tempfile.TemporaryDirectory() as directory:
            part = Path(directory) / "p"
            write_part(part, "ph_draw*", "main", 100, "ph_build", 40)
            own, called = benchset.read_costs(part)
            self.assertEqual(own["main"], 100)
            self.assertEqual(own["ph_build"], 40)
            self.assertEqual(called["ph_build"], 40)

    def test_a_part_belongs_to_the_phase_the_dump_before_it_entered(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / "cg.out"
            write_part(Path(directory) / "cg.out.1", "ph_build*", "boot", 1, "x", 1)
            write_part(Path(directory) / "cg.out.2", "ph_draw*", "build_work", 70, "ph_build", 70)
            write_part(out, "x", "draw_work", 5, "ph_draw", 9)
            totals, functions = benchset.phase_costs(out)
            self.assertEqual(totals["build"], 70)
            self.assertIn("build_work", functions["build"])
            self.assertNotIn("boot", functions.get("build", {}))


def row(**phases):
    return dict(status="ok", **phases)


class Cover(unittest.TestCase):
    def profile(self):
        return {"EMPTY": row(build=10, draw=10, functions={"build": {"a": 5}, "draw": {"fill": 8}}),
                "big": row(build=100_000, draw=1_000_000, functions={"build": {"a": 20_000}, "draw": {"fill": 400_000, "arc": 300_000}}),
                "small": row(build=50_000, draw=100_000, functions={"build": {"a": 10_000}, "draw": {"arc": 60_000}})}

    def test_the_cover_takes_a_document_for_each_function_no_other_covers(self):
        rows = self.profile()
        features = {name: [] for name in rows}
        picked, _, uncovered = benchset.greedy(rows, features, {"share": 0.1, "copies": 1, "heaviest": 0, "features": 1, "dominant": 0.0})
        self.assertIn("big", picked)
        self.assertEqual(uncovered, [])

    def test_forced_documents_are_the_empty_one_and_the_heaviest_per_phase(self):
        names = [name for name, _ in benchset.forced_documents(self.profile(), {"heaviest": 1})]
        self.assertEqual(names[0], "EMPTY")
        self.assertIn("big", names)


class Replay(unittest.TestCase):
    def test_a_slower_row_needs_more_than_the_noise_floor(self):
        self.assertFalse(benchset.slower(1_000_000, 1_000_400))
        self.assertTrue(benchset.slower(1_000_000, 1_002_000))

    def test_a_member_predicts_the_documents_most_like_it(self):
        profile = {"a": row(draw=100_000, functions={"draw": {"f": 100_000}}), "b": row(draw=200_000, functions={"draw": {"f": 200_000}}),
                   "c": row(draw=50_000, functions={"draw": {"g": 50_000}})}
        base = {name: {"draw": value["draw"]} for name, value in profile.items()}
        head = {"a": {"draw": 110_000}, "b": {"draw": 220_000}, "c": {"draw": 50_000}}
        result = benchset.replay(profile, ["a", "c"], base, head)["draw"]
        self.assertEqual(result["actual"], 30_000)
        self.assertEqual(result["predicted"], 30_000)   # b is predicted by a: +10 %
        self.assertEqual((result["slower"], result["caught"]), (2, 2))

    def test_a_slower_row_no_member_shows_is_missed(self):
        profile = {"a": row(draw=100_000, functions={"draw": {"f": 100_000}}), "b": row(draw=200_000, functions={"draw": {"g": 200_000}})}
        base = {"a": {"draw": 100_000}, "b": {"draw": 200_000}}
        head = {"a": {"draw": 100_000}, "b": {"draw": 260_000}}
        result = benchset.replay(profile, ["a", "b"], base, head)["draw"]
        self.assertEqual(result["caught"], 1)
        result = benchset.replay(profile, ["a"], base, head)["draw"]
        self.assertEqual(result["missed"], ["b"])


class Paths(unittest.TestCase):
    def test_a_function_changed_in_a_member_moves_every_document_running_it(self):
        profile = {"a": row(draw=100_000, functions={"draw": {"f": 80_000, "g": 20_000}}),
                   "b": row(draw=100_000, functions={"draw": {"f": 20_000, "g": 80_000}}),
                   "c": row(draw=100_000, functions={"draw": {"h": 100_000}})}
        base = {"a": {"draw": 100_000, "functions": {"draw": {"f": 80_000, "g": 20_000}}},
                "b": {"draw": 100_000}, "c": {"draw": 100_000}}
        head = {"a": {"draw": 108_000, "functions": {"draw": {"f": 88_000, "g": 20_000}}},
                "b": {"draw": 102_000}, "c": {"draw": 100_000}}
        result = benchset.replay_functions(profile, ["a"], base, head)["draw"]
        self.assertEqual(result["actual"], 10_000)
        self.assertEqual(result["predicted"], 10_000)   # a's own 8,000 and b's 20,000 in f at +10 %
        self.assertEqual((result["slower"], result["caught"]), (2, 2))

    def test_a_path_no_member_runs_is_not_seen(self):
        profile = {"a": row(draw=100_000, functions={"draw": {"f": 100_000}}), "c": row(draw=100_000, functions={"draw": {"h": 100_000}})}
        base = {"a": {"draw": 100_000, "functions": {"draw": {"f": 100_000}}}, "c": {"draw": 100_000}}
        head = {"a": {"draw": 100_000, "functions": {"draw": {"f": 100_000}}}, "c": {"draw": 130_000}}
        result = benchset.replay_functions(profile, ["a"], base, head)["draw"]
        self.assertEqual((result["slower"], result["caught"], result["predicted"]), (1, 0, 0))


class Report(unittest.TestCase):
    def test_every_slower_row_is_listed_with_its_share_and_frames(self):
        base = {"d": {"build": 1_000_000, "draw": 2_500_000}}
        head = {"d": {"status": "ok", "build": 1_000_000, "draw": 2_600_000}}
        lines = "\n".join(benchset.bench_lines(base, head))
        self.assertIn("d draw: 2,500,000 -> 2,600,000 Ir (+100,000, +4.000 % of the row)", lines)
        self.assertIn("1.00 -> 1.04 proto frames", lines)
        self.assertNotIn("d build:", lines)

    def test_an_idle_frame_that_drew_without_an_animation_is_named(self):
        head = {"d": {"status": "ok", "steady": 5, "report": {"steady": {"drew": 1, "px": 20}, "intro": {"drew": 0}}}}
        self.assertIn("IDLE FRAME DREW d", "\n".join(benchset.bench_lines({"d": {"steady": 5}}, head)))


class Features(unittest.TestCase):
    def test_a_radial_gradient_and_a_shadow_are_found(self):
        tokens = benchset.document_tokens(json.dumps({"root": {"type": "box", "style": {"gradient-shape": "radial", "shadow-blur": 4}}}))
        found = benchset.features_of(tokens)
        self.assertIn("gradient-radial", found)
        self.assertIn("shadow", found)
        self.assertNotIn("gradient-conic", found)


ENGINE = """static int paint(int x)
{
    return x + 1;
}

static int layout(int y)
{
    return y * 2;
}
"""


class RowReport(unittest.TestCase):
    def test_a_row_keeps_the_frames_counts_and_not_their_wall_times(self):
        report = benchset.render_report({"nodes": 3, "intro": {"drew": 2, "px": 10, "med_ns": 18629, "sum_ns": 3495302},
                                         "build": {"heap_peak": 40}})
        self.assertEqual(report["intro"], {"drew": 2, "px": 10})
        self.assertEqual(report["heap_peak"], 40)


class Affected(unittest.TestCase):
    """The documents a diff can move, from the functions its hunks fall in and a base's coverage map."""

    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        self.tree = Path(self.scratch.name)
        self.git("init", "-q")
        (self.tree / "lumilang").mkdir()
        (self.tree / "lumilang" / "engine.c").write_text(ENGINE)
        (self.tree / "README.md").write_text("words\n")
        self.commit("base")
        self.coverage = {"a.lumi.json": {"paint": 0.4}, "b.lumi.json": {"layout": 0.2, "paint": 0.01}, "c.lumi.json": {"other": 0.5}}

    def tearDown(self):
        self.scratch.cleanup()

    def git(self, *words):
        return subprocess.run(["git", "-C", str(self.tree), "-c", "user.email=test@example.invalid", "-c", "user.name=test", *words],
                              capture_output=True, text=True, check=True).stdout.strip()

    def commit(self, message):
        self.git("add", "-A")
        self.git("commit", "-q", "-m", message)
        return self.git("rev-parse", "HEAD")

    def affected(self, edit):
        base = self.git("rev-parse", "HEAD")
        edit()
        head = self.commit("head")
        return benchset.affected_documents(self.tree, base, head, self.coverage)

    def test_a_change_inside_one_function_names_its_documents_heaviest_first(self):
        documents, fall_back = self.affected(lambda: (self.tree / "lumilang" / "engine.c").write_text(ENGINE.replace("x + 1", "x + 2")))
        self.assertIsNone(fall_back)
        self.assertEqual(list(documents), ["a.lumi.json", "b.lumi.json"])

    def test_a_change_outside_every_function_falls_back_to_the_benchmark_tier(self):
        documents, fall_back = self.affected(lambda: (self.tree / "lumilang" / "engine.c").write_text("static int table[2];\n" + ENGINE))
        self.assertIn("outside every function body", fall_back)

    def test_a_header_change_falls_back(self):
        _, fall_back = self.affected(lambda: (self.tree / "lumilang" / "engine.h").write_text("#define X 1\n"))
        self.assertIn("lumilang/engine.h", fall_back)

    def test_a_function_no_document_runs_falls_back(self):
        self.coverage = {"a.lumi.json": {"layout": 0.4}}
        _, fall_back = self.affected(lambda: (self.tree / "lumilang" / "engine.c").write_text(ENGINE.replace("x + 1", "x + 2")))
        self.assertIn("paint", fall_back)

    def test_a_documentation_change_moves_nothing_and_a_document_change_names_itself(self):
        documents, fall_back = self.affected(lambda: (self.tree / "README.md").write_text("more words\n"))
        self.assertEqual((documents, fall_back), ({}, None))
        documents, _ = self.affected(lambda: (self.tree / "d.state.json").write_text("{}"))
        self.assertEqual(list(documents), ["d.lumi.json"])



class ForcedMeasurementCap(unittest.TestCase):
    """A run over the forced-measurement ledger's row cap stops before it measures anything (MEA-23)."""

    def test_a_planted_profile_of_eleven_documents_is_refused_before_it_measures(self):
        options = benchset.arguments(["profile", "--out", "/nonexistent/out.json.gz", "--only", ",".join(f"d{index}" for index in range(11))])
        with self.assertRaises(SystemExit) as refusal:
            benchset.sweep_marker(Path("/nonexistent"), options)
        self.assertIn("11 documents, over 10", str(refusal.exception))

    def test_ten_documents_pass_and_a_deep_reason_lets_eleven_past(self):
        ten = benchset.arguments(["profile", "--out", "x", "--only", ",".join(f"d{index}" for index in range(10))])
        self.assertIsNone(benchset.sweep_marker(Path("/nonexistent"), ten))
        deep = benchset.arguments(["profile", "--out", "x", "--deep", "a corpus-wide pixel question", "--only", ",".join(f"d{index}" for index in range(11))])
        self.assertIsNone(benchset.sweep_marker(Path("/nonexistent"), deep))

    def test_an_affected_limit_over_ten_is_refused(self):
        with self.assertRaises(SystemExit) as refusal:
            benchset.command_affected(benchset.arguments(["affected", "HEAD..HEAD", "--limit", "25", "--profile", "/nonexistent"]))
        self.assertIn("25 documents, over 10", str(refusal.exception))


if __name__ == "__main__":
    unittest.main()
