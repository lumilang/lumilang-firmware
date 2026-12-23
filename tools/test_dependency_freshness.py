#!/usr/bin/env python3
"""test_dependency_freshness - each rule of tools/dependency_freshness.py on a scratch tree, upstream replayed from tools/testdata, offline.

@req REG-14
"""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import dependency_freshness as freshness  # noqa: E402

FIXTURE = Path(__file__).resolve().parent / "testdata" / "dependency-freshness-upstream.json"


def tree(files):
    root = Path(tempfile.mkdtemp(prefix="dependency-freshness-"))
    for path, text in files.items():
        (root / path).parent.mkdir(parents=True, exist_ok=True)
        (root / path).write_text(text)
    return root


def firmware(lvgl="9.6.0", gh_lab="2.101.0", gh_tiny="2.101.0", seed_rule=freshness.SEED_RULE):
    return tree({
        "panel/main/idf_component.yml": f'dependencies:\n  lvgl/lvgl: "{lvgl}"\n',
        "k8s/esp32-lab/seed-shared.frag": f'SPEC="lvgl=$LVGL_PIN {seed_rule} cjson=$CJSON_PIN"\n',
        "k8s/esp32-lab/Dockerfile.lab": f"ARG GH_VERSION={gh_lab}\n",
        "k8s/esp32-lab/Dockerfile.tiny": f"ARG GH_VERSION={gh_tiny}\n",
    })


def replayed():
    return freshness.Upstream(replay=FIXTURE)


class Disagreements(unittest.TestCase):
    def test_two_lab_files_that_spell_one_tool_differently_disagree(self):
        found = freshness.disagreements(firmware(gh_tiny="2.100.0"))
        self.assertEqual(len(found), 1)
        self.assertIn("gh: 2.100.0 in k8s/esp32-lab/Dockerfile.tiny; 2.101.0 in k8s/esp32-lab/Dockerfile.lab", found[0])

    def test_equal_spellings_agree(self):
        self.assertEqual(freshness.disagreements(firmware()), [])

    def test_a_lab_lvgl_other_than_the_firmware_pin_disagrees(self):
        found = freshness.disagreements(firmware(), lab_lvgl="9.6.1")
        self.assertEqual(len(found), 1)
        self.assertIn("the tinylab holds 9.6.1", found[0])
        self.assertEqual(freshness.disagreements(firmware(lvgl="9.6.1"), lab_lvgl="9.6.1"), [])

    def test_a_seed_that_does_not_clone_the_pinned_tag_disagrees(self):
        found = freshness.disagreements(firmware(seed_rule="lvgl-rule=minor"))
        self.assertEqual(found, ["lvgl: k8s/esp32-lab/seed-shared.frag does not clone the tag the pin names"
                                 " (no `lvgl-rule=pin` in its cache marker)"])

    def test_a_range_pin_agrees_with_the_newest_tag_it_takes(self):
        self.assertEqual(freshness.disagreements(firmware(lvgl="~9.6.0"), replayed(), lab_lvgl="9.6.1"), [])
        found = freshness.disagreements(firmware(lvgl="~9.6.0"), replayed(), lab_lvgl="9.6.0")
        self.assertIn("pins ~9.6.0 (9.6.1)", found[0])

    def test_an_unreachable_tag_list_is_a_note_and_not_a_disagreement(self):
        notes = []
        found = freshness.disagreements(firmware(lvgl="~9.6.0"), EmptyUpstream(), lab_lvgl="9.6.1", notes=notes)
        self.assertEqual(found, [])
        self.assertIn("could not be resolved", notes[0])


    def test_a_spelling_that_reads_nothing_fails_and_an_unchecked_submodule_is_a_note(self):
        root = firmware()
        (root / "k8s/esp32-lab/Dockerfile.tiny").write_text("ENV GH_VERSION=2.101.0\n")
        (root / "lumilang-engine").mkdir()
        notes = []
        found = freshness.unmatched(root, notes)
        self.assertIn("gh: k8s/esp32-lab/Dockerfile.tiny no longer spells a version this tool can read; fix SPELLINGS", found)
        self.assertFalse(any("Dockerfile.lab" in line and line.startswith("gh:") for line in found))
        self.assertTrue(any("lumilang-engine/host/deps/lvgl.json is in lumilang-engine" in line for line in notes))


class EmptyUpstream(freshness.Upstream):
    def __init__(self):
        super().__init__()
        self.answers = {}


class Behind(unittest.TestCase):
    def test_only_the_parts_a_pin_spells_are_compared(self):
        self.assertEqual(freshness.behind("v4", "v7.0.1"), "major")
        self.assertEqual(freshness.behind("v7", "v7.0.1"), "equal")
        self.assertEqual(freshness.behind("9.6.0", "v9.6.1"), "patch")
        self.assertEqual(freshness.behind("1.5.11", "1.6.2"), "minor")
        self.assertEqual(freshness.behind("2.1.1", "2.1.1~1"), "equal")
        self.assertEqual(freshness.behind("34.0", "wasi-sdk-35"), "major")
        self.assertEqual(freshness.behind("2.0.0", "1.9.0"), "ahead")
        self.assertEqual(freshness.behind("main", "v1.0"), "?")

    def test_a_range_that_takes_the_newer_release_is_not_behind(self):
        self.assertEqual(freshness.floating("^2.0.2", "minor"), "minor, the range takes it")
        self.assertEqual(freshness.floating("~3.0.7", "minor"), "minor")
        self.assertFalse(freshness.is_behind(freshness.floating("^2.0.2", "minor")))
        self.assertEqual(freshness.floating("^0.6.9", "minor"), "minor")

    def test_prereleases_are_never_the_newest(self):
        self.assertEqual(freshness.newest(["v10.0.0-rc1", "v9.6.1", "v26.0.0-alpha.0"]), "v9.6.1")


