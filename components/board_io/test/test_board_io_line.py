#!/usr/bin/env python3
# @req HW-157 @req HW-158
"""board_io's line parser, capability report, line check and id lookup, run on the host.

    python3 components/board_io/test/test_board_io_line.py

board_io_line.c is run over every case of lumilang-tools' vectors/setup_line.json (the file the JS and Python parsers pass)
on the probe image, which carries every driver, its field table generated on demand by `tools/setupfields.py line-fields`
and never committed; the secret-key vectors,
the reason words, board_io_caps_json for the panel's and the probe's switches, board_io_line_check and board_io_id_equal in the three
lookups follow (test_board_io.py holds board_io_tables_json to the source tables). Host tier: nothing here ran on a board.
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent
ROOT = COMPONENT.parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import fingerprint_data  # noqa: E402
import lcdgolden  # noqa: E402

fingerprint_data.ensure()   # the vectors are generated (CI-42)

VECTORS = ROOT / "lumilang-tools/packages/board-fingerprint/vectors"
SOURCES = ["test_board_io_line.c", "test_board_io_never_called.c"] + [
    f"../{name}" for name in ("board_io_panel.c", "board_io_sequences.c", "board_io_select.c", "board_io_init.c", "board_io_revision.c", "board_io_st7701.c",
                              "board_io_power.c", "board_io_out.c", "board_io_part.c", "board_io_wake.c", "board_io_line.c", "board_io_caps.c", "board_io_verdict.c")]


class Failures(list):
    def check(self, ok, what):
        if not ok:
            self.append(what)


def build(directory, firmware, *flags):
    """The test driver with `firmware`'s ("panel" or "probe") Kconfig switches over the host IDF fakes; built once per kind."""
    program = Path(directory) / f"board_io_line_{firmware}{''.join(flag[2:].lower() for flag in flags)}"
    generated = Path(directory) / "generated"
    if program.exists():
        return program
    generated.mkdir(exist_ok=True)
    subprocess.run([sys.executable, str(ROOT / "tools/setupfields.py"), "line-fields", str(generated / "board_io_line_fields.inc")], check=True)
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O1", "-DESP_PLATFORM", f"-I{ROOT / 'probe/test/host/idf'}",
                    f"-I{COMPONENT / 'include'}", f"-I{generated}", *lcdgolden.switch_flags(firmware), *flags, "-o", str(program),
                    *[str(HERE / name) for name in SOURCES]], check=True)
    return program


def ask(program, *words, lines=()):
    done = subprocess.run([str(program), *words], input="".join(f"{line}\n" for line in lines), capture_output=True, text=True, check=True)
    return done.stdout.splitlines()


def pins_record(case):
    return case["in"].get("pins") or "-"


def check_vectors(failures, program):
    """Every case of setup_line.json: accepted or refused, each refusal in order, and the normalised line.

    The vectors are the grammar the three parsers share, so they run on the probe image: a panel image refuses a `part=` chip
    whose driver its switches leave out (DEV-67), which the grammar does not express, and test_board_io.py holds that gating.
    """
    cases = json.loads((VECTORS / "setup_line.json").read_text())["cases"]
    lines = [f"{pins_record(case)}\t{case['in']['line'] if isinstance(case['in']['line'], str) else '!'}" for case in cases]
    answers = ask(program, "line", lines=lines)
    unpinned = ask(program, "line", lines=[f"-\t{line.split(chr(9), 1)[1]}" for line in lines])   # normaliseLine takes no pin record
    failures.check(len(answers) == len(cases), f"{len(answers)} answers for {len(cases)} setup_line.json cases")
    for case, answer, plain in zip(cases, answers, unpinned):
        verdict, errors, _ = answer.split("\t")
        normalised = plain.split("\t")[2]
        parsed = case["out"]["parse"]
        failures.check((verdict == "ok") == parsed["ok"], f"{case['name']}: accepted {verdict == 'ok'}, the vectors say {parsed['ok']}")
        failures.check(errors.split() == parsed["errors"], f"{case['name']}: refusals {errors.split()}, the vectors say {parsed['errors']}")
        failures.check(normalised == (case["out"]["normalised"] or "-"), f"{case['name']}: normalised {normalised!r}, the vectors say {case['out']['normalised']!r}")
    return len(cases)


