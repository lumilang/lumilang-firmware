#!/usr/bin/env python3
"""Tests of tools/rendercheck.py: the checksum, the pixel formats, the module's run-length code, which bands count, and the pictures of a band that differs. @req MEA-18"""
import base64
import json
import sys
import tempfile
import unittest
from array import array
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rendercheck  # noqa: E402


def encode_pixels(pixels, pixel_bytes):
    """The module's encoder in Python, so decode_pixels is held to the format and not to itself: runs of two or more repeat, others are literal."""
    count = len(pixels) // pixel_bytes
    pixel = lambda index: pixels[index * pixel_bytes:(index + 1) * pixel_bytes]
    out, at = bytearray(), 0
    while at < count:
        run = 1
        while at + run < count and run < 128 and pixel(at) == pixel(at + run):
            run += 1
        if run >= 2:
            out += bytes([run - 1]) + pixel(at)
        else:
            while at + run < count and run < 128 and not (at + run + 1 < count and pixel(at + run) == pixel(at + run + 1)):
                run += 1
            out += bytes([127 + run]) + pixels[at * pixel_bytes:(at + run) * pixel_bytes]
        at += run
    return bytes(out)


def frame_of(width, height, value=0x1234):
    return array("H", [value] * (width * height)).tobytes()


class Pixels(unittest.TestCase):
    def test_fnv1a_matches_the_published_vectors(self):
        self.assertEqual(rendercheck.fnv1a(b""), 2166136261)
        self.assertEqual(rendercheck.fnv1a(b"a"), 0xE40C292C)
        self.assertEqual(rendercheck.fnv1a(b"foobar"), 0xBF9CF968)

    def test_every_rgb565_value_survives_the_host_dump_and_back(self):
        every = array("H", range(65536)).tobytes()
        self.assertEqual(rendercheck.rgb565_of(rendercheck.rgb_of(every)), every)

    def test_run_length_code_round_trips_runs_literals_and_the_128_limits(self):
        for pixel_bytes in (2, 3, 4):
            for shape in ([5] * 300, list(range(200)), [1, 1, 2, 3, 3, 3, 4] * 40, [7]):
                pixels = b"".join(bytes([value % 256] * pixel_bytes) for value in shape)
                self.assertEqual(rendercheck.decode_pixels(encode_pixels(pixels, pixel_bytes), pixel_bytes), pixels)

    def test_a_rectangle_is_its_rows_of_the_tight_frame(self):
        frame = array("H", range(16)).tobytes()   # 4 x 4
        self.assertEqual(array("H", rendercheck.rectangle_bytes(frame, 4, (1, 1, 2, 2))).tolist(), [5, 6, 9, 10])


class Bands(unittest.TestCase):
    def band(self, frame_number, rectangle, crc=0):
        return {"f": frame_number, "x1": rectangle[0], "y1": rectangle[1], "x2": rectangle[2], "y2": rectangle[3], "crc": crc}

    def test_a_band_a_later_band_overlaps_does_not_count(self):
        counted = rendercheck.final_bands([self.band(1, (0, 0, 9, 9)), self.band(2, (5, 5, 14, 14)), self.band(2, (20, 0, 29, 9))])
        self.assertEqual([found[1] for found in counted], [(5, 5, 14, 14), (20, 0, 29, 9)])

    def test_a_matching_band_matches_and_one_pixel_off_differs(self):
        frame = frame_of(8, 8)
        rectangle = (2, 2, 5, 5)
        crc = rendercheck.fnv1a(rendercheck.rectangle_bytes(frame, 8, rectangle))
        matching, differing, _ = rendercheck.compare_bands([self.band(1, rectangle, crc)], frame, 8)
        self.assertEqual((len(matching), len(differing)), (1, 0))
        wrong = bytearray(frame)
        wrong[(3 * 8 + 3) * 2] ^= 1   # the host's picture has one pixel the board's does not
        matching, differing, _ = rendercheck.compare_bands([self.band(1, rectangle, crc)], bytes(wrong), 8)
        self.assertEqual((len(matching), len(differing)), (0, 1))

    def test_a_band_inside_panel_layers_is_apart_one_reaching_out_compared(self):
        areas = [(0, 0, 3, 7), (4, 0, 7, 3)]
        inside, reaching = self.band(1, (1, 1, 6, 2)), self.band(1, (2, 5, 6, 7))
        matching, differing, panel = rendercheck.compare_bands([inside, reaching], frame_of(8, 8), 8, areas)
        self.assertEqual(([found[1] for found in panel], [found[1] for found in differing]), ([(1, 1, 6, 2)], [(2, 5, 6, 7)]))

    def test_a_stream_line_is_read_only_whole(self):
        self.assertEqual(rendercheck.parse_json_line('@@BAND {"f":1,"crc":7}', "BAND"), {"f": 1, "crc": 7})
        self.assertIsNone(rendercheck.parse_json_line('@@BANDEND {"v":1}', "BAND"))
        self.assertIsNone(rendercheck.parse_json_line("@@BAND {broken", "BAND"))


