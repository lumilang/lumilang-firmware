#!/usr/bin/env python3
"""test_display_options - the Display screen (UI-119) against screen_confirm.c and a fake store, its documents through lumilang, its slips red.

    python3 panel/test/test_display_options.py [--mutants] [--no-render]

1. Builds test_display_options.c (screen_confirm.c included, every store and NVS write watched) with display_options.c and runs it:
   the controls by bus, each change through panel_settings_propose() on trial exactly as the generated FIELDS table classes it,
   dtest/resume after kept, reverted, FREE-only and interrupted trials, the pixel clock's picks, the board's id in its spellings, the walk
   down to 8 MHz and back up to the board's own, a raise given no verdict, the hand-over with the test.
2. Renders the document of an spi, an rgb and a dsi board with harness.py's tier-2 renderer (real LVGL and lumilang) at 320x240:
   drawn, nothing refused. --no-render skips it where no host LVGL is built.
3. --mutants plants each slip of MUTANTS into a copy of display_options.c, a planted direct write among them; each must go red.
Exit 0 passed, 1 failed, 2 could not build.

@req UI-119 @req HW-197
"""
import json
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "plugin" / "host"), str(ROOT / "lumilang")]
import yaml  # noqa: E402
import harness  # noqa: E402
import firmware_headers  # noqa: E402  (harness puts tools/ on the path)