def check_secret_keys(failures, program):
    """A key the vectors call secret-like is forbidden; one they do not is unknown (or a key of the grammar)."""
    cases = json.loads((VECTORS / "secret_key.json").read_text())["cases"]
    keys = [case for case in cases if re.fullmatch(r"[A-Za-z0-9_.-]+", case["in"])]
    answers = ask(program, "line", lines=[f"-\tid=a {case['in']}=1" for case in keys])
    for case, answer in zip(keys, answers):
        forbidden = f"line.{case['in'][:16]}:forbidden" in answer.split("\t")[1].split()
        failures.check(forbidden == case["out"], f"secret key {case['name']!r} ({case['in']}): forbidden {forbidden}, the vectors say {case['out']}")
    return len(keys)


def check_words(failures, program):
    """The reason words the service speaks are the module's, each with a sentence."""
    rows = [line.split("\t") for line in ask(program, "words")]
    reasons_used = {error.split(":")[1] for case in json.loads((VECTORS / "setup_line.json").read_text())["cases"] for error in case["out"]["parse"]["errors"]}
    failures.check(reasons_used <= {word for word, _ in rows}, f"the vectors use reasons {sorted(reasons_used - {word for word, _ in rows})} the module lacks")
    failures.check(all(text.strip() for _, text in rows) and len({word for word, _ in rows}) == len(rows), "every reason has its own word and a sentence")


def check_caps(failures, directory):
    """HW-157: the report of the panel's and the probe's driver table; the probe image opens the QSPI bus and carries every QSPI row, as the panel does."""
    reports = {}
    for firmware in ("panel", "probe"):
        length, _, text = ask(build(directory, firmware), "caps")[0].partition(" ")
        failures.check(int(length) == len(text), f"{firmware}: caps_json says {length} bytes, wrote {len(text)}")
        reports[firmware] = json.loads(text)
    panel_families = {row["family"] for row in reports["panel"]["display"]}
    probe_families = {row["family"] for row in reports["probe"]["display"]}
    carried = {family.lower() for switch, family, _, _ in lcdgolden.table_rows() if switch in lcdgolden.switches_on("panel")}
    failures.check(panel_families == carried, f"panel caps families {sorted(panel_families ^ carried)} differ from the driver table")
    failures.check("qspi" in reports["panel"]["buses"] and "qspi" in reports["probe"]["buses"], "QSPI is a panel bus and a probe bus")
    every = {family.lower() for _, family, _, _ in lcdgolden.table_rows()}   # @req HW-241 @req HW-251: a row the panel leaves to a board class's flag stays in the probe
    failures.check(probe_families == every, f"the probe lacks {sorted(every - probe_families)}")
    failures.check({row["family"] for row in reports["probe"]["display"] if "qspi" in row["buses"]} == {"axs15231b", "sh8601", "co5300"}, "the probe's QSPI rows are the panel's")
    short = ask(build(directory, "panel"), "caps")[1]
    failures.check(short == "-1", f"a 20-byte buffer gave {short}, not -1")
    return reports


