#!/usr/bin/env python3
"""benchcache's keys and guards: what changes a key, what must not, and that each guard is what stops a false hit.
Needs git and cc (the read tracer is compiled). @req MEA-21
"""
import contextlib
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import benchcache  # noqa: E402
import benchset  # noqa: E402
import lvbase  # noqa: E402

# A build: reads every tracked source, an untracked file if a flag file names one, and an icon through a generator that
# writes generated.c first and reads it back; it writes a picture of its own (a generated PNG) and reads that too.
BUILD = """
import pathlib, sys, time
root = pathlib.Path(sys.argv[1])
text = "".join(path.read_text() for path in sorted(root.glob("src/*.c")) + sorted(root.glob("managed/*.h")))
extra = root / "extra.txt"
if (root / "reads-extra").exists():
    text += extra.read_text()
if (root / "reads-docs").exists():
    text += (root / "docs" / "a.md").read_text()
icon = root / "icon.png"
if icon.exists():
    (root / "generated.c").write_bytes(icon.read_bytes())
    text += (root / "generated.c").read_text()
(root / "render.png").write_text(str(time.time_ns()))
(root / "render.png").read_text()
print(len(text))
"""


def git(tree, *words):
    return subprocess.run(["git", "-C", str(tree), *words], capture_output=True, text=True, check=True).stdout.strip()


class Store(unittest.TestCase):
    """A git tree with a build script, and a store, both temporary."""

    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        root = Path(self.scratch.name)
        self.tree, self.store = root / "tree", root / "store"
        (self.tree / "src").mkdir(parents=True)
        git(self.tree, "init", "-q")
        git(self.tree, "config", "user.email", "test@example.invalid")
        git(self.tree, "config", "user.name", "test")
        (self.tree / "src" / "a.c").write_text("int a;\n")
        (self.tree / "build.py").write_text(BUILD)
        (self.tree / ".gitignore").write_text("render.png\ngenerated.c\n")
        git(self.tree, "add", "-A")
        git(self.tree, "commit", "-q", "-m", "one")
        self.runs = 0
        self.output = io.StringIO()
        self.redirect = contextlib.redirect_stderr(self.output)
        self.redirect.__enter__()

    def tearDown(self):
        self.redirect.__exit__(None, None, None)
        self.scratch.cleanup()

    def cache(self, enabled=True, verify_share=0.0, tool="test"):
        return benchcache.Cache(tool, enabled, store=self.store, verify_share=verify_share)

    def build(self, cache, inputs=None, figures=None):
        """The build as a row of the cache, pinned to the tree: the figures it returns, counting fresh runs."""
        def measure(traced):
            self.runs += 1
            ran = benchcache.run([sys.executable, "build.py", str(self.tree)], self.tree, dict(os.environ, **traced))
            return figures or {"status": "ok" if not ran.returncode else "fail", "length": ran.stdout.strip()}
        return cache.measured("build", "the build", inputs or {"compiler": "cc 1"}, measure, tree=self.tree, pin_tree=True)

    def stored_build(self, cache=None):
        """Run the build twice, which stores it; then a third lookup, which hits; return the fresh runs counted."""
        cache = cache or self.cache()
        self.build(cache)
        self.build(cache)
        before = self.runs
        self.build(cache)
        return self.runs - before


class TrackedTree(Store):
    def test_a_one_byte_uncommitted_edit_changes_the_tree_its_revert_restores(self):
        clean, _ = benchcache.tracked_tree(self.tree)
        (self.tree / "src" / "a.c").write_text("int b;\n")
        edited, _ = benchcache.tracked_tree(self.tree)
        (self.tree / "src" / "a.c").write_text("int a;\n")
        self.assertNotEqual(clean, edited)
        self.assertEqual(clean, benchcache.tracked_tree(self.tree)[0])

    def test_two_commits_holding_one_tree_have_one_key(self):
        first, _ = benchcache.tracked_tree(self.tree)
        git(self.tree, "commit", "-q", "--allow-empty", "-m", "two")
        self.assertEqual(first, benchcache.tracked_tree(self.tree)[0])

    def test_a_deleted_tracked_file_changes_the_tree(self):
        clean, _ = benchcache.tracked_tree(self.tree)
        (self.tree / "src" / "a.c").unlink()
        self.assertNotEqual(clean, benchcache.tracked_tree(self.tree)[0])

    def test_the_real_index_is_left_alone(self):
        (self.tree / "src" / "a.c").write_text("int b;\n")
        benchcache.tracked_tree(self.tree)
        self.assertEqual(git(self.tree, "diff", "--cached", "--name-only"), "")


