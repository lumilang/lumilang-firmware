#!/usr/bin/env python3
"""test_plugc_budget - the pre-compile size gate holds even when nothing is measured yet. @req PLG-4

No build: budget_floor() and refuse_if_over() are pure functions over targets.json/costs.json
and synthetic specs. PLG-4 promises "a set larger than the target's app slot is refused before
it is built and again after it is linked" on every target; before this file, that promise was
silently unmet whenever `plugc measure` had never run for a target (issue #3418 - the esp32
bare target spent a full ninja compile to find out the same thing ESP-IDF's own
check_sizes.py then said, less clearly).
"""
import sys
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "plugin"))
import plugc                                                # noqa: E402


class BudgetFloor(unittest.TestCase):
    def test_falls_back_to_the_base_floor_when_nothing_is_measured(self):
        target_entry = {"app_slot_bytes": 1900544, "base_app_bytes": 2432592}
        with mock.patch.object(plugc, "costs", lambda: {}):
            size, how = plugc.budget_floor({"plugins": {}}, "esp32", target_entry)
        self.assertEqual(size, 2432592)
        self.assertIn("no plugins", how)

    def test_prefers_a_real_prediction_once_one_exists(self):
        target_entry = {"app_slot_bytes": 1900544, "base_app_bytes": 2432592}
        measured = {"esp32": {"base": {"image_bytes": 1000, "archives": {"a.a": 1000}}}}
        with mock.patch.object(plugc, "costs", lambda: measured):
            size, how = plugc.budget_floor({"plugins": {}}, "esp32", target_entry)
        self.assertEqual(size, 1000)
        self.assertEqual(how, "predicted from measured costs")

    def test_neither_measured_nor_floored_is_nothing_to_check(self):
        with mock.patch.object(plugc, "costs", lambda: {}):
            size, how = plugc.budget_floor({"plugins": {}}, "x", {"app_slot_bytes": 1})
        self.assertIsNone(size)
        self.assertIsNone(how)

    def test_a_base_under_the_slot_never_refuses_on_its_own(self):
        # Every real target but the bare esp32 fits empty; the fallback must stay silent there.
        target_entry = {"app_slot_bytes": 2818048, "base_app_bytes": 2216176}
        with mock.patch.object(plugc, "costs", lambda: {}):
            size, how = plugc.budget_floor({"plugins": {}}, "esp32-4mb", target_entry)
        plugc.refuse_if_over(size, target_entry, "esp32-4mb", how)   # must not raise


class RefuseIfOver(unittest.TestCase):
    def test_names_the_slot_the_size_and_the_overage(self):
        target_entry = {"app_slot_bytes": 1900544, "base_app_bytes": 2432592}
        with self.assertRaises(plugc.Refused) as raised:
            plugc.refuse_if_over(2432592, target_entry, "esp32", "the base image alone, no plugins, last measured")
        message = str(raised.exception)
        self.assertIn("1900544", message)
        self.assertIn("532048", message)   # 2,432,592 - 1,900,544

    def test_at_or_under_the_slot_passes(self):
        target_entry = {"app_slot_bytes": 1900544}
        plugc.refuse_if_over(1900544, target_entry, "esp32", "linked")   # must not raise


class Esp32BareTargetStaysCaught(unittest.TestCase):
    """The regression this file exists for: today's real targets.json entry, unmeasured."""

    def test_esp32_bare_target_has_no_recorded_costs(self):
        self.assertNotIn("esp32", plugc.costs())

    def test_esp32_bare_targets_own_base_is_over_its_own_slot(self):
        target_entry = plugc.target("esp32")
        self.assertGreater(target_entry["base_app_bytes"], target_entry["app_slot_bytes"])

    def test_build_would_refuse_before_a_single_file_is_generated(self):
        target_entry = plugc.target("esp32")
        size, how = plugc.budget_floor({"plugins": {}}, "esp32", target_entry)
        self.assertEqual(size, target_entry["base_app_bytes"])
        with self.assertRaises(plugc.Refused):
            plugc.refuse_if_over(size, target_entry, "esp32", how)