TEST = ROOT / "panel" / "test"
MAIN = ROOT / "panel" / "main"
SOURCE = MAIN / "display_options.c"
CARRIER = "clock-face"   # any app: the renderer draws the --doc given in place of its view
BUSES = {"spi": 1, "rgb": 3, "dsi": 4}
UNTAKEN = ("unknown_types", "ignored_props", "truncated", "image_placeholders")   # @@LUMILANG counts that must be 0
MUTANTS = (
    ("a planted direct write", "    esp_err_t outcome = panel_settings_propose(proposal, SOURCE, false);",
     "    panel_config_store(proposal);\n    esp_err_t outcome = panel_settings_propose(proposal, SOURCE, false);"),
    ("a planted NVS key", "    panel_nvs_byte_set(RESUME_SPACE, RESUME_KEY, 1);",
     "    panel_nvs_byte_set(RESUME_SPACE, RESUME_KEY, 1);\n    panel_nvs_byte_set(\"dtest\", \"mode\", 1);"),
    ("invert's control moves byte order", "CONTROL_FLAG, CONTROLLER_BUSES, offsetof(panel_config_t, invert)",
     "CONTROL_FLAG, CONTROLLER_BUSES, offsetof(panel_config_t, swap_bytes)"),
    ("the trial asked for live", "panel_settings_propose(proposal, SOURCE, false)", "panel_settings_propose(proposal, SOURCE, true)"),
    ("invert on an rgb bus", '"Invert colours", CONTROL_FLAG, CONTROLLER_BUSES,', '"Invert colours", CONTROL_FLAG, COLOUR_BUSES,'),
    ("polarity without a backlight pin", "backlight_active_low)) {\n        return pin;", "backlight_active_low)) {\n        return true;"),
    ("a dimming pick on an expander's backlight line", "return pin && !(config->expander[0] && config->expander_pins[BOARD_IO_EXPANDER_BACKLIGHT] >= 0);", "return pin;"),
    ("a typed rate dropped from the picks", "    choices[CHOICES_MOST - 1] = listed ? choices[CHOICES_MOST - 1] : stored;\n", ""),
    ("a dimming pick with no backlight pin", "return pin && !(config->expander[0]", "return !(config->expander[0]"),
    ("a board with no stated minimum climbs from 8 MHz", "*lowest = row->pclk_min_hz > 0 ? row->pclk_min_hz : row->pclk_hz;",
     "*lowest = row->pclk_min_hz > 0 ? row->pclk_min_hz : 8000000;"),
    ("the stated minimum is ignored", "*lowest = row->pclk_min_hz > 0 ? row->pclk_min_hz : row->pclk_hz;", "*lowest = row->pclk_hz;"),
    ("the picks start under the stated minimum", "*lowest = row->pclk_min_hz > 0 ? row->pclk_min_hz : row->pclk_hz;",
     "*lowest = (row->pclk_min_hz > 0 ? row->pclk_min_hz : row->pclk_hz) - CLOCK_STEP_HZ;"),
    ("the ceiling is the stored clock, as it shipped", "top = board_clock_of(screen->stored.id, stored, &lowest),", "top = (board_clock_of(screen->stored.id, stored, &lowest), stored),"),
    ("a board with no clock of its own is given a ceiling", "            return row->pclk_hz;\n        }\n    }\n    return fallback;", "            return row->pclk_hz;\n        }\n    }\n    return fallback + CLOCK_STEP_HZ;"),
    ("a stored clock above the board's lifts the ceiling", "limit = top > stored ? top : stored;", "limit = top > stored ? top : stored;\n    top = stored > top ? stored : top;"),
    ("the limit takes the lower of the board's and the stored clock", "limit = top > stored ? top : stored;", "limit = top < stored ? top : stored;"),
    ("the board's own clock is not a rung", "rung = rung >= top ? limit : top - rung > CLOCK_STEP_HZ ? rung + CLOCK_STEP_HZ : top;",
     "rung = rung >= top ? limit : rung + CLOCK_STEP_HZ;"),
    ("a stored clock off the ladder is not among the picks", "pick = stored > pick && stored < rung ? stored : rung;", "pick = rung;"),
    ("the picks reach only below the stored clock", "choices[CHOICES_MOST - 2] > stored", "choices[CHOICES_MOST - 1] >= stored"),
    ("the window starts at the stored clock", "choices[CHOICES_MOST - 2] > stored", "choices[0] >= stored"),
    ("the window never moves off the floor", "|| (count == CHOICES_MOST && choices[CHOICES_MOST - 2] > stored)", "|| count == CHOICES_MOST"),
    ("a step of 1 MHz", "#define CLOCK_STEP_HZ 2000000", "#define CLOCK_STEP_HZ 1000000"),
    ("five picks", "#define CHOICES_MOST 4 ", "#define CHOICES_MOST 5 "),
    ("a control with one pick is shown", "choices_of(screen, control, choices) > 1", "choices_of(screen, control, choices) > 0"),
    ("the picks follow the staged clock, not the stored one", "int stored = screen->stored.rgb.pclk_hz,", "int stored = screen->staged.rgb.pclk_hz,"),
    ("a board's clock is read from any board's row", "        if (board_io_id_equal(row->board, id)) {", "        if (board_io_id_equal(row->board, id) || 1) {"),
    ("no board's clock is found", "        if (board_io_id_equal(row->board, id)) {", "        if (board_io_id_equal(row->board, id) && 0) {"),
    ("an id that begins like a board's finds its clock", "board_io_id_equal(row->board, id)", "!strncmp(row->board, id, 8)"),
    ("only the exact spelling of an id finds its clock", "board_io_id_equal(row->board, id)", "!strcmp(row->board, id)"),
    ("a pick not offered is taken", "        if (!strcmp(text, pick)) {", "        if (1) {"),
    ("Apply says nothing of the trial", 'asks ? "Apply, restart and confirm" : "Apply and restart"', '"Apply and restart"'),
    ("a field the screen did not change is proposed", "        if (control_changed(s_screen, control)) {", "        if (1) {"),
    ("an offset below 0", "*value + by < 0 ? 0 : *value + by", "*value + by"),
    ("dtest/resume never erased", "        panel_nvs_erase(RESUME_SPACE, RESUME_KEY);\n", ""),
    ("the test opens before the verdict", "    s_resume_on_kept = resume && step == CONFIRM_BOOT_ASK;",
     "    s_resume_on_kept = resume && step == CONFIRM_BOOT_ASK;\n    if (resume && step == CONFIRM_BOOT_ASK) {\n        display_test_request(DISPLAY_TEST_ALIGN);\n    }"),
    ("the test opens after a revert", "if (resume && step == CONFIRM_BOOT_NOTHING) {", "if (resume) {"),
    ("no resume after a kept verdict", "screen_confirm_on_kept(resume_after_kept);", "screen_confirm_on_kept(NULL);\n    (void) resume_after_kept;"),
    ("the test's Settings control unhooked", "    display_test_set_settings_hook(display_options_request);\n", ""),
    ("the screen opens over the test's overlay", "        display_test_stop();   /* its overlay goes on the next LVGL pass; the screen opens after that */\n        return;",
     "        display_test_stop();"),
    ("rotation shown where the glass cannot turn", "if (!panel_orient_live_capable() || !panel_orient_state(&now)) {", "if (!panel_orient_state(&now)) {"),
)