class BuildKey(Store):
    def test_a_repeated_build_hits_after_two_equal_runs(self):
        self.assertEqual(self.stored_build(), 0)
        self.assertIn("from the cache: the build: measured", self.output.getvalue())

    def test_an_untracked_file_nobody_reads_leaves_the_key(self):
        self.stored_build()
        (self.tree / "notes.txt").write_text("scratch")
        before = self.runs
        self.build(self.cache())
        self.assertEqual(self.runs, before)

    def test_an_untracked_file_the_build_reads_changes_the_key(self):
        (self.tree / "extra.txt").write_text("one")
        (self.tree / "reads-extra").write_text("")
        self.stored_build()
        (self.tree / "extra.txt").write_text("two")
        before = self.runs
        self.build(self.cache())
        self.assertEqual(self.runs, before + 1)

    def test_a_picture_the_build_writes_before_reading_it_leaves_the_key(self):
        self.stored_build()
        (self.tree / "render.png").write_text("another picture")
        before = self.runs
        self.build(self.cache())
        self.assertEqual(self.runs, before)

    def test_an_edited_tracked_icon_that_is_compiled_in_changes_the_key(self):
        (self.tree / "icon.png").write_bytes(b"\x89PNG one")
        git(self.tree, "add", "icon.png")
        git(self.tree, "commit", "-q", "-m", "icon")
        self.stored_build()
        (self.tree / "icon.png").write_bytes(b"\x89PNG two")
        before = self.runs
        self.build(self.cache())
        self.assertEqual(self.runs, before + 1)

    def test_an_edited_untracked_icon_that_is_compiled_in_changes_the_key(self):
        (self.tree / "icon.png").write_bytes(b"\x89PNG one")
        self.stored_build()
        (self.tree / "icon.png").write_bytes(b"\x89PNG two")
        before = self.runs
        self.build(self.cache())
        self.assertEqual(self.runs, before + 1)

    def test_a_file_looked_for_in_vain_appearing_changes_the_key(self):
        self.stored_build()
        (self.tree / "reads-extra").write_text("")
        (self.tree / "extra.txt").write_text("new")
        before = self.runs
        self.build(self.cache())
        self.assertEqual(self.runs, before + 1)

    def test_a_file_only_looked_up_going_away_changes_the_key(self):
        (self.tree / "extra.txt").write_text("one")
        (self.tree / "reads-extra").write_text("")
        self.stored_build()
        (self.tree / "reads-extra").unlink()
        before = self.runs
        self.build(self.cache())
        self.assertEqual(self.runs, before + 1)

    def commit_prose(self):
        for name in ("docs/a.md", "requirements/MEA-1.md", "docs.md"):
            (self.tree / name).parent.mkdir(exist_ok=True)
            (self.tree / name).write_text("one\n")
        git(self.tree, "add", "-A")
        git(self.tree, "commit", "-q", "-m", "prose")

    def test_a_prose_edit_hits_with_the_figures_of_a_fresh_build(self):
        self.commit_prose()
        self.stored_build()
        stored = self.build(self.cache())
        for name in ("docs/a.md", "requirements/MEA-1.md"):
            (self.tree / name).write_text("two\n")
            before = self.runs
            self.assertEqual(self.build(self.cache()), stored)
            self.assertEqual(self.runs, before, f"an edit of {name} rebuilt")
            self.assertEqual(self.build(self.cache(enabled=False)), stored, f"an edit of {name} changed the build")

    def test_an_edit_outside_docs_and_requirements_still_misses(self):
        self.commit_prose()
        self.stored_build()
        for name in ("docs.md", "src/a.c"):
            (self.tree / name).write_text("int changed;\n")
            before = self.runs
            self.build(self.cache())
            self.assertEqual(self.runs, before + 1, f"an edit of {name} hit")

    def test_a_docs_file_the_build_reads_still_misses(self):
        self.commit_prose()
        (self.tree / "reads-docs").write_text("")
        self.stored_build()
        (self.tree / "docs/a.md").write_text("two\n")
        before = self.runs
        self.build(self.cache())
        self.assertEqual(self.runs, before + 1)

    def test_scratch_the_build_makes_by_rename_and_removes_is_no_input(self):
        script = ("import os, pathlib; pathlib.Path('part').write_text('x'); os.replace('part', 'made.txt'); "
                  "pathlib.Path('made.txt').read_text(); pathlib.Path('gone.txt').write_text('y'); pathlib.Path('gone.txt').read_text(); "
                  "os.unlink('gone.txt')")
        trace = benchcache.Trace(benchcache.tracer_library(self.store))
        try:
            benchcache.run([sys.executable, "-c", script], self.tree, dict(os.environ, **trace.environment))
            reads = benchcache.inputs_of(trace.events(), None, set(), set())
        finally:
            trace.close()
        self.assertFalse([path for path in reads if path.startswith(str(self.tree.resolve()))])

    def test_an_input_another_thread_rewrote_during_the_run_is_still_hashed(self):
        (self.tree / "doc.json").write_text("one")
        trace = benchcache.Trace(benchcache.tracer_library(self.store))
        try:
            benchcache.run(["cat", "doc.json"], self.tree, dict(os.environ, **trace.environment))
            (self.tree / "doc.json").write_text("one")   # the tool lowering the same document again for another row
            reads = benchcache.inputs_of(trace.events(), self.tree, set(), set())
        finally:
            trace.close()
        self.assertEqual(list(reads), ["<tree>/doc.json"], "a file rewritten during the run dropped out of the key")

    def test_a_program_started_with_a_clean_environment_is_still_traced(self):
        script = "import subprocess, sys; subprocess.run(['cat', 'extra.txt'], env={'PATH': '/usr/bin:/bin'}, stdout=subprocess.DEVNULL)"
        (self.tree / "extra.txt").write_text("one")
        trace = benchcache.Trace(benchcache.tracer_library(self.store))
        try:
            benchcache.run([sys.executable, "-c", script], self.tree, dict(os.environ, **trace.environment))
            self.assertIn(("R", str((self.tree / "extra.txt").resolve())), trace.events())
        finally:
            trace.close()