def check_line_check(failures, directory):
    """BUS_ON_CHIP and NO_DRIVER, with the borrowed init allowed (the panel today) and refused (the recommended probe rule)."""
    base = "id=t w=240 h=240 sig=1,2,-1,3,4,5,6"
    ok, no_driver, no_bus = "ok ", "no_driver ctrl", "bus_on_chip bus"
    # (line, panel with the borrow allowed, panel refused, probe allowed, probe refused)
    cases = [
        (f"{base} ctrl=ST7789 bus=spi", ok, ok, ok, ok),
        (f"{base} ctrl=ST7789V3 bus=i80", ok, ok, ok, ok),
        (f"{base} ctrl=GC9107 bus=spi", ok, ok, ok, ok),
        (f"{base} ctrl=ILI9481 bus=spi", ok, no_driver, ok, no_driver),
        (f"{base} bus=spi", ok, no_driver, ok, no_driver),
        (f"{base} ctrl=XYZ9999 bus=spi", no_driver, no_driver, no_driver, no_driver),
        (f"{base} ctrl=ILI9488 bus=spi", no_driver, no_driver, ok, ok),   # HW-283: proven images leave it out
        (f"{base} ctrl=ILI9488 bus=i80", ok, ok, ok, ok),
        (f"{base} ctrl=ST7701 bus=rgb", ok, ok, ok, ok),
        (f"{base} ctrl=ST7701 bus=dsi", no_bus, no_bus, no_bus, no_bus),
        (f"{base} ctrl=SH8601 bus=qspi", ok, ok, ok, ok),
        (f"{base} ctrl=ST7789 bus=qspi", no_driver, no_driver, no_driver, no_driver),
        (f"{base} ctrl=ST7789", "required bus", "required bus", "required bus", "required bus"),
        ("id=t ctrl=ST7789 bus=spi w=oops", "value w", "value w", "value w", "value w"),
    ]
    for firmware, first in (("panel", 1), ("probe", 3)):
        program = build(directory, firmware)
        for borrow, column in (("allowed", first), ("refused", first + 1)):
            answers = ask(program, "check", borrow, lines=[case[0] for case in cases])
            for case, answer in zip(cases, answers):
                failures.check(answer == case[column], f"{firmware}, borrow {borrow}: {case[0]!r} gave {answer!r}, expected {case[column]!r}")
    chip_with_dsi = build(directory, "panel", "-DCONFIG_IDF_TARGET_ESP32P4=1")
    answers = ask(chip_with_dsi, "check", "refused", lines=[f"{base} ctrl=ST7123 bus=dsi", f"{base} ctrl=ST7789 bus=dsi", f"{base} bus=dsi"])
    failures.check(answers == ["ok ", "no_driver ctrl", "no_driver ctrl"], f"on a chip with MIPI-DSI: {answers}")


# The ids a board is written as: the file's, the other separator, the other case.
TAB5 = ["m5stack-tab5", "M5Stack-Tab5", "m5stack_tab5", "M5STACK_TAB5"]
SMART_86 = ["waveshare-esp32-s3-smart-86-box", "Waveshare_ESP32_S3_Smart_86_Box"]


def check_ids(failures, program):
    """HW-158: the three lookups find one row for every spelling, and none for an id that is another board or too long."""
    found = dict(zip(TAB5 + SMART_86, ask(program, "ids", lines=TAB5 + SMART_86)))
    for spellings, row in ((TAB5, "m5stack-tab5\tili9881c,st7123\tdefault"), (SMART_86, "-\t-\town")):
        for spelling in spellings:
            failures.check(found[spelling] == row, f"id {spelling!r} found {found[spelling]!r}, expected {row!r}")
    others = ["m5stack-tab5-mini", "m5stack-tab", "m5stack tab5", "m5stack.tab5", "", "x" * 200, "m5stack-tab5" + "-" * 28, "m5stack-tab5" + "x" * 200,
              "waveshare-esp32-s3-smart-86-box" + "0" * 9]
    for other, answer in zip(others, ask(program, "ids", lines=others)):
        failures.check(answer == "-\t-\tdefault", f"id {other[:50]!r} ({len(other)} characters) found {answer!r}: it names no board")
    return len(TAB5 + SMART_86 + others)


def run(failures):
    with tempfile.TemporaryDirectory() as directory:
        program = build(directory, "panel")
        cases = check_vectors(failures, build(directory, "probe"))
        keys = check_secret_keys(failures, program)
        check_words(failures, program)
        check_caps(failures, directory)
        check_line_check(failures, directory)
        ids = check_ids(failures, program)
    print(f"board_io line: {cases} setup_line.json cases, {keys} secret-key cases, {ids} ids")


def main():
    failures = Failures()
    run(failures)
    for failure in failures:
        print("FAIL:", failure)
    print(f"board_io line: {len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
