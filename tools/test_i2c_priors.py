#!/usr/bin/env python3
"""Tests for tools/i2c_priors.py: the ranking on a made-up corpus, the files against the real one, and a check that can fail.

@req HW-148
"""
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import i2c_priors  # noqa: E402


def board(name, chip, sda, scl, *addresses, own=False):
    bus = {"sda": sda, "scl": scl, "parts": [{"addr": ["0x%02x" % address for address in addresses]}]}
    return {"id": name, "layers": {"curated": "x" if own else None},
            "facts": {"chip": {"value": chip}, "i2c_buses": {"state": "value", "value": [bus]}}}


def corpus(path, boards):
    path.write_text(json.dumps({"boards": boards}))
    return i2c_priors.load_buses(path)


class Ranking(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "board-data.json"

    def test_global_order_is_by_boards_then_address(self):
        buses = corpus(self.path, [board("a", "S3", 1, 2, 0x5D), board("b", "S3", 3, 4, 0x5D, 0x14), board("c", "S3", 5, 6, 0x38)])
        self.assertEqual(i2c_priors.frequent(buses), [0x5D, 0x14, 0x38])

    def test_pair_prior_comes_first_and_the_global_order_pads_it(self):
        buses = corpus(self.path, [board("a", "S3", 1, 2, 0x5D), board("b", "S3", 3, 4, 0x5D), board("c", "S3", 7, 8, 0x51),
                                   board("d", "P4", 7, 8, 0x40)])
        self.assertEqual(i2c_priors.ranked(buses, "S3", (7, 8))[:3], [0x51, 0x5D, 0x40])
        self.assertEqual(i2c_priors.ranked(buses, "S3", (9, 10))[0], 0x5D)
        self.assertEqual(i2c_priors.ranked(buses, "S3", (7, 8), size=2), [0x51, 0x5D])

    def test_a_bus_without_pins_or_a_valid_address_is_not_ranked(self):
        buses = corpus(self.path, [board("a", "S3", 1, 2, 0x07, 0x78), board("b", "S3", None, 2, 0x5D), board("c", "S3", 1, 2, 0x5D)])
        self.assertEqual([bus["board"] for bus in buses], ["c"])

    def test_leave_one_out_never_sees_the_board_it_judges(self):
        buses = corpus(self.path, [board("a", "S3", 1, 2, 0x5D), board("b", "S3", 1, 2, 0x5D), board("alone", "S3", 1, 2, 0x51)])
        hits, total, _, misses = i2c_priors.leave_one_out(buses, "pair")
        self.assertEqual((hits, total, [bus["board"] for bus in misses]), (2, 3, ["alone"]))

    def test_own_boards_leave_the_unknown_count(self):
        buses = corpus(self.path, [board("a", "S3", 1, 2, 0x5D), board("own", "S3", 1, 2, 0x5D, own=True)])
        self.assertEqual(i2c_priors.leave_one_out(buses, "global", only_unknown=True)[1], 1)


class Files(unittest.TestCase):
    def test_the_committed_header_is_what_write_makes(self):
        self.assertEqual(i2c_priors.main(["check"]), 0)

    def test_the_priors_are_written_where_asked_and_are_not_in_git(self):
        with tempfile.TemporaryDirectory() as directory:
            self.assertEqual(i2c_priors.main(["write", "--out", directory]), 0)
            self.assertEqual((Path(directory) / i2c_priors.PRIORS.name).read_text(), i2c_priors.priors_text(i2c_priors.load_buses()))
        tracked = subprocess.run(["git", "ls-files", "--", str(i2c_priors.PRIORS)], cwd=i2c_priors.ROOT, capture_output=True, text=True, check=True).stdout
        self.assertEqual(tracked, "")

    def test_check_fails_when_the_data_moves(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "board-data.json"
            corpus(path, [board("a", "S3", 1, 2, 0x51)])
            self.assertEqual(i2c_priors.main(["check", "--board-data", str(path)]), 1)

    def test_the_list_is_sixteen_distinct_valid_addresses(self):
        document = json.loads(i2c_priors.priors_text(i2c_priors.load_buses()))
        listed = [int(text, 16) for text in document["global"]]
        self.assertEqual(len(listed), 16)
        self.assertEqual(len(set(listed)), 16)
        self.assertTrue(all(0x08 <= address <= 0x77 for address in listed))
        self.assertIn("I2C_RANKED_COUNT 16", i2c_priors.HEADER.read_text())

    def test_the_list_holds_most_real_buses_and_the_pair_prior_helps(self):
        buses = i2c_priors.load_buses()
        global_hits, total, _, _ = i2c_priors.leave_one_out(buses, "global")
        pair_hits, _, _, _ = i2c_priors.leave_one_out(buses, "pair")
        self.assertGreaterEqual(global_hits / total, 0.85)
        self.assertGreaterEqual(pair_hits, global_hits)


if __name__ == "__main__":
    unittest.main()