class StoreBound(Store):
    def test_an_ignored_header_the_build_reads_changes_the_key(self):
        (self.tree / ".gitignore").write_text("render.png\ngenerated.c\nmanaged/\n")
        git(self.tree, "commit", "-q", "-am", "ignore")
        (self.tree / "managed").mkdir()
        (self.tree / "managed" / "lvgl.h").write_text("one")
        self.stored_build()
        (self.tree / "managed" / "lvgl.h").write_text("two")
        before = self.runs
        self.build(self.cache())
        self.assertEqual(self.runs, before + 1)

    def test_a_host_build_into_existing_build_directories_is_not_stored(self):
        tree = Path(self.scratch.name) / "host"
        (tree / "lumilang/render_harness/build").mkdir(parents=True)
        (tree / "lumilang/render_harness/build/old.o").write_text("stale")
        cache = self.cache(tool="lvbase")

        def built(*_):
            for path in lvbase.host_paths(tree).values():
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("binary")
        with mock.patch.object(lvbase, "CACHE", cache), mock.patch.object(lvbase, "build_host", built), \
                mock.patch.object(lvbase, "build_state", return_value={}), mock.patch.object(lvbase, "host_compiler", return_value={}), \
                mock.patch.object(cache, "tree_inputs", return_value=("t1", set())):
            for _ in range(3):
                self.assertEqual(lvbase.HostBuild(tree).figures["status"], "incremental")
        self.assertFalse((self.store / "rows").exists())

    def test_a_callgrind_run_never_reads_a_part_an_earlier_run_left(self):
        scratch = Path(self.scratch.name) / "scratch"
        scratch.mkdir()
        (scratch / "callgrind.out.1").write_text("stale part")

        def valgrind(command, *_ , **__):
            output = Path(next(word for word in command if word.startswith("--callgrind-out-file=")).split("=", 1)[1])
            self.assertEqual(list(output.parent.iterdir()), [])
            output.write_text("")
            return subprocess.CompletedProcess(command, 0, "", "")
        with mock.patch.object(lvbase, "run", valgrind):
            benchset.phases_run(self.tree, ["render"], {"document": "d"}, scratch, functions=True)


