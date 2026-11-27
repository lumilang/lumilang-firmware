#!/usr/bin/env python3
"""test_plugc_tree_dump - which chip images carry the tree dump by default. @req LAB-13

No build: dump_flag() is a pure function of the spec and the environment. A build in a lab (LAB_NAME, signed with the lab's own key)
answers TREE; one built anywhere else, CI's release builds included, and an explicit PANEL_TREE_DUMP=0 do not.
"""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import plugc  # noqa: E402

CHIP_SPECIFICATION = {"chip": "esp32s3"}


def tree(**env):
    return "-DPANEL_TREE_DUMP=ON" in plugc.dump_flag(CHIP_SPECIFICATION, env)


class TreeDumpDefault(unittest.TestCase):
    def test_a_lab_build_carries_it_signed_or_not(self):
        self.assertTrue(tree(LAB_NAME="lab"))
        self.assertTrue(tree(LAB_NAME="lab", PANEL_OTA_KEY="-----BEGIN PRIVATE KEY-----"))

    def test_a_signed_build_outside_a_lab_does_not(self):
        self.assertFalse(tree(PANEL_OTA_KEY="-----BEGIN PRIVATE KEY-----"))
        self.assertFalse(tree())

    def test_the_switch_wins_either_way(self):
        self.assertFalse(tree(LAB_NAME="lab", PANEL_TREE_DUMP="0"))
        self.assertTrue(tree(PANEL_TREE_DUMP="1", PANEL_OTA_KEY="key"))


if __name__ == "__main__":
    unittest.main()
