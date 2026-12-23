#!/usr/bin/env python3
"""lvbase's refusals: a failed row stores nothing, and a baseline without a manifest, of another version or missing a part is refused.
@req MEA-9
"""
import argparse
import io
import json
import os
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import lvbase  # noqa: E402

GOOD_RUN = {"status": "ok", "build": 100, "draw": 50, "patch": 10, "settle": 5}


def stored(directory, parts=("band",), version=lvbase.VERSION, made="2026-11-14T00:00:00Z"):
    directory.mkdir(parents=True)
    (directory / "manifest.json").write_text(json.dumps({"tool_version": version, "parts": list(parts), "made": made, "sha": "a" * 40,
                                                         "minutes": {}, "only": None}))
    for part in parts:
        (directory / f"{part}.json").write_text("{}")
    return directory


class FailedRows(unittest.TestCase):
    def test_a_good_band_has_no_failed_row(self):
        self.assertEqual(lvbase.failed_rows("band", {"EMPTY": [GOOD_RUN, GOOD_RUN]}), [])

    def test_a_band_row_that_failed_in_either_run_is_named(self):
        failures = lvbase.failed_rows("band", {"a.lumi.json": [GOOD_RUN, {"status": "fail 1"}]})
        self.assertEqual(failures, ["band a.lumi.json: fail 1"])

    def test_a_document_the_records_build_refuses_is_an_outcome(self):
        self.assertEqual(lvbase.failed_rows("band", {"a.lumi.json": [{"status": "refused"}, {"status": "refused"}]}), [])
        self.assertIn("disagree", lvbase.failed_rows("band", {"a.lumi.json": [GOOD_RUN, {"status": "refused"}]})[0])

    def test_two_runs_that_disagree_on_the_phases_run_are_refused(self):
        failures = lvbase.failed_rows("band", {"a.lumi.json": [GOOD_RUN, dict(GOOD_RUN, patch=None)]})
        self.assertIn("disagree", failures[0])

    def test_a_screen_whose_ram_run_failed_is_named(self):
        failures = lvbase.failed_rows("screens", {"press-track": {"runs": [GOOD_RUN], "ram": {"status": "timeout"}}})
        self.assertEqual(failures, ["screen press-track: timeout"])

    def test_a_crash_or_timeout_is_refused_and_a_refusal_is_not(self):
        rows = {"a@480x480": {"error": "exit -11: ", "refused": None}, "b@480x480": {"error": "timeout", "refused": None},
                "c@480x480": {"error": "exit 3: refused", "refused": ["key:x"]}}
        self.assertEqual([failure.split(":")[0] for failure in lvbase.failed_rows("corpus", rows)], ["corpus a@480x480", "corpus b@480x480"])


class ThemePlace(unittest.TestCase):
    def test_a_base_with_the_theme_in_its_build_is_refused_against_a_head_with_it_at_boot(self):
        old, new = {"status": "ok", "build": 344517}, {"status": "ok", "build": 235000, "theme": "boot"}
        with self.assertRaises(lvbase.Refused):
            lvbase.refuse_across_theme([("EMPTY", old, new)])

    def test_rows_from_one_place_and_failed_rows_are_compared(self):
        lvbase.refuse_across_theme([("EMPTY", {"status": "ok", "theme": "boot"}, {"status": "ok", "theme": "boot"}),
                                    ("bad", {"status": "fail 1"}, {"status": "ok", "theme": "boot"})])


class StoredBaseline(unittest.TestCase):
    def test_no_manifest_is_refused(self):
        with tempfile.TemporaryDirectory() as scratch, self.assertRaisesRegex(lvbase.Refused, "no manifest"):
            lvbase.check_baseline(Path(scratch))

    def test_another_tool_version_is_refused(self):
        with tempfile.TemporaryDirectory() as scratch, self.assertRaisesRegex(lvbase.Refused, "version"):
            lvbase.check_baseline(stored(Path(scratch) / "b", version=lvbase.VERSION + 1))

    def test_a_missing_part_is_refused(self):
        with tempfile.TemporaryDirectory() as scratch:
            directory = stored(Path(scratch) / "b", parts=("band", "chips"))
            (directory / "chips.json").unlink()
            with self.assertRaisesRegex(lvbase.Refused, "lacks chips"):
                lvbase.check_baseline(directory)

    def test_the_store_keeps_the_three_newest(self):
        with tempfile.TemporaryDirectory() as scratch:
            store = Path(scratch)
            for day in range(1, 6):
                stored(store / f"head{day}", made=f"2026-11-0{day}T00:00:00Z")
            lvbase.prune(store)
            self.assertEqual(sorted(path.name for path in store.iterdir()), ["head3", "head4", "head5"])


    def test_a_fetched_archive_unpacks_only_under_its_head(self):
        with tempfile.TemporaryDirectory() as scratch:
            head = stored(Path(scratch) / "source" / "head1")

            def packed(*strays):
                archive = io.BytesIO()
                with tarfile.open(fileobj=archive, mode="w:gz") as writing:
                    writing.add(head, arcname="head1")
                    for stray in strays:
                        writing.add(head / "band.json", arcname=stray)
                return archive.getvalue()
            lvbase.unpack(packed(), Path(scratch) / "good", "head1")
            lvbase.check_baseline(Path(scratch) / "good" / "head1")
            with self.assertRaisesRegex(lvbase.Refused, "nothing extracted"):
                lvbase.unpack(packed("../outside.json"), Path(scratch) / "bad", "head1")
            self.assertFalse((Path(scratch) / "bad").exists() or (Path(scratch) / "outside.json").exists())