class Relocation(Store):
    def test_a_row_moves_to_an_equally_long_tree_path_rereading_there(self):
        root = Path(self.scratch.name)
        first, second = root / "tree-a", root / "tree-b"
        for tree in (first, second):
            tree.mkdir()
            (tree / "doc.json").write_text("one")
        cache = self.cache()

        def row(tree):
            def measure(traced):
                self.runs += 1
                ran = benchcache.run(["cat", "doc.json"], tree, dict(os.environ, **traced))
                return {"status": "ok", "text": ran.stdout}
            return cache.measured("row", "row", {"binary": "b"}, measure, tree=tree)
        row(first)
        row(first)
        before = self.runs
        row(second)
        self.assertEqual(self.runs, before, "a tree of the same path length does not share the row")
        (second / "doc.json").write_text("two")
        self.assertEqual(row(second)["text"], "two")


class Rows(Store):
    def stored_row(self):
        """A cache whose store holds the row of binary b1, ir 1, measured twice."""
        cache = self.cache()
        for _ in range(2):
            self.row(cache, {"status": "ok", "ir": 1})
        return cache

    def row(self, cache, figures, inputs=None, label="row"):
        def measure(_):
            self.runs += 1
            return figures() if callable(figures) else figures
        return cache.measured("row", label, inputs or {"binary": "b1"}, measure)

    def test_a_row_is_stored_only_when_two_fresh_runs_agree(self):
        cache = self.cache()
        values = iter([1, 2, 3, 3])
        for _ in range(4):
            self.row(cache, lambda: {"status": "ok", "ir": next(values)})
        self.assertEqual(cache.counts["stored"], 1)
        self.assertEqual(self.row(cache, {"status": "ok", "ir": 9})["ir"], 3)

    def test_a_failed_row_is_never_stored(self):
        cache = self.cache()
        for _ in range(3):
            self.row(cache, {"status": "fail 1"})
        self.assertEqual(self.runs, 3)
        self.assertFalse((self.store / "rows").exists())

    def test_no_cache_neither_reads_nor_writes(self):
        self.stored_row()
        before = list(self.store.rglob("*.json"))
        self.row(self.cache(enabled=False), {"status": "ok", "ir": 1})
        self.assertEqual(self.runs, 3)
        self.assertEqual(before, list(self.store.rglob("*.json")))

    def test_publishing_onto_an_existing_entry_keeps_the_first_writer(self):
        path = self.store / "entry.json"
        self.assertTrue(benchcache.publish(path, {"a": 1}, replace=False))
        self.assertFalse(benchcache.publish(path, {"a": 2}, replace=False))
        self.assertEqual(json.loads(path.read_text()), {"a": 1})

    def test_an_entry_is_never_rewritten(self):
        path = self.store / "entry.json"
        self.assertTrue(benchcache.write_once(path, {"a": 1}))
        self.assertFalse(benchcache.write_once(path, {"a": 2}))
        self.assertEqual(json.loads(path.read_text()), {"a": 1})

    def test_a_row_measured_inside_another_is_not_looked_up(self):
        cache = self.cache()
        inner = []

        def outer(_):
            inner.append(self.row(cache, {"status": "ok", "ir": 1}, inputs={"binary": "inner"}))
            return {"status": "ok"}
        for _ in range(3):
            cache.measured("row", "outer", {"binary": "outer"}, outer)
        self.assertEqual(self.runs, 2)
        self.assertEqual(cache.counts["hits"], 1)
        self.assertFalse(any(path.parent.name == cache.family_key("row", {"binary": "inner"}) for path in self.store.rglob("*.json")))

    def test_a_differing_hit_denies_its_family_and_turns_the_tool_off(self):
        stored = self.stored_row()
        checked = self.cache(verify_share=1.0)
        self.assertEqual(self.row(checked, {"status": "ok", "ir": 2})["ir"], 2)
        self.assertIn("benchcache ALARM test", self.output.getvalue())
        family = stored.family_key("row", {"binary": "b1"})
        self.assertIn({"family": family}, json.loads((self.store / "deny.json").read_text()))
        later = self.cache()
        self.assertFalse(later.enabled)
        self.row(later, {"status": "ok", "ir": 1})
        self.assertEqual(later.counts["hits"], 0)
        other_tool = self.cache(tool="other")
        self.assertIsNone(other_tool.lookup(family))

    def test_an_entry_from_another_site_is_measured_again_at_first_hit(self):
        self.stored_row()
        moved = self.cache()
        moved.here = dict(moved.here, kernel="another")
        self.row(moved, {"status": "ok", "ir": 1})
        self.row(moved, {"status": "ok", "ir": 1})
        self.assertEqual((moved.counts["verified"], moved.counts["hits"]), (1, 1))

    def test_a_site_field_differing_in_an_alarm_denies_its_entries(self):
        stored = self.cache()
        for binary in ("b1", "b2"):
            for _ in range(2):
                self.row(stored, {"status": "ok", "ir": 1}, inputs={"binary": binary})
        moved = self.cache(tool="test")
        moved.here = dict(moved.here, image="new")
        self.row(moved, {"status": "ok", "ir": 2}, inputs={"binary": "b1"})
        self.assertIsNone(self.cache(tool="other").lookup(stored.family_key("row", {"binary": "b2"})))

    def test_a_truncated_or_edited_entry_reads_as_a_miss(self):
        stored = self.stored_row()
        family = stored.family_key("row", {"binary": "b1"})
        path = next(stored.family_directory("rows", family).glob("*.json"))
        path.write_text(path.read_text().replace('"ir": 1', '"ir": 7'))
        self.assertIsNone(stored.lookup(family))
        path.write_text(path.read_text()[:40])
        self.assertIsNone(stored.lookup(family))

    def test_an_entry_filed_under_another_key_is_not_served(self):
        stored = self.stored_row()
        family = stored.family_key("row", {"binary": "b1"})
        other = stored.family_key("row", {"binary": "b9"})
        target = stored.family_directory("rows", other)
        target.mkdir(parents=True)
        for path in stored.family_directory("rows", family).glob("*.json"):
            (target / path.name).write_text(path.read_text())
        self.assertIsNone(stored.lookup(other))

    def test_a_second_writer_with_other_figures_is_reported_not_written(self):
        first, second = self.cache(), self.cache()
        self.row(first, {"status": "ok", "ir": 1})
        self.row(first, {"status": "ok", "ir": 1})
        family = first.family_key("row", {"binary": "b1"})
        second.keep("row", "row", {"binary": "b1"}, family, {}, {"status": "ok", "ir": 2}, 0.0)
        second.keep("row", "row", {"binary": "b1"}, family, {}, {"status": "ok", "ir": 2}, 0.0)
        self.assertIn("CONFLICT", self.output.getvalue())
        entry = benchcache.unsealed(json.loads(next(first.family_directory("rows", family).glob("*.json")).read_text()))
        self.assertEqual(entry["figures"]["ir"], 1)

    def test_a_deny_rule_on_a_manifest_field_hides_those_entries_only(self):
        stored = self.cache()
        for scripts in ("x", "y"):
            for _ in range(2):
                self.row(stored, {"status": "ok", "ir": 1}, inputs={"binary": "b", "scripts": scripts})
        benchcache.write_over(self.store / "deny.json", [{"inputs.scripts": "x"}])
        self.assertIsNone(stored.lookup(stored.family_key("row", {"binary": "b", "scripts": "x"})))
        self.assertIsNotNone(stored.lookup(stored.family_key("row", {"binary": "b", "scripts": "y"})))

    def test_a_hit_measured_again_and_equal_counts_as_verified(self):
        self.stored_row()
        checked = self.cache(verify_share=1.0)
        self.row(checked, {"status": "ok", "ir": 1})
        self.assertEqual(checked.counts["verified"], 1)
        self.assertTrue(checked.enabled)

    def test_the_summary_names_hits_misses_verified_fresh_rate_and_seconds_saved(self):
        cache = self.cache()
        for _ in range(3):
            self.row(cache, {"status": "ok", "ir": 1})
        line = cache.summary()
        for words in ("1 hits", "2 misses", "0 verified hits", "2 rows measured fresh", "hit rate 33.3 % of 3 lookups found in the store", "CPU-s saved"):
            self.assertIn(words, line)

    def test_the_store_drops_the_least_recently_used_entries_first(self):
        for index, name in enumerate(("old", "new")):
            path = self.store / "rows" / "aa" / "family" / f"{name}.json"
            benchcache.write_once(path, {"padding": "x" * 1000})
            os.utime(path, (1_000_000 + index, 1_000_000 + index))
        benchcache.prune(self.store, 1500)
        self.assertEqual([path.stem for path in (self.store / "rows").rglob("*.json")], ["new"])
        self.assertEqual([path.name for path in (self.store / "trash").glob("*.json")], ["family-old.json"])