class TargetDefinesAreAlwaysExplicit(unittest.TestCase):
    """UI-137, PLG-134: a reused build dir keeps a cached define, so each is passed even when a target names none."""

    def flags(self, target_entry):
        return plugc.sdk_selection(target_entry, {}, "")[1]

    def test_a_target_naming_no_define_builds_with_shadows(self):
        self.assertIn("-DPANEL_SHADOW=1 ", self.flags({"chip": "esp32p4"}))

    def test_a_target_naming_zero_keeps_it(self):
        flags = self.flags({"chip": "esp32s3", "defines": {"PANEL_SHADOW": 0}})
        self.assertIn("-DPANEL_SHADOW=0 ", flags)
        self.assertNotIn("-DPANEL_SHADOW=1", flags)

    def test_only_the_targets_naming_the_session_build_it(self):
        """PLG-134: the network-app worker is in the 8 MB-PSRAM classes alone, and every other build passes 0."""
        session = {name for name, entry in plugc.targets().items()
                   if "-DCAP_PYTHON_SESSION=1 " in self.flags(entry)}
        self.assertEqual(session, {"esp32s3", "esp32s3-4mb", "esp32p4", "esp32p4-rev3"})
        self.assertIn("-DCAP_PYTHON_SESSION=0 ", self.flags({"chip": "esp32s3"}))


class SimulatorBuildOfABoardClass(unittest.TestCase):
    """LAB-13: PANEL_SIM=1 reaches cmake for a class with its own fragments; dropped, the image is a board's and stops in QEMU's missing ADC."""

    def environment(self, value):
        return plugc.sdk_selection(plugc.target("esp32s3-4mb"), {"PANEL_SIM": value}, "")[0]

    def test_the_simulator_backend_is_kept_when_asked_for(self):
        self.assertEqual(self.environment("1").get("PANEL_SIM"), "1")

    def test_any_other_value_builds_the_board(self):
        self.assertNotIn("PANEL_SIM", self.environment("0"))


class ControlStack(unittest.TestCase):
    """@req DEV-54: mqtt-link's task is sized from the set's declared verbs, and a verb without a declaration is refused."""

    def plugin(self, root, pid, source, **declared):
        folder = Path(root) / pid
        folder.mkdir()
        (folder / f"{pid}.c").write_text(source)
        return {"id": pid, "dir": folder, **declared}

    def test_measured_chip_and_quiet_set_get_the_floor(self):
        import tempfile
        with tempfile.TemporaryDirectory() as root:
            quiet = self.plugin(root, "quiet", "/* cap_control_register() is only named here */\nint x;\n")
            self.assertEqual(plugc.control_stack([quiet], "esp32s3"), 6144)
            self.assertEqual(plugc.control_stack([quiet], "esp32c3"), 12288)

    def test_a_declared_verb_raises_it(self):
        import tempfile
        with tempfile.TemporaryDirectory() as root:
            deep = self.plugin(root, "deep", 'void f(void) { cap_control_register("X", 0); }\n', control_stack=12288)
            self.assertEqual(plugc.control_stack([deep], "esp32s3"), 12288)

    def test_an_undeclared_verb_is_refused(self):
        import tempfile
        with tempfile.TemporaryDirectory() as root:
            bare = self.plugin(root, "bare", 'void f(void) { cap_control_register ("X", 0); }\n')
            with self.assertRaises(plugc.Refused):
                plugc.control_stack([bare], "esp32s3")

    def test_every_plugin_in_the_tree_declares_what_it_registers(self):
        import json
        for manifest in sorted((ROOT / "plugin" / "plugins").glob("*/plugin.json")):
            plugin = {**json.loads(manifest.read_text()), "dir": manifest.parent}
            plugc.control_stack([plugin], "esp32s3")

if __name__ == "__main__":
    unittest.main()