def compile_flags():
    return (["-std=gnu17", "-Wall", "-Wextra", "-Werror", "-g", f"-I{MAIN}", f"-I{TEST}", f"-I{ROOT / 'components' / 'board_io' / 'include'}",
             f"-I{harness.HOST / 'shim'}"] + [f"-I{path}" for path in harness.ENGINE_INCS] + harness.lv_flags())


def bench_board_keys():
    """board_keys.h as the build makes it, with the bench board whose file states a minimum: no board file does yet (HW-197)."""
    import boardgen
    docs = [yaml.safe_load(path.read_text()) for path in sorted((ROOT / "boards").glob("*.yml"))]
    timing = {"pclk_hz": 16000000, "pclk_min_hz": 12000000, "pclk_min_source": "a bench board of this test"}
    benches = [("bench-min", timing), ("bench-wide", {**timing, "pclk_min_hz": 8000000}),
               ("bench-odd", {**timing, "pclk_hz": 12500000, "pclk_min_hz": 8000000})]   # 8 to 16 MHz is five rungs; 12.5 is off the 2 MHz grid
    return boardgen.keys_header([doc for doc in docs if doc and doc.get("id")] +
                                [{"id": name, "panel": {"interface": "rgb", "timing": row}} for name, row in benches])


def build(source, directory):
    """The test binary around a copy of `source` that reads the bench header, or None with the compiler's words."""
    binary = Path(directory) / "test_display_options"
    Path(directory, "board_keys.h").write_text(bench_board_keys())   # found before MAIN's, beside the source
    if Path(source).parent != Path(directory):
        shutil.copy(source, Path(directory) / "display_options.c")
        source = Path(directory) / "display_options.c"
    result = subprocess.run(["cc", *compile_flags(), "-o", str(binary), str(TEST / "test_display_options.c"), str(source), "-lm"],
                            capture_output=True, text=True, check=False)
    if result.returncode:
        print(result.stderr[-2000:])
        return None
    return binary


def run(binary, *args):
    return subprocess.run([str(binary), *args], capture_output=True, text=True, check=False)


def renders(binary, scratch):
    """Each bus's document through real lumilang: valid JSON, drawn, all of it taken; a planted unknown node shows the check can fail."""
    draw = harness.renderer(CARRIER, "--size", "320x240", "--dpi", "160")
    failed = 0
    for name, bus in BUSES.items():
        text = run(binary, "--document", str(bus)).stdout
        try:
            json.loads(text)
        except json.JSONDecodeError as error:
            print(f"FAIL  {name}: the document is not JSON ({error})")
            failed += 1
            continue
        ok, said = taken(draw, text, Path(scratch) / f"display-{name}")
        print(f"{'ok  ' if ok else 'FAIL'}  {name}: the document draws at 320x240, {said.get('nodes')} nodes, lumilang took all of it")
        failed += not ok
        if name == "spi":
            planted, _ = taken(draw, text.replace('"type":"label"', '"type":"plant"', 1), Path(scratch) / "display-planted")
            print(f"{'FAIL' if planted else 'ok  '}  the check can fail: a planted unknown node is caught")
            failed += planted
    return failed


MIRROR_FIX = ("display_mirror_x", "display_invert", "display_bgr")   # what a glass drawn mirrored, inverted or red/blue swapped needs from here


def nodes_of(node):
    """Every node of a document's tree, depth first."""
    yield node
    for child in node.get("children") or []:
        yield from nodes_of(child)