class Environment(unittest.TestCase):
    def test_names_differing_between_labs_leave_the_digest_others_change_it(self):
        base = {"PATH": "/usr/bin", "LAB_NAME": "one"}
        self.assertEqual(benchcache.environment_digest(base), benchcache.environment_digest(
            dict(base, HOSTNAME="pod-2", LAB_NAME="two", MOSQUITTO_SERVICE_HOST="10.0.0.1", MOSQUITTO_PORT_1883_TCP_ADDR="10.0.0.1")))
        self.assertNotEqual(benchcache.environment_digest(base), benchcache.environment_digest(dict(base, CFLAGS="-O3")))
        self.assertNotEqual(benchcache.environment_digest(base), benchcache.environment_digest({"PATH": "/usr/bin"}))


class Metering(unittest.TestCase):
    def test_a_run_adds_its_own_cpu_seconds_and_a_timeout_raises(self):
        before = benchcache.meter()
        benchcache.run([sys.executable, "-c", "sum(range(3_000_000))"], None, os.environ)
        self.assertGreater(benchcache.meter(), before)
        with self.assertRaises(subprocess.TimeoutExpired):
            benchcache.run(["sleep", "5"], None, os.environ, timeout=0.2)


class KeyCompleteness(unittest.TestCase):
    """Every input a row declares is in its key: change each and the family changes."""

    def families(self, call):
        seen = []
        cache = benchcache.Cache("lvbase", True, store=Path(tempfile.mkdtemp()), quiet=True)

        def measured(kind, label, inputs, measure, tree=None, pin_tree=False, **_):
            seen.append(cache.family_key(kind, cache.full_inputs(inputs() if callable(inputs) else inputs, tree, pin_tree)))
            return {"status": "ok"}
        with mock.patch.object(cache, "measured", measured), mock.patch.object(lvbase, "CACHE", cache):
            call()
        return seen[-1]

    def test_each_input_of_a_band_row_changes_its_key(self):
        tree = Path("/workspace")
        binaries = {"native": tree / "tools/wasmsim/build/native/render"}

        def row(digest="d1", state="{}", again=None, extra=(), environment=None, valgrind="valgrind-3.22.0", scripts="s1", place=tree,
                platform="p1"):
            with mock.patch.object(benchcache, "binary_digest", return_value=digest), \
                    mock.patch.object(benchcache, "platform_digest", return_value=platform), \
                    mock.patch.object(lvbase, "valgrind_version", return_value=valgrind), \
                    mock.patch.object(lvbase, "MEASURED", environment or {"PATH": "/usr/bin:/bin", "LC_ALL": "C"}), \
                    mock.patch.object(benchcache, "tool_digest", return_value=scripts):
                return self.families(lambda: lvbase.callgrind_row(place, {"native": place / binaries["native"].relative_to(tree)},
                                                                  Path(".tmp/doc.json"), state, again, Path("/tmp"), extra))
        base = row()
        self.assertEqual(base, row())
        self.assertEqual(base, row(place=Path("/workspacf")), "a tree at another path of the same length does not share the row")
        changed = {"binary": row(digest="d2"), "state": row(state='{"a":1}'), "patch": row(again='{"a":2}'),
                   "panel": row(extra=("--color", "rgb565-swapped")), "environment": row(environment={"PATH": "/bin"}),
                   "valgrind": row(valgrind="valgrind-3.23.0"), "scripts": row(scripts="s2"), "tree path length": row(place=Path("/workspace2")),
                   "shared objects and CPU": row(platform="p2")}
        for name, family in changed.items():
            self.assertNotEqual(base, family, f"{name} is not in a band row's key")

    def test_each_input_of_a_corpus_picture_changes_its_key(self):
        tree = Path(tempfile.mkdtemp())
        (tree / "tools").mkdir()
        (tree / "tools" / "corpus_parity.py").write_text("FIXED = ['--dpi', '150']\n")
        (tree / "doc.json").write_text("{}")
        parity = mock.Mock()

        def picture(environment=None, parity_text=None, harness="h1"):
            if parity_text:
                (tree / "tools" / "corpus_parity.py").write_text(parity_text)
            with mock.patch.object(lvbase, "load_module", return_value=parity), \
                    mock.patch.object(lvbase, "corpus_document", return_value=Path("doc.json")), \
                    mock.patch.object(benchcache, "binary_digest", return_value=harness), \
                    mock.patch.object(benchcache, "platform_digest", return_value="p1"), \
                    mock.patch.dict(os.environ, environment or {}):
                return self.families(lambda: lvbase.measure_corpus(tree, {"harness": tree / "harness"}, ["doc.json"], 1, tree))
        base = picture()
        changed = {"theme in the caller's environment": picture(environment={"LUMILANG_THEME": "hearth-dark"}),
                   "the tree's corpus_parity arguments": picture(parity_text="FIXED = ['--dpi', '160']\n"),
                   "harness": picture(harness="h2")}
        for name, family in changed.items():
            self.assertNotEqual(base, family, f"{name} is not in a corpus picture's key")

    def test_each_input_of_a_host_build_changes_its_key(self):
        tree = Path("/workspace")
        cache = benchcache.Cache("lvbase", True, store=Path(tempfile.mkdtemp()), quiet=True)

        def build(environment=None, compiler="cc 13"):
            with mock.patch.object(lvbase, "host_compiler", return_value=environment or {"HOSTCC": "cc"}), \
                    mock.patch.object(benchcache, "command_version", return_value=compiler), \
                    mock.patch.object(cache, "tree_inputs", return_value=("t1", set())):
                return cache.family_key("host-build", cache.full_inputs(lvbase.tool_inputs(
                    compiler=benchcache.command_version(["cc"]), environment=benchcache.environment_digest(lvbase.host_compiler(tree))),
                    tree, pin_tree=True))
        self.assertNotEqual(build(), build(environment={"HOSTCC": "cc", "HOST_OPT": "-O2"}), "HOST_OPT is not in a host build's key")
        self.assertNotEqual(build(), build(compiler="cc 14"), "the compiler is not in a host build's key")

    def test_kind_tool_and_tracked_tree_are_in_a_key(self):
        store = Path(tempfile.mkdtemp())
        one, two = benchcache.Cache("lvbase", store=store, quiet=True), benchcache.Cache("benchset", store=store, quiet=True)
        self.assertNotEqual(one.family_key("row", {}), two.family_key("row", {}))
        self.assertNotEqual(one.family_key("row", {}), one.family_key("build", {}))
        self.assertNotEqual(one.family_key("row", {"tracked_tree": "a"}), one.family_key("row", {"tracked_tree": "b"}))


