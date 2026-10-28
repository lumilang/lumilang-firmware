#!/usr/bin/env python3
"""lumilangcompare's inputs, bundle, pixel rule, console reader and table: no render, no QEMU (the measured selftest is
`lumilangcompare.py selftest`, on demand). @req MEA-3"""
import json
import struct
import tempfile
import unittest
from pathlib import Path

import lumilangcompare


class Board(unittest.TestCase):
    def test_bands_follow_the_panels_draw_buffer_budget(self):
        self.assertEqual(lumilangcompare.parse_board("480x480")["band_lines"], 51)
        self.assertEqual(lumilangcompare.parse_board("240-round"), {"name": "240-round", "width": 240, "height": 240, "round": True, "band_lines": 24})
        self.assertEqual(lumilangcompare.parse_board("800x480-round")["band_lines"], 61)
        self.assertEqual(lumilangcompare.parse_board("480x320", 10)["band_lines"], 10)

    def test_a_malformed_board_is_refused(self):
        with self.assertRaises(SystemExit):
            lumilangcompare.parse_board("wide")


class Events(unittest.TestCase):
    def test_forms(self):
        self.assertEqual(lumilangcompare.parse_event("sweep:v0=100", 0), ("sweep", {"v0": 100}))
        self.assertEqual(lumilangcompare.parse_event("a.b=1.5,c=text", 1), ("event 2", {"a.b": 1.5, "c": "text"}))
        self.assertEqual(lumilangcompare.parse_event('go:{"x":[1,2]}', 0), ("go", {"x": [1, 2]}))

    def test_an_empty_patch_is_refused(self):
        with self.assertRaises(SystemExit):
            lumilangcompare.parse_event("nokey", 0)

    def test_events_apply_one_on_another(self):
        steps = lumilangcompare.event_states({"v": 0, "w": 1}, [("a", {"v": 100}), ("b", {"v": 95})])
        self.assertEqual([step["before"]["v"] for step in steps], [0, 100])
        self.assertEqual([step["after"] for step in steps], [{"v": 100, "w": 1}, {"v": 95, "w": 1}])

    def test_a_touch_is_an_event_that_leaves_the_servers_state(self):
        self.assertEqual(lumilangcompare.parse_event("on:tap@10,20", 0), ("on", "tap 10 20"))
        self.assertEqual(lumilangcompare.parse_event("drag@1,2,3,4,10", 0), ("event 1", "drag 1 2 3 4 10"))
        self.assertEqual(lumilangcompare.parse_event("hold:press@5,6,30", 0), ("hold", "drag 5 6 5 6 30"))
        steps = lumilangcompare.event_states({"v": 0}, [lumilangcompare.parse_event("a:tap@1,2", 0), ("b", {"v": 5})])
        self.assertEqual([step["touch"] for step in steps], ["tap 1 2", None])
        self.assertEqual([step["after"] for step in steps], [{"v": 0}, {"v": 5}])

    def test_a_state_key_named_touch_is_still_a_patch(self):
        steps = lumilangcompare.event_states({}, [lumilangcompare.parse_event("touch=5", 0)])
        self.assertEqual((steps[0]["touch"], steps[0]["after"]), (None, {"touch": 5}))

    def test_a_touch_with_the_wrong_count_of_numbers_is_refused(self):
        with self.assertRaises(SystemExit):
            lumilangcompare.parse_event("tap@1,2,3", 0)
        with self.assertRaises(SystemExit):
            lumilangcompare.parse_event("drag@1,2,3,4,0", 0)


class Variants(unittest.TestCase):
    def test_labels_paths_and_generators(self):
        with tempfile.TemporaryDirectory() as temporary:
            temporary = Path(temporary)
            (temporary / "a.lumi.json").write_text('{ "lumilang": 1,  "root": {"type":"box"} }')
            (temporary / "gen.py").write_text('import sys; print(\'{"lumilang":1,"root":{"type":"box","id":"%s"}}\' % sys.argv[1])')
            variants = lumilangcompare.load_variants([f"plain={temporary / 'a.lumi.json'}", str(temporary / "a.lumi.json"), f"{temporary / 'gen.py'} x1",
                                               f"made={temporary / 'gen.py'} x2"], temporary)
        self.assertEqual([variant["label"] for variant in variants], ["plain", "a", "gen x1", "made"])
        self.assertEqual(variants[0]["text"], '{"lumilang":1,"root":{"type":"box"}}')
        self.assertEqual(variants[0]["wire_bytes"], len(variants[0]["text"]))

    def test_the_same_label_twice_is_numbered(self):
        with tempfile.TemporaryDirectory() as temporary:
            temporary = Path(temporary)
            (temporary / "a.lumi.json").write_text('{"lumilang":1}')
            variants = lumilangcompare.load_variants([str(temporary / "a.lumi.json")] * 2, temporary)
        self.assertEqual([variant["label"] for variant in variants], ["a", "a #2"])