def mirror_safe(binary):
    """@req WEB-106: on a glass drawn mirrored the touch is not, so a tap lands at the mirror image of what the person aimed at; the way
    to the fix (Settings pulled down from the top edge, its Display row, the flag rows here) must take a tap at either side."""
    settings = json.loads((MAIN / "screens" / "sys_settings.lumi.json").read_text())
    nodes, classes = {node.get("id"): node for node in nodes_of(settings["root"])}, settings["classes"]
    entry, row = nodes["set_tiles"].get("columns"), nodes["set_rows"]
    spans = classes["whole"].get("span") == entry and row.get("width") == classes["row"].get("width") == "fill" and "columns" not in row
    written = (MAIN / "ui_settings.c").read_text()
    way = {name: bool(re.search(call, written)) for name, call in (
        ("Display", r'tile\([^;]*VERB_PAGE "display", true\);'), ("Screen setup and tests", r'row_write\([^;]*VERB_PAGE "screen"'),
        ("Picture and touch options", r'row_write\([^;]*"sys.display"'))}
    ok = spans and all(way.values())
    print(f"{'ok  ' if ok else 'FAIL'}  the entry and the rows to the fix span the page ({way}), so a mirrored tap still opens them")
    failed = int(not ok)
    document = json.loads(run(binary, "--document", str(BUSES["spi"])).stdout)
    widths = {node.get("id"): node.get("width") for node in nodes_of(document["root"]) if node.get("id") in MIRROR_FIX}
    ok = set(widths) == set(MIRROR_FIX) and all(width == "fill" for width in widths.values())
    print(f"{'ok  ' if ok else 'FAIL'}  the mirror, invert and red/blue rows span the screen, so a mirrored tap toggles the one aimed at: {widths}")
    return failed + (not ok)


def taken(draw, text, stem):
    """Whether lumilang drew `text` and took every node and property, and what it said."""
    source = stem.with_suffix(".json")
    source.write_text(text)
    result = draw("--doc", str(source), "--png", str(stem))
    said = report(result.stdout)
    ok = result.returncode == 0 and said.get("ok") is True and not any(said.get(key) for key in UNTAKEN)
    if not ok:
        print((result.stdout + result.stderr)[-600:])
    return ok, said


def report(stdout):
    """The renderer's @@LUMILANG line: what lumilang took of the document, or {} when it said nothing."""
    lines = [line[len("@@LUMILANG "):] for line in stdout.splitlines() if line.startswith("@@LUMILANG ")]
    return json.loads(lines[-1]) if lines else {}


def mutant_red(numbered, original, scratch):
    index, (what, old, new) = numbered
    if original.count(old) != 1:
        return what, "BROKEN MUTATION"
    directory = Path(scratch) / f"mutant{index}"
    directory.mkdir()
    source = directory / "display_options.c"
    source.write_text(original.replace(old, new))
    binary = build(source, directory)
    if not binary:
        return what, "DOES NOT BUILD"
    return what, "red" if run(binary).returncode else "NOT RED"


def main():
    if any(option in ("-h", "--help") for option in sys.argv[1:]):
        print(__doc__)
        return 0
    unknown = set(sys.argv[1:]) - {"--mutants", "--no-render"}
    if unknown:
        print(__doc__)
        return 2
    firmware_headers.write(["panel"])
    with tempfile.TemporaryDirectory() as scratch:
        binary = build(SOURCE, scratch)
        if not binary:
            return 2
        result = run(binary)
        print(result.stdout, end="")
        failed = result.returncode != 0
        failed += mirror_safe(binary)
        if "--no-render" not in sys.argv:
            failed += renders(binary, scratch)
        if "--mutants" in sys.argv:
            original = SOURCE.read_text()
            with ThreadPoolExecutor(max_workers=4) as pool:
                verdicts = list(pool.map(lambda numbered: mutant_red(numbered, original, scratch), enumerate(MUTANTS)))
            for what, verdict in verdicts:
                print(f"{'ok  ' if verdict == 'red' else 'FAIL'}  mutant {what}: {verdict}")
                failed += verdict != "red"
    print("test_display_options: " + ("FAILED" if failed else "ok"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
