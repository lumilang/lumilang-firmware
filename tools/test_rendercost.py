#!/usr/bin/env python3
"""rendercost's history rows: what `record` derives from one tier's phases. @req MEA-3 @req MEA-8"""
import unittest

import rendercost


class Record(unittest.TestCase):
    def test_tracked_documents_are_measurable(self):
        for name in rendercost.RECORDED:
            self.assertIn(name, rendercost.DOCS)

    def test_row_sums_open_and_folds_settle_into_patch(self):
        row = rendercost.record_row({"parse": 1, "build": 20, "draw": 300, "patch": 4000, "settle": 50000,
                                     "steady": 99, "steady_per_frame": 3.4})
        self.assertEqual(row, {"parse": 1, "build": 20, "draw": 300, "open": 321, "patch": 54000, "steady": 3})


class Inval(unittest.TestCase):
    def test_summary_sums_the_patch_refreshes_and_keeps_the_stale_count(self):
        row = dict.fromkeys(rendercost.INVAL_SUM, 1)
        rows = [dict(row, phase=0, area_px=99), dict(row, phase=2), dict(row, phase=2, area_px=5), dict(row, phase=3)]
        t = rendercost.inval_summary(rows, {"stale_px": 2, "stale_off_edge": 0})
        self.assertEqual((t["refreshes"], t["area_px"], t["raw"], t["stale_px"], t["stale_off_edge"]), (2, 6, 2, 2, 0))


class Pixels(unittest.TestCase):
    DRAW = {"raster_px": 375182, "raster_calls": 233, "overdraw": 4.885, "flushed_px": 76800, "vs_flushed": 4.885, "flat": 77244, "blend": 13440,
            "masked": 9536, "kernel": 71680, "poly": 123192, "image": 76800, "text": 3290, "other": 0, "kernel_share": 0.191, "est_instr": 37875000}

    def test_first_draw_and_patch_redraw_read_flat_from_the_meter(self):
        redraw = dict(self.DRAW, raster_px=1600, flushed_px=1600, vs_flushed=1.0)
        keys = rendercost.pixel_keys({"nodes": 9, "pixel_meter": {"v": 1, "screen_px": 76800, "draws": 3, "first": self.DRAW}, "pixel_meter_patch": redraw})
        self.assertEqual((keys["screen_px"], keys["raster_px"], keys["overdraw"], keys["kernel"], keys["draws"]), (76800, 375182, 4.885, 71680, 3))
        self.assertEqual((keys["patch"]["raster_px"], keys["patch"]["flushed_px"], keys["patch"]["vs_flushed"]), (1600, 1600, 1.0))

    def test_a_run_without_the_meter_adds_no_keys(self):
        self.assertIsNone(rendercost.pixel_keys({"nodes": 9, "draw_px": 76800}))
        self.assertNotIn("patch", rendercost.pixel_keys({"pixel_meter": {"v": 1, "screen_px": 1, "draws": 1, "first": self.DRAW}}))


if __name__ == "__main__":
    unittest.main()