class Make(unittest.TestCase):
    def test_a_second_make_of_one_head_keeps_what_the_first_stored(self):
        with tempfile.TemporaryDirectory() as scratch:
            target = stored(Path(scratch) / "b", parts=("band",))
            manifest = {"sha": "a" * 40, "only": None, "parts": ["chips"], "minutes": {"chips": 9}}
            lvbase.merge_earlier_parts(target, manifest)
            self.assertEqual((manifest["parts"], (target / "band.json").is_file()), (["chips", "band"], True))

    def test_a_failed_band_row_stores_nothing(self):
        with tempfile.TemporaryDirectory() as scratch:
            store = Path(scratch) / "store"
            options = argparse.Namespace(sha="HEAD", store=str(store), parts=["band"], jobs=1, keep_tree=True, screens=None, only=None)

            def measured(tree, binaries, options, parts, kept, manifest, directory):
                kept["band"] = {"patches": {}, "rows": {"EMPTY": [GOOD_RUN, GOOD_RUN], "a.lumi.json": [GOOD_RUN, {"status": "timeout"}]}}
            with mock.patch.object(lvbase, "worktree", return_value=(Path(scratch), "b" * 40)), \
                    mock.patch.object(lvbase, "build_host", return_value={}), \
                    mock.patch.object(lvbase, "tool_versions", return_value={}), \
                    mock.patch.object(lvbase, "measure_host_parts", side_effect=measured), \
                    self.assertRaisesRegex(lvbase.Refused, "1 failed rows"):
                lvbase.make(options)
            self.assertFalse((store / ("b" * 12)).exists())


class Worktree(unittest.TestCase):
    def test_a_prose_only_commit_keeps_the_path_of_the_one_before(self):
        with tempfile.TemporaryDirectory() as scratch:
            repository = Path(scratch) / "repository"
            for name in ("src/a.c", "docs/a.md", "requirements/MEA-1.md"):
                (repository / name).parent.mkdir(parents=True, exist_ok=True)
                (repository / name).write_text("one\n")
            git = lambda *words: lvbase.git(repository, *words)  # noqa: E731
            git("init", "-q")
            commits = []
            for name in (None, "docs/a.md", "requirements/MEA-1.md", "src/a.c"):
                if name:
                    (repository / name).write_text(f"{name} two\n")
                git("add", "-A")
                git("-c", "user.email=test@example.invalid", "-c", "user.name=test", "commit", "-q", "-m", "step")
                commits.append(git("rev-parse", "HEAD"))
            with mock.patch.object(lvbase, "require_room"):
                paths = [lvbase.worktree(repository, commit, Path(scratch) / "scratch")[0] for commit in commits]
            self.assertEqual(len({paths[0], paths[1], paths[2]}), 1, "a prose-only commit moved the build's path")
            self.assertNotEqual(paths[3], paths[0], "a source change kept the build's path")
            self.assertEqual(lvbase.git(paths[0], "rev-parse", "HEAD"), commits[2])
            self.assertEqual((paths[0] / "requirements/MEA-1.md").read_text(), "requirements/MEA-1.md two\n")


class HostBuild(unittest.TestCase):
    def test_the_host_compiler_leaves_the_tree_path_out_of_file_names(self):
        with tempfile.TemporaryDirectory() as scratch:
            tree = Path(scratch)
            (tree / "name.c").write_text('const char *name = __FILE__;\n')
            lvgl = tree / "panel/managed_components/lvgl__lvgl/src"
            lvgl.mkdir(parents=True)
            (lvgl / "obj.c").write_text('const char *obj = __FILE__;\n')
            for environment, carries in ((lvbase.ENVIRONMENT, True), (lvbase.host_compiler(tree), False)):
                for source in (tree / "name.c", lvgl / "obj.c"):
                    subprocess.run([environment.get("HOSTCC", "cc"), "-c", str(source), "-o", str(source.with_suffix(".o"))], check=True)
                    self.assertEqual(lvbase.carries_path(source.with_suffix(".o"), tree), carries)
            self.assertIn(b"lvgl/src/obj.c", (lvgl / "obj.o").read_bytes())

