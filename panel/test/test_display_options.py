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

@req UI-119
"""
import json
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "plugin" / "host"), str(ROOT / "lumilang")]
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
    ("polarity without a backlight pin", "return config->sig[panel_backlight_slot(config->bus)] >= 0;", "return true;"),
    ("the clock below 8 MHz", "#define CLOCK_FLOOR_HZ 8000000", "#define CLOCK_FLOOR_HZ 6000000"),
    ("the ceiling is the stored clock, as it shipped", "top = board_clock_of(screen->stored.id, stored),", "top = board_clock_of(screen->stored.id, stored) * 0 + stored,"),
    ("a board with no clock of its own is given a ceiling", "board_clock_of(screen->stored.id, stored)", "board_clock_of(screen->stored.id, stored + CLOCK_STEP_HZ)"),
    ("a stored clock above the board's lifts the ceiling", "top = board_clock_of(screen->stored.id, stored),",
     "top = stored > board_clock_of(screen->stored.id, stored) ? stored : board_clock_of(screen->stored.id, stored),"),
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


def build(source, directory):
    """The test binary around `source`, or None with the compiler's words."""
    binary = Path(directory) / "test_display_options"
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