class Pulls(unittest.TestCase):
    def answer(self, pixels, pixel_bytes=2, chunk=8):
        coded = encode_pixels(pixels, pixel_bytes)
        pieces = [coded[at:at + chunk] for at in range(0, len(coded), chunk)]
        lines = [f'@@BANDDATA {{"i":{index},"d":"{base64.b64encode(piece).decode()}"}}' for index, piece in enumerate(pieces)]
        end = {"v": 1, "pixel_bytes": pixel_bytes, "raw": len(pixels), "coded": len(coded), "chunks": len(pieces), "crc": rendercheck.fnv1a(pixels)}
        return lines + ["@@BANDEND " + json.dumps(end)]

    def test_a_pull_is_decoded_and_held_to_its_length_and_crc(self):
        pixels = array("H", [1, 1, 1, 2, 3, 4, 4, 4]).tobytes()
        self.assertEqual(rendercheck.pulled_rectangle(lambda line: self.answer(pixels), (0, 0, 7, 0)), (pixels, "ok"))
        spoiled = self.answer(pixels)
        spoiled[-1] = spoiled[-1].replace('"crc":', '"crc":1')
        self.assertIsNone(rendercheck.pulled_rectangle(lambda line: spoiled, (0, 0, 7, 0))[0])

    def test_a_lost_chunk_is_named(self):
        lines = self.answer(array("H", range(40)).tobytes())
        pixels, why = rendercheck.pulled_rectangle(lambda line: lines[:1] + lines[2:], (0, 0, 39, 0))
        self.assertIsNone(pixels)
        self.assertIn("chunks", why)

    def test_a_rectangle_over_the_size_cap_is_pulled_in_halves(self):
        wide = array("H", range(16)).tobytes()   # 8 x 2
        asked = []

        def channel(line):
            asked.append(line)
            x1, y1, x2, y2 = (int(word) for word in line.split()[2:])
            if y2 > y1:
                return ['@@BANDEND {"v":1,"err":"the coded answer is over 8192 B: pull less of it"}']   # the cap without PSRAM
            return self.answer(wide[(y1 * 8 + x1) * 2:(y1 * 8 + x2 + 1) * 2])

        pixels, why = rendercheck.pulled_rectangle(channel, (0, 0, 7, 1))
        self.assertEqual((pixels, why), (wide, "in halves"))
        self.assertEqual(asked, ["BAND PULL 0 0 7 1", "BAND PULL 0 0 7 0", "BAND PULL 0 1 7 1"])


class Pictures(unittest.TestCase):
    def test_the_three_pictures_and_the_differing_pixel_count(self):
        expected = frame_of(4, 3)
        actual = bytearray(expected)
        actual[(1 * 4 + 2) * 2] ^= 0x10   # one pixel
        with tempfile.TemporaryDirectory() as work:
            differing = rendercheck.write_band(Path(work) / "band", (0, 0, 3, 2), expected, bytes(actual), {"board": "x"})
            names = sorted(path.name for path in (Path(work) / "band").iterdir())
            said = json.loads((Path(work) / "band" / "said.json").read_text())
        self.assertEqual(differing, 1)
        self.assertEqual(names, ["actual.png", "diff.png", "expected.png", "said.json"])
        self.assertEqual((said["differing_pixels"], said["board"]), (1, "x"))

    def test_an_unpulled_band_writes_the_expected_picture_and_why(self):
        with tempfile.TemporaryDirectory() as work:
            rendercheck.write_band(Path(work) / "band", (0, 0, 1, 1), frame_of(2, 2), None, {"why": "busy"})
            self.assertEqual(sorted(path.name for path in (Path(work) / "band").iterdir()), ["expected.png", "said.json"])


class FakeBroker:
    """The client `follow` reads: a script of (topic, text) the board side said, and a board that answers `BAND PULL` from its own frame."""

    def __init__(self, script, board_frame, width, tree=()):
        self.script, self.board_frame, self.width, self.published, self.tree = list(script), board_frame, width, [], None if tree is None else list(tree)

    def subscribe(self, topic):
        pass

    def publish(self, topic, payload):
        self.published.append((topic, payload))
        up = topic.replace("/dn/ctrl", "/up/ctrl")
        if payload == "BAND ON":
            self.script.insert(0, (up, '@@BANDCFG {"v":1,"stream":true,"to":"reply channel"}'))
            return
        if payload == "TREE":
            answer = ["@@ERR TREE: this image is built without the tree dump"] if self.tree is None else \
                ["@@TREE_BEGIN", *("@@W " + json.dumps(row) for row in self.tree), "@@TREE_END"]
            self.script.insert(0, (up, "\n".join(answer)))
            return
        rectangle = tuple(int(word) for word in payload.split()[2:])
        pixels = rendercheck.rectangle_bytes(self.board_frame, self.width, rectangle)
        coded = encode_pixels(pixels, 2)
        lines = [f'@@BANDDATA {{"i":0,"d":"{base64.b64encode(coded).decode()}"}}',
                 "@@BANDEND " + json.dumps({"v": 1, "pixel_bytes": 2, "raw": len(pixels), "coded": len(coded), "chunks": 1, "crc": rendercheck.fnv1a(pixels)})]
        self.script.append((topic.replace("/dn/ctrl", "/up/ctrl"), "\n".join(lines)))

    def poll(self, deadline):
        while self.script:
            topic, text = self.script.pop(0)
            yield topic, text.encode()