class LabState(unittest.TestCase):
    def test_a_build_state_hashes_what_its_compiles_read_outside_the_tree(self):
        with tempfile.TemporaryDirectory() as scratch:
            tree, outside = Path(scratch) / "tree", Path(scratch) / "cache" / "board.h"
            (tree / "plugin/host/build").mkdir(parents=True)
            outside.parent.mkdir()
            outside.write_text("#define A 1\n")
            (tree / "inside.h").write_text("")
            (tree / "plugin/host/build/a.d").write_text(f"a.o: {tree}/inside.h \\\n {outside} /usr/include/stdio.h\n")
            state = lvbase.build_state(tree)
            self.assertEqual(list(state["files"]), [os.path.realpath(outside)])
            outside.write_text("#define A 2\n")
            with self.assertRaisesRegex(lvbase.Refused, "1 files the builds read outside their trees differ: .*board.h"):
                lvbase.check_state(state, lvbase.build_state(tree))

    def test_a_head_built_at_a_path_of_another_length_is_refused(self):
        base = {"tree": "/workspace/.tmp/lvbase/scratch/wt-aaaaaaaaaaaa", "files": {"/c/x.h": "1"}, "environment": lvbase.MEASURED}
        lvbase.check_state(base, dict(base, tree="/workspace/.tmp/lvbase/scratch/wt-bbbbbbbbbbbb"))
        with self.assertRaisesRegex(lvbase.Refused, "a path's length moves Ir"):
            lvbase.check_state(base, dict(base, tree="/workspace"))

    def test_a_measured_run_sees_only_measured_whatever_its_caller_holds(self):
        seen = []
        done = subprocess.CompletedProcess([], 0, stdout="", stderr="")
        with mock.patch.dict(os.environ, {"PADDING": "x" * 4096, "TREE_TRACE": "1"}), tempfile.TemporaryDirectory() as scratch, \
             mock.patch.object(lvbase.benchcache, "run", side_effect=lambda command, directory, environment, *_: seen.append(environment) or done):
            lvbase.callgrind_row(Path("/t"), {"native": Path("/t/host_render")}, Path("/t/d.json"), None, None, Path(scratch))
            lvbase.wasm_ram(Path("/t"), {"runner": Path("/t/wasmrun"), "wasm": Path("/t/render.wasm")}, Path("d.json"), None, None)
        self.assertEqual(seen[0], lvbase.MEASURED)   # the callgrind run; seen[1] is callgrind_annotate's, not measured
        self.assertEqual(seen[-1], lvbase.MEASURED)

    def test_a_base_without_the_measured_environment_is_warned_of_and_another_refused(self):
        head = {"tree": "/w/a", "files": {}, "environment": lvbase.MEASURED}
        with mock.patch.object(lvbase, "MEASURED_REQUIRED", False), mock.patch("sys.stdout", new_callable=io.StringIO) as out:
            lvbase.check_state({"tree": "/w/b", "files": {}}, head)
        self.assertIn("names no measured environment", out.getvalue())
        with self.assertRaisesRegex(lvbase.Refused, "make the store again"):
            lvbase.check_state({"tree": "/w/b", "files": {}}, head)
        with self.assertRaisesRegex(lvbase.Refused, "measured in the environment"):
            lvbase.check_state(dict(head, environment={"PATH": "/bin"}), head)


class Reading(unittest.TestCase):
    def test_a_secret_looking_define_is_never_stored(self):
        flags = lvbase.compile_flags("cc -DLUMILANG_RECORDS=1 -DPANEL_MQTT_PASSWORD=x -Iinclude -Os -fmacro-prefix-map=/t/a=. -c lumilang.c", Path("/t"))
        self.assertEqual(flags, ["-DLUMILANG_RECORDS=1", "-Os", "-fmacro-prefix-map=<tree>/a=."])

    def test_a_rise_past_the_gate_says_over(self):
        chip = {"lumilang_object": {"text": 1000, "data": 0, "bss": 0}, "lumilang_object_md5": "a", "flags": ["-DA"]}
        head = dict(chip, lumilang_object={"text": 1300, "data": 0, "bss": 0}, lumilang_object_md5="b", flags=["-DA", "-DB"])
        lines = lvbase.flash_lines(dict.fromkeys(lvbase.CHIPS, chip), dict.fromkeys(lvbase.CHIPS, head), image=False)
        self.assertIn("44 B OVER the 256 B gate", lines[1])
        self.assertIn("head adds -DB", lines[2])

    def test_a_rise_inside_the_band_is_within_and_past_it_higher(self):
        base = {"a": [dict(GOOD_RUN, build=100), dict(GOOD_RUN, build=104)]}
        verdicts = {verdict["phase"]: verdict["verdict"] for verdict in lvbase.band_verdicts(base, {"a": [dict(GOOD_RUN, build=103, draw=60)]})}
        self.assertEqual((verdicts["build"], verdicts["draw"], verdicts["patch"]), ("within", "higher", "within"))


class Only(unittest.TestCase):
    def test_a_comma_list_longer_than_a_file_name_is_read_as_names(self):
        names = [f"document-{number:03d}" for number in range(40)]
        self.assertEqual(lvbase.parse_only(",".join(names)), names)

    def test_a_file_of_paths_is_read_as_its_words(self):
        with tempfile.TemporaryDirectory() as scratch:
            path = Path(scratch) / "only.txt"
            path.write_text("heatpump_house\npages\n")
            self.assertEqual(lvbase.parse_only(str(path)), ["heatpump_house", "pages"])

    def test_no_list_means_no_limit(self):
        self.assertEqual(lvbase.parse_only(""), [])


if __name__ == "__main__":
    unittest.main()
