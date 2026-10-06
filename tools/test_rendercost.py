#!/usr/bin/env python3
"""rendercost's history rows: what `record` derives from one tier's phases. @req MEA-3"""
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


if __name__ == "__main__":
    unittest.main()