class Guards(Store):
    """Each guard removed in turn: the scenario it protects hits falsely, so the tests above would fail without it."""

    def test_without_the_read_trace_an_edited_untracked_input_hits_falsely(self):
        (self.tree / "extra.txt").write_text("one")
        (self.tree / "reads-extra").write_text("")
        with mock.patch.object(benchcache, "inputs_of", return_value={}):
            self.stored_build()
            (self.tree / "extra.txt").write_text("two")
            before = self.runs
            self.build(self.cache())
        self.assertEqual(self.runs, before, "the read trace is not what turns this edit into a miss")

    def test_without_the_tracked_tree_an_uncommitted_edit_hits_falsely(self):
        with mock.patch.object(benchcache, "tracked_tree", return_value=("fixed", {"build.py", "src/a.c", ".gitignore"})):
            self.stored_build()
            (self.tree / "src" / "a.c").write_text("int b;\n")
            before = self.runs
            self.build(self.cache())
        self.assertEqual(self.runs, before, "the tracked tree is not what turns this edit into a miss")

    def test_without_the_two_run_rule_a_varying_figure_is_stored(self):
        cache = self.cache()
        values = iter(range(10))
        with mock.patch.object(benchcache.Cache, "keep", lambda self, kind, label, inputs, family, reads, figures, cost:
                               benchcache.write_once(self.family_directory("rows", family) / "entry.json", benchcache.sealed(
                                   {"family": family, "figures": figures, "reads": reads, "made": "now", "lab": "here", "site": self.here}))):
            for _ in range(2):
                cache.measured("row", "row", {"binary": "b"}, lambda _: {"status": "ok", "ir": next(values)})
        self.assertEqual(cache.counts["hits"], 1, "the two-run rule is not what keeps a varying row out")

    def test_without_measuring_again_a_wrong_entry_is_served(self):
        cache = self.cache()
        for _ in range(2):
            cache.measured("row", "row", {"binary": "b"}, lambda _: {"status": "ok", "ir": 1})
        served = self.cache(verify_share=0.0).measured("row", "row", {"binary": "b"}, lambda _: {"status": "ok", "ir": 2})
        self.assertEqual(served["ir"], 1, "re-measuring a sample is not what finds a stored row that is wrong")