class Watch(unittest.TestCase):
    def run_watch(self, board_frame, host_frame, tree=(), theme=None, drawn=None):
        width = 8
        crc = rendercheck.fnv1a(board_frame)
        band = '@@BAND {"f":3,"x1":0,"y1":0,"x2":7,"y2":7,"crc":%d,"last":1}' % crc
        script = [("disp/b/dn/lumilang/doc", '{"lumilang":1}'), ("disp/b/dn/lumilang/state", '{"t":1}'), *([("disp/b/up/lumilang/theme", theme)] if theme else []),
                  ("disp/b/up/ctrl", band)]
        broker = FakeBroker(script, board_frame, width, tree)
        draw = lambda *arguments: (drawn.append(arguments[6:]) if drawn is not None else None, host_frame)[1]
        with tempfile.TemporaryDirectory() as work:
            session = rendercheck.Session("b", "unused", width, 8, 150, work, draw=draw)
            arguments = type("Arguments", (), {"seconds": 0.6, "settle": 0.05})()
            counts = rendercheck.follow(session, broker, arguments)
            saved = sorted(path.name for path in session.out.glob("band-*/*"))
            said = json.loads((session.out / "band-001" / "said.json").read_text()) if saved else None
        return counts, broker.published, saved, said

    def test_a_matching_frame_pulls_and_writes_nothing(self):
        frame = frame_of(8, 8)
        counts, published, saved, _ = self.run_watch(frame, frame)
        self.assertEqual((counts["matched"], counts["differed"], saved), (1, 0, []))
        self.assertEqual(published, [("disp/b/dn/ctrl", "BAND ON"), ("disp/b/dn/ctrl", "TREE")], "the stream is turned on, the panel's layers asked, nothing pulled")

    def test_a_frame_that_differs_is_pulled_and_written(self):
        board = bytearray(frame_of(8, 8))
        board[(2 * 8 + 5) * 2] ^= 0xFF   # the board drew one pixel the host did not
        counts, published, saved, said = self.run_watch(bytes(board), frame_of(8, 8))
        self.assertEqual((counts["differed"], published[2:]), (1, [("disp/b/dn/ctrl", "BAND PULL 0 0 7 7")]))
        self.assertEqual(saved, ["actual.png", "diff.png", "expected.png", "said.json"])
        self.assertEqual((said["differing_pixels"], said["buffer_changed_since_stream"]), (1, False))


    def test_a_band_inside_the_fps_graph_is_apart_and_not_pulled(self):
        board = bytearray(frame_of(8, 8))
        board[0] ^= 0xFF
        graph = {"layer": "sys_fps", "depth": 1, "x": 0, "y": 0, "w": 8, "h": 8, "hidden": False}
        counts, published, saved, _ = self.run_watch(bytes(board), frame_of(8, 8), tree=[graph])
        self.assertEqual((counts["panel_layer"], counts["differed"], published[2:], saved), (1, 0, [], []))

    def test_without_the_tree_dump_the_host_lays_out_the_layers(self):
        board = bytearray(frame_of(8, 8))
        board[0] ^= 0xFF
        laid_out = rendercheck.panel_layer_areas
        rendercheck.panel_layer_areas = lambda *arguments: [(0, 0, 7, 7)]
        try:
            counts, published, saved, _ = self.run_watch(bytes(board), frame_of(8, 8), tree=None)
        finally:
            rendercheck.panel_layer_areas = laid_out
        self.assertEqual((counts["panel_layer"], counts["differed"], saved), (1, 0, []))

    def test_the_host_draws_with_the_theme_the_board_reports(self):
        report = json.dumps({"theme": "hearth-dark", "contract": {"name": "display-fleet-panel", "version": 2},
                             "walked": {"bg": ["#101010", "#121212"], "fg": ["#e7e7e7", "#e7e7e7"]}, "refused": {}, "rebuilt": True})
        drawn = []
        frame = frame_of(8, 8)
        self.run_watch(frame, frame, theme=report, drawn=drawn)
        theme, environment = drawn[0]
        self.assertEqual(json.loads(theme), {"mode": "dark", "colors": {"bg": "#101010", "fg": "#e7e7e7"}})
        self.assertEqual(environment, {"LUMILANG_THEME": "hearth-dark"})


if __name__ == "__main__":
    unittest.main()