class Registries(unittest.TestCase):
    def test_each_registry_reader_takes_the_newest_release(self):
        upstream = replayed()
        self.assertEqual(upstream.latest("idf-component lvgl/lvgl"), "9.6.1")   # 9.7.0 is yanked
        self.assertEqual(upstream.latest("npm vite"), "8.4.5")
        self.assertEqual(upstream.latest("pypi ruff"), "0.17.8")
        self.assertEqual(upstream.latest("github actions/checkout"), "v7.0.1")
        self.assertEqual(upstream.latest("github-tags lvgl/lvgl"), "v9.6.1")
        self.assertEqual(upstream.latest("node"), "v26.15.1")
        self.assertEqual(upstream.latest("node 22"), "v22.23.3")
        self.assertEqual(upstream.latest("chrome"), "159.0.8154.112")

    def test_the_highest_release_wins_over_the_newest_made_and_drafts_are_left_out(self):
        self.assertEqual(replayed().newest_release("example/library"), "v2.0.0")

    def test_tags_are_read_over_every_page(self):
        upstream = EmptyUpstream()
        address = "gh:repos/lvgl/lvgl/git/matching-refs/tags/v9.?per_page=100&page={}"
        upstream.answers = {address.format(1): [{"ref": f"refs/tags/v9.0.{number}"} for number in range(100)],
                            address.format(2): [{"ref": "refs/tags/v9.6.2"}]}
        self.assertEqual(freshness.newest(upstream.tags("lvgl/lvgl", "v9.")), "v9.6.2")

    def test_a_definite_no_is_not_retried(self):
        calls, saved = [], (freshness.github, freshness.time.sleep)

        def refuse(path):
            calls.append(path)
            raise freshness.Answered("GitHub answered 404")
        freshness.github, freshness.time.sleep = refuse, lambda seconds: self.fail("a 404 was retried")
        try:
            with self.assertRaises(freshness.Answered):
                freshness.Upstream().json("gh:repos/example/none/releases?per_page=100")
        finally:
            freshness.github, freshness.time.sleep = saved
        self.assertEqual(len(calls), 1)

    def test_a_commit_pin_counts_the_commits_the_release_has_beyond_it(self):
        row = freshness.commit_row(replayed(), "pin x", "example/library", "1" * 40)
        self.assertEqual(row, ("pin x", "111111111111", "v2.0.0", "51 commits"))
        self.assertTrue(freshness.is_behind(row[3]))


class Rows(unittest.TestCase):
    def test_behind_only_is_listed_and_never_a_disagreement(self):
        root = firmware()
        references = {"npm vite": {"versions": {"6.4.3"}, "files": {"docs/package.json"}},
                      "python ruff": {"versions": {"==0.6.9"}, "files": {"requirements.txt"}},
                      "action actions/checkout": {"versions": {"v4"}, "files": {"build.yml"}},
                      "idf-component lvgl/lvgl": {"versions": {"9.6.0"}, "files": {"panel/main/idf_component.yml"}}}
        table = freshness.rows(root, replayed(), references)
        levels = {row[0]: row[3] for row in table}
        self.assertEqual(levels["npm vite"], "major")
        self.assertEqual(levels["python ruff"], "minor")
        self.assertEqual(levels["action actions/checkout"], "major")
        self.assertEqual(levels["idf-component lvgl/lvgl"], "patch")
        self.assertEqual(levels["lab gh (k8s/esp32-lab/Dockerfile.lab)"], "minor")
        self.assertEqual(freshness.disagreements(root, lab_lvgl="9.6.0"), [])

    def test_an_unanswered_lookup_is_reported_not_raised(self):
        references = {"npm left-pad": {"versions": {"1.0.0"}, "files": {"package.json"}}}
        table = freshness.rows(firmware(), replayed(), references)
        self.assertEqual(table[0][:3], ("npm left-pad", "1.0.0", "?"))
        self.assertTrue(table[0][3].startswith("unknown: no recorded answer"))

    def test_the_issue_lists_what_is_behind_and_each_disagreement(self):
        table = [("npm vite", "6.4.3", "8.4.5", "major"), ("npm preact", "10.29.8", "10.29.8", "equal"),
                 ("idf-component x/y", "^1.0.0", "1.1.0", "minor, the range takes it")]
        body = freshness.issue_body(table, ["gh: differs"])
        self.assertIn("| npm vite | 6.4.3 | 8.4.5 | major |", body)
        self.assertNotIn("preact", body)
        self.assertNotIn("x/y", body)
        self.assertIn("- gh: differs", body)


if __name__ == "__main__":
    unittest.main()