class Bundle(unittest.TestCase):
    def test_layout_is_the_one_the_bench_reads(self):
        board = lumilangcompare.parse_board("240-round")
        variants = [{"label": "arc", "text": '{"lumilang":1}'}, {"label": "poly", "text": '{"lumilang":2}'}]
        steps = lumilangcompare.event_states({"v": 0}, [("sweep", {"v": 100})])
        blob = lumilangcompare.bundle(board, variants, steps, {"x": 1, "y": 2, "width": 3, "height": 4})
        (length,) = struct.unpack("<I", blob[:4])
        self.assertEqual(length, len(blob) - 4)
        fields = blob[4:].decode().split("\0")[:-1]
        self.assertEqual(fields[:4], ["FCMP1", "w=240 h=240 round=1 band=24 warm=1", "2", "1,2,3,4"])
        self.assertEqual(fields[4:9], ["arc", '{"lumilang":1}', '{"v":0}', "1", "sweep"])
        self.assertEqual(fields[9], '{"v":100}')
        self.assertEqual(fields[10], "poly")
        self.assertEqual(len(fields), 4 + 2 * (4 + 2))

    def test_a_touch_reaches_the_bench_as_its_script_step(self):
        board = lumilangcompare.parse_board("480x320")
        steps = lumilangcompare.event_states({"v": 0}, [lumilangcompare.parse_event("drag:drag@1,2,3,4,10", 0)])
        fields = lumilangcompare.bundle(board, [{"label": "a", "text": "{}"}], steps, None)[4:].decode().split("\0")[:-1]
        self.assertEqual(fields[-2:], ["drag", "@T drag 1 2 3 4 10"])


class Pixels(unittest.TestCase):
    def panel(self, width, height, lit=()):
        data = bytearray(width * height * 3)
        for x, y in lit:
            data[(y * width + x) * 3:(y * width + x) * 3 + 3] = b"\xff\x10\x20"
        return bytes(data)

    def test_identical_panels(self):
        diff = lumilangcompare.diff_panels(self.panel(10, 10), self.panel(10, 10), 10, 10)
        self.assertEqual((diff["changed_px"], diff["box"]), (0, None))
        self.assertEqual(lumilangcompare.box_verdict(diff, None), ("identical", 0.0))

    def test_changed_pixels_their_box_and_the_two_percent_rule(self):
        # four corner pixels of a 50x50 box: 4 / 2500 = 0.16 %, an edge-level difference
        corners = [(0, 0), (49, 0), (0, 49), (49, 49)]
        diff = lumilangcompare.diff_panels(self.panel(60, 60), self.panel(60, 60, corners), 60, 60)
        self.assertEqual((diff["changed_px"], diff["box"], diff["largest_step"]), (4, [0, 0, 49, 49], 255))
        self.assertEqual(lumilangcompare.box_verdict(diff, None)[0], "edge")
        solid = lumilangcompare.diff_panels(self.panel(60, 60), self.panel(60, 60, [(x, y) for x in range(10) for y in range(10)]), 60, 60)
        self.assertEqual(lumilangcompare.box_verdict(solid, None), ("visible", 1.0))

    def test_the_rule_is_taken_in_a_given_box(self):
        diff = lumilangcompare.diff_panels(self.panel(60, 60), self.panel(60, 60, [(x, 0) for x in range(10)]), 60, 60)
        self.assertEqual(lumilangcompare.box_verdict(diff, None)[0], "visible")
        self.assertEqual(lumilangcompare.box_verdict(diff, {"x": 0, "y": 0, "width": 60, "height": 60})[0], "edge")


class Console(unittest.TestCase):
    LINES = ('boot noise\n@@FCMP BAND {"w":480,"h":480,"round":0,"lines":51}\n'
             '@@FCMP OPEN {"variant":"arc","build":5,"first":6,"pool_built":300}\n'
             '@@FCMP STEADY {"variant":"arc","idle":4,"redraw":9}\n'
             '@@FCMP EVENT {"variant":"arc","event":"sweep","instr":77,"refreshes":10}\n'
             '@@FCMP AFTER {"variant":"arc","pool":1,"heap":2}\n@@FCMP DONE {"variants":1}\n')

    def test_variants_are_gathered_by_label(self):
        variants, band = lumilangcompare.parse_console(self.LINES)
        self.assertEqual(band["lines"], 51)
        self.assertEqual(variants["arc"]["open"]["build"], 5)
        self.assertEqual(variants["arc"]["events"][0]["instr"], 77)

    def test_no_band_line_is_a_failure_with_the_console_tail(self):
        with self.assertRaises(SystemExit) as caught:
            lumilangcompare.parse_console("Guru Meditation Error: Core 0\n")
        self.assertIn("Guru Meditation", str(caught.exception))

    def test_a_refusal_by_the_bench_stops_the_run(self):
        with self.assertRaises(SystemExit):
            lumilangcompare.parse_console('@@FCMP FATAL {"why":"no bundle"}\n')


class Table(unittest.TestCase):
    def test_the_first_row_is_plain_and_the_rest_carry_a_ratio(self):
        cells = lumilangcompare.column([{"n": 2_000_000}, {"n": 3_000_000}, {"n": 1_000_000}], lambda row: row["n"], "M")
        self.assertEqual(cells, ["2.00 M", "3.00 M (1.50x)", "1.00 M (0.50x)"])

    def test_a_missing_figure_has_no_ratio(self):
        self.assertEqual(lumilangcompare.column([{"n": 5}, {"n": None}], lambda row: row["n"]), ["5", "-"])

    def test_markdown_table_shape(self):
        text = lumilangcompare.table(["variant", "px"], [["a", "1"], ["b", "2"]])
        self.assertEqual(text.splitlines()[1], "|---|---:|")


class SelftestDocuments(unittest.TestCase):
    def test_the_known_difference_is_one_colour_and_ten_nodes(self):
        red = json.loads(lumilangcompare.selftest_document("#c0392b"))
        blue = json.loads(lumilangcompare.selftest_document("#2980b9", spare=10))
        self.assertEqual(len(blue["root"]["children"]) - len(red["root"]["children"]), 10)
        self.assertNotEqual(red["root"]["children"][0]["style"], blue["root"]["children"][0]["style"])
        self.assertEqual(json.loads(lumilangcompare.selftest_document("#c0392b", spaced=True)), red)


if __name__ == "__main__":
    unittest.main()