class FullSweep(unittest.TestCase):
    def test_a_whole_corpus_profile_needs_ready_and_runs_once_per_build(self):
        with tempfile.TemporaryDirectory() as scratch:
            tree = Path(scratch) / "tree"
            native = tree / "tools/wasmsim/build/native/render"
            native.parent.mkdir(parents=True)
            native.write_bytes(b"binary")
            git(tree, "init", "-q")
            (tree / "a.c").write_text("int a;\n")
            git(tree, "add", "a.c")
            git(tree, "-c", "user.email=test@example.invalid", "-c", "user.name=test", "commit", "-q", "-m", "one")
            options = mock.Mock(only="", ready=False, figures=False)
            with mock.patch.dict(os.environ, {"BENCH_CACHE_DIR": str(Path(scratch) / "store")}):
                with self.assertRaises(SystemExit) as refused:
                    benchset.sweep_marker(tree, options)
                self.assertIn("--ready", str(refused.exception))
                options.ready = True
                marker = benchset.sweep_marker(tree, options)
                benchcache.write_once(marker, {"made": "now", "lab": "here", "out": "profile.json.gz"})
                with self.assertRaises(SystemExit) as again:
                    benchset.sweep_marker(tree, options)
                self.assertIn("a second sweep is refused", str(again.exception))
                options.only = "thermostat"
                self.assertIsNone(benchset.sweep_marker(tree, options))


if __name__ == "__main__":
    unittest.main()
