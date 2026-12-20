#!/usr/bin/env python3
"""@req HW-152. What the panel can drive and the probe cannot, read from both firmwares' sources, and the gaps nobody owns.

    python3 tools/probeparity.py check               fail on a gap with no entry in components/board_io/probe_gaps.yml, on an entry the
                                                     probe has since closed, on a bus the probe and the ranker disagree about, and on a
                                                     second copy in probe/main of what board_io owns (COPIES)
    python3 tools/probeparity.py matrix [DIRECTORY]  write matrix.csv (one row per bus, driver and path on each built chip) and boards.csv
                                                     (one row per corpus board) there, default the current directory
    python3 tools/probeparity.py gaps                the gaps with the boards the panel supports that each one holds back
    python3 tools/probeparity.py issues              fail when a gap's issue is not open (needs gh)

Three columns per row: the panel carries it (its sources and the manifest), the probe carries it (its sources, Kconfig and the compiled
pl_bus_probe_draws) and the setup service believes the probe draws on the bus (rank.js probeDraws given the hello the probe sends, HW-153; the pinned lumilang-tools). A row where they
differ is a gap, unless it is a policy the two firmwares keep apart on purpose. Reading code only: nothing here ran on glass. Needs cc, node, PyYAML.
"""
import argparse
import csv
import json
import re
import subprocess
import sys
import tempfile
import textwrap
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
import experimental_boards  # noqa: E402
import firmware_headers  # noqa: E402
import hwsupport  # noqa: E402
import test_board_io  # noqa: E402  (hwsupport puts its directory on the path)

GAPS = ROOT / "components/board_io/probe_gaps.yml"
RANKER = ROOT / "lumilang-tools/packages/board-fingerprint/rank.js"
BUSES = ("spi", "i80", "qspi", "rgb", "dsi")
# The call that opens each display bus; a firmware drives a bus when its sources make the call.
BUS_OPENS = {"spi": r"board_io_spi_bus_open", "i80": r"board_io_i80_bus_open", "qspi": r"board_io_qspi_bus_open",
             "rgb": r"board_io_rgb_open|esp_lcd_new_rgb_panel", "dsi": r"board_io_dsi_open"}
# A path a panel's lines take that is not a bus: the call that takes it, in the sources of each firmware.
PATHS = {
    "expander-lines": (r"board_io_expander_lines_start", "reset, backlight and power of the panel switched through an IO expander (HW-67)"),
    "init-over-expander": (r"init_port", "an ST7701's 3-wire init clocked out on expander pins (HW-89)"),
    "revision-probe": (r"board_io_revision_pick", "the panel revision told apart on the touch bus before the controller is chosen (HW-90)"),
    "fallthrough-init": (r"BOARD_IO_LCD_FALLTHROUGH", "a controller with no driver driven with the ILI9341 init (HW-65)"),
    "touch-chain": (r"board_io_touch_open_any", "a touch controller found by board_io's chain of families, not one family named (G-07)"),
    "xpt2046-fit": (r"xpt2046_fit_shown", "an XPT2046's taps fitted by the panel's least squares, not the probe's corner pairs (G-07)"),
}
# What board_io owns that probe/main must not declare a second time: {what: (files, text a copy shows)}; the files are probe/main names or "*".
COPIES = {
    "the XPT2046 fit record (xpt_cal_t)": ("*", r"\bint\s+x0\s*,\s*x1\s*,\s*y0\s*,\s*y1\b"),
    "the XPT2046 minimum span (XPT_MIN_SPAN)": ("*", r"#\s*define\s+\w*MIN_SPAN\s+400\b"),
    "the XPT2046 raw-to-native step (xpt_axis)": ("*", r"\*\s*\(\s*\w+\s*-\s*1\s*\)\s*/\s*\(\s*\w+\s*-\s*\w+\s*\)"),
    "a register layout row (board_io_expander_layout_t)": (("expander.c", "i2cscan.c"), r'\{\s*"(?:PCA9554|TCA9555|AW9523|CH422G|PI4IOE5V6408)"\s*,\s*\d'),
    "the CH422G's addresses (board_io_ch422g_address)": (("expander.c", "i2cscan.c"), r"\b0x(?:23|24|26)\b"),
    "the AW9523's id register (board_io_expander_map_of)": (("i2cscan.c",), r"\b0x10\b"),
    "a chip name board_io_expander_layout_t holds": (("expander.c", "i2cscan.c"), r'"(?:PCA9554|TCA9555|AW9523|PI4IOE5V6408)"'),
}
EXPANDER_ROLES = experimental_boards.EXPANDER_ROLES
GUESS = {"spi": "st7789", "i80": "ili9488"}   # probe/main/display.c choose_driver
CHIPS = ("ESP32", "ESP32-S3", "ESP32-C3", "ESP32-P4")
CHIP_ENUM = {"ESP32": "PL_CHIP_ESP32", "ESP32-S3": "PL_CHIP_S3", "ESP32-C3": "PL_CHIP_C3", "ESP32-P4": "PL_CHIP_P4"}
BUS_ENUM = {"spi": "PL_BUS_SPI", "i80": "PL_BUS_I80", "qspi": "PL_BUS_QSPI", "rgb": "PL_BUS_RGB", "dsi": "PL_BUS_DSI"}
# A bus on a chip needs its peripheral; spi and qspi (SPI2) every built chip has (soc_caps.h, hwsupport.lcd_bus_chips()).
PERIPHERAL = hwsupport.lcd_bus_chips()
NO_FINDING = ""
FINDINGS = ("gap", "service-yes-probe-no", "stale-table", "probe-only", "policy")


def read_sources(root=ROOT):
    """{firmware: text} of the display sources whose calls say what each firmware drives."""
    probe = "\n".join(path.read_text() for path in sorted((root / "probe/main").glob("*.c")))
    panel = "\n".join([(root / "panel/main" / name).read_text() for name in ("panel_display.c", "panel_xpt2046.c")]
                      + [(root / "components/board_io/board_io_screen.c").read_text()])
    return {"panel": panel, "probe": probe}


def probe_text(root=ROOT):
    """{name: text} of probe/main's C sources and headers, which copies() reads."""
    return {path.name: path.read_text() for path in sorted((root / "probe/main").glob("*.[ch]"))}


def copies(texts):
    """A problem line for each thing board_io owns that a probe/main file declares again."""
    found = []
    for what, (files, pattern) in COPIES.items():
        if any(re.search(pattern, text) for name, text in texts.items() if files == "*" or name in files):
            found.append(f"probe/main declares {what} again: it is board_io's")
    return found


def carried_buses(source):
    return {bus for bus, call in BUS_OPENS.items() if re.search(call, source)}


def carried_paths(source):
    return {path for path, (call, _) in PATHS.items() if re.search(call, source)}


def probe_gate():
    """{(chip, bus): bool} from pl_bus_probe_draws compiled out of probe/main/logic.c; a bus the probe's enum lacks is False."""
    cases = "".join(f'printf("%s %s %d\\n", "{chip}", "{bus}", pl_bus_probe_draws({BUS_ENUM[bus]}, {CHIP_ENUM[chip]}));'
                    for chip in CHIPS for bus in BUS_ENUM)
    program = f'#include <stdio.h>\n#include "logic.h"\nint main(void) {{ {cases} return 0; }}\n'
    firmware_headers.write(["probe"])
    with tempfile.TemporaryDirectory() as directory:
        Path(directory, "gate.c").write_text(program)
        subprocess.run(["cc", f"-I{ROOT / 'probe/main'}", f"-I{ROOT / 'probe/components/board_fp/include'}", f"-I{ROOT / 'components/board_io/include'}", "-o", f"{directory}/gate", f"{directory}/gate.c",
                        str(ROOT / "probe/main/logic.c"), str(ROOT / "probe/components/board_fp/bfp_core.c"), "-lm"], check=True)
        answer = subprocess.run([f"{directory}/gate"], capture_output=True, text=True, check=True).stdout.split("\n")
    gate = {(chip, bus): False for chip in CHIPS for bus in BUSES}
    for line in filter(None, answer):
        chip, bus, value = line.split()
        gate[(chip, bus)] = value == "1"
    return gate


def run_ranker(script, argument=""):
    """Stdout of a small ES module run against the pinned ranker. A missing node or ranker is a failure, not a skip."""
    if not RANKER.exists():
        sys.exit(f"probeparity: {RANKER} is missing: the lumilang-tools submodule is not checked out")
    with tempfile.TemporaryDirectory() as directory:
        Path(directory, "ask.mjs").write_text(f'import {{ probeDraws, drawsReported }} from "{RANKER}";\n{script}')
        return subprocess.run(["node", f"{directory}/ask.mjs", argument], capture_output=True, text=True, check=True).stdout


def service_belief(gate):
    """{(chip, bus): bool} from the ranker's probeDraws, given the hello each chip's probe would send (HW-153): the service believes what the probe reports."""
    reports = {chip: [bus for bus in BUS_ENUM if gate[(chip, bus)]] for chip in CHIPS}
    out = run_ranker('const reports = JSON.parse(process.argv[2]);\n'
                     'for (const chip of %s) for (const bus of %s) console.log(chip, bus, probeDraws(bus, chip, drawsReported([{ t: "hello", draws: reports[chip] }], chip)));' % (json.dumps(CHIPS), json.dumps(BUSES)),
                     json.dumps(reports))
    return {(chip, bus): value == "true" for chip, bus, value in (line.split() for line in out.splitlines())}


# ---------------------------------------------------------------------------------------------- the rows


def row(kind, bus, item, chip, panel, probe, service, note=""):
    return {"kind": kind, "bus": bus, "item": item, "chip": chip, "panel": panel, "probe": probe, "service": service, "note": note}


def finding_of(entry):
    """The disagreement a row shows, or NO_FINDING. A path nobody tests (service None) is judged on the bus beside it."""
    panel, probe, service = entry["panel"], entry["probe"], entry["service"]
    if entry["item"] in ("fallthrough-init",):
        return "policy" if panel != probe else NO_FINDING
    if panel and not probe:
        return "service-yes-probe-no" if service else "gap"
    if probe and not service:
        return "stale-table"
    if probe and not panel:
        return "probe-only"
    return NO_FINDING


def bus_driver_rows(chip, manifest, panel_buses, probe_buses, gate, belief):
    """The bus and driver rows of one chip."""
    rows = []
    for bus in BUSES:
        exists = chip in PERIPHERAL.get(bus, CHIPS)
        code_only = bus in probe_buses and exists and not gate[(chip, bus)]
        rows.append(row("bus", bus, "open", chip, bus in panel_buses and exists, bus in probe_buses and exists and gate[(chip, bus)], belief[(chip, bus)],
                        "the probe's code opens this bus but pl_bus_probe_draws is false on this chip" if code_only else ""))
    for entry in manifest["display"]["rows"]:
        for bus in entry["buses"]:
            if chip in PERIPHERAL.get(bus, CHIPS):
                rows.append(row("driver", bus, entry["family"] + ("+epd" if entry["epd"] else ""), chip, "panel" in entry["firmwares"] and bus in panel_buses,
                                "probe" in entry["firmwares"] and bus in probe_buses and gate[(chip, bus)], belief[(chip, bus)]))
    return rows


def controller_rows(manifest, panel_buses, probe_buses, gate, belief):
    """The RGB and DSI controller rows."""
    rows = []
    for chip in ("ESP32-S3", "ESP32-P4"):
        for prefix, init in manifest["display"]["rgb_controllers"]:
            rows.append(row("controller", "rgb", prefix.lower(), chip, "rgb" in panel_buses, "rgb" in probe_buses and gate[(chip, "rgb")],
                            belief[(chip, "rgb")], f"init: {init}"))
    for family in manifest["display"]["dsi_families"]:
        rows.append(row("controller", "dsi", family, "ESP32-P4", "dsi" in panel_buses, "dsi" in probe_buses and gate[("ESP32-P4", "dsi")],
                        belief[("ESP32-P4", "dsi")]))
    return rows


def matrix_rows(manifest, sources, gate, belief):
    """Every bus, driver and path on each built chip: [row]."""
    panel_buses, probe_buses = carried_buses(sources["panel"]), carried_buses(sources["probe"])
    panel_paths, probe_paths = carried_paths(sources["panel"]), carried_paths(sources["probe"])
    rows = []
    for chip in CHIPS:
        rows += bus_driver_rows(chip, manifest, panel_buses, probe_buses, gate, belief)
    rows += controller_rows(manifest, panel_buses, probe_buses, gate, belief)
    for path, (_, what) in PATHS.items():
        home = "rgb" if path == "init-over-expander" else "dsi" if path == "revision-probe" else "spi"
        for chip in CHIPS:
            # No P4 row for the expander paths: SPI and RGB are not drawn there (G-05) and its DSI boards are the dsi rows.
            if chip in PERIPHERAL.get(home, CHIPS) and not (chip == "ESP32-P4" and path in ("expander-lines", "init-over-expander")):
                rows.append(row("path", "any", path, chip, path in panel_paths, path in probe_paths, belief[(chip, home)], what))
    for entry in rows:
        entry["finding"] = finding_of(entry)
    return rows


def key_of(entry):
    return f"{entry['kind']}:{entry['bus']}:{entry['item']}"


# ---------------------------------------------------------------------------------------------- the gaps file


def load_gaps(text=None):
    document = yaml.safe_load(text if text is not None else GAPS.read_text())
    return document["gaps"]


def covers(gap, key):
    return any(key == each or (each.endswith("*") and key.startswith(each[:-1])) for each in gap["keys"])


def judge(rows, gaps):
    """[problem]: a row finding no gap covers, a gap covering no finding, a gap without an issue (policy needs a reason instead)."""
    problems = []
    found = {key_of(entry): entry for entry in rows if entry["finding"]}
    for key, entry in sorted(found.items()):
        if not any(covers(gap, key) for gap in gaps):
            problems.append(f"{key} on {entry['chip']} is a {entry['finding']} and no gap in probe_gaps.yml names it")
    for gap in gaps:
        if not any(covers(gap, key) for key in found):
            problems.append(f"gap {gap['id']} names {gap['keys']}, which no row disagrees about any more: remove it")
        if gap.get("policy"):
            if not gap.get("why"):
                problems.append(f"gap {gap['id']} is a policy and says no why")
        elif not re.fullmatch(r"display-fleet#\d+", str(gap.get("issue", ""))):
            problems.append(f"gap {gap['id']} has no LumiLang issue")
    return problems


def check_belief(gate, belief, gaps=()):
    """Where the probe's bus gate and the ranker's probeDraws differ, unless a gap names the bus: the service moves with the probe release (HW-153)."""
    return [f"the probe's pl_bus_probe_draws says {gate[(chip, bus)]} for {bus} on {chip}, the ranker's probeDraws {belief[(chip, bus)]}"
            for chip in CHIPS for bus in BUS_ENUM if gate[(chip, bus)] != belief[(chip, bus)] and not any(covers(gap, f"bus:{bus}:open") for gap in gaps)]


# ---------------------------------------------------------------------------------------------- the boards


def expander_roles(board, entry):
    """The roles a board file or reference entry routes through an IO expander: backlight, lcd_reset, lcd_power, touch_reset, lcd_init_*."""
    if board is not None:
        return {role for role in (board.get("io_expander") or {}) if role in EXPANDER_ROLES.values()}
    roles = set()
    for each in (entry or {}).get("expanders") or []:
        roles |= {EXPANDER_ROLES[role] for role in (each.get("roles") or {}) if role in EXPANDER_ROLES}
    return roles


def needs_of(ident, board, entry, revision_boards):
    """The paths beyond a bus that a board's panel takes: expander-lines, init-over-expander, revision-probe."""
    roles = expander_roles(board, entry)
    tags = []
    if roles & {"backlight", "lcd_reset", "lcd_power"}:
        tags.append("expander-lines")
    if roles & {"lcd_init_cs", "lcd_init_sck", "lcd_init_sda"}:
        tags.append("init-over-expander")
    if ident in revision_boards:
        tags.append("revision-probe")
    return tags


def probe_verdict(chip, bus, name, entry, gate):
    """(draws, why not) for a board's bus and controller on the probe; entry is the driver row for its family."""
    if chip not in CHIPS:
        return False, f"no probe image is built for {chip}"
    if bus in ("spi", "i80", "qspi"):   # a map naming no controller has no entry, so no row: the probe sends no guessed init
        probe = bool(entry and "probe" in entry["firmwares"] and bus in entry["buses"] and gate[(chip, bus)])
        return probe, "" if probe else ("the probe's gate is false on this chip" if not gate[(chip, bus)] else "the probe has no driver row for this controller on this bus")
    if bus == "rgb":
        return gate[(chip, "rgb")] and "GC9503" not in name.upper(), ""
    if bus == "dsi":   # board_io_dsi_open, as the panel opens it (HW-154); only a P4 has the peripheral
        return gate[(chip, "dsi")], "" if gate[(chip, "dsi")] else "the probe's gate is false on this chip"
    return False, f"the probe opens no {bus} bus"


def board_rows(manifest, results, gate, belief):
    """One row per corpus board: what its bus and controller need, and whether the probe, the panel and the service agree."""
    revision_boards = set(re.findall(r'\{"([\w-]+)", \d+, ', (ROOT / "components/board_io/board_io_revision.c").read_text()))
    loaded = {ident: (board, entry) for ident, board, entry in hwsupport.load_boards()}
    with tempfile.TemporaryDirectory() as directory:
        program = test_board_io.build(directory)
        families = {entry["family"]: entry for entry in manifest["display"]["rows"]}
        out = []
        for ident, result in sorted(results.items()):
            bus, chip, name = result["bus"], result["chip"], result["controller"]
            panel = result["verdict"] == "supported"
            family = test_board_io.classify(program, [name])[name][0] if name else "unknown"
            tags = needs_of(ident, *loaded[ident], revision_boards)
            probe, why = probe_verdict(chip, bus, name, families.get(family if name else GUESS.get(bus)), gate)
            blocked_by = [] if probe or bus not in BUSES or chip not in CHIPS or "driver row" in why else [f"bus:{bus}:open"]
            if probe and "init-over-expander" in tags:
                probe, why = False, "the probe switches no expander line of a panel: " + ", ".join(tags)
                blocked_by = [f"path:any:{tag}" for tag in tags if tag != "revision-probe"]
            out.append({"board": ident, "chip": chip, "bus": bus, "controller": name, "family": family, "panel_verdict": result["verdict"],
                        "panel": panel, "probe": probe, "service": belief.get((chip, bus), False), "needs": " ".join(tags), "blocked_by": " ".join(blocked_by), "why": why})
    return out


def count_boards(rows, boards):
    """boards and supported on each matrix row: the corpus boards that row's bus, chip and controller family hold."""
    for entry in rows:
        if entry["kind"] == "path":
            held = [board for board in boards if entry["item"] in board["needs"].split()]
        else:
            held = [board for board in boards if board["chip"] == entry["chip"] and board["bus"] == entry["bus"]
                    and (entry["kind"] == "bus" or entry["item"].removesuffix("+epd") == (board["family"] if entry["kind"] == "driver" or entry["bus"] == "dsi"
                                                                                          else board["controller"][:len(entry["item"])].lower()))]
        entry["boards"] = len(held)
        entry["supported"] = sum(board["panel"] for board in held)


# ---------------------------------------------------------------------------------------------- output


def write_csv(path, rows, fields):
    with open(path, "w", newline="") as handle:
        writer = csv.DictWriter(handle, fieldnames=fields, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(rows)


def gather(root=ROOT):
    sources = read_sources(root)
    gate = probe_gate()
    belief = service_belief(gate)
    with tempfile.TemporaryDirectory() as directory:
        manifest, results = hwsupport.build(directory)
    return sources, gate, belief, manifest, results


def command_check():
    sources, gate, belief, manifest, _ = gather()
    gaps = load_gaps()
    problems = check_belief(gate, belief, gaps) + judge(matrix_rows(manifest, sources, gate, belief), gaps) + copies(probe_text())
    for problem in problems:
        print("probeparity:", problem)
    if problems:
        return 1
    print("probeparity ok")
    return 0


def command_matrix(directory):
    sources, gate, belief, manifest, results = gather()
    rows = matrix_rows(manifest, sources, gate, belief)
    boards = board_rows(manifest, results, gate, belief)
    count_boards(rows, boards)
    Path(directory).mkdir(parents=True, exist_ok=True)
    write_csv(Path(directory, "matrix.csv"), rows, ["kind", "bus", "item", "chip", "panel", "probe", "service", "finding", "boards", "supported", "note"])
    write_csv(Path(directory, "boards.csv"), boards, ["board", "chip", "bus", "controller", "family", "panel_verdict", "panel", "probe", "service", "needs", "blocked_by", "why"])
    print(f"{len(rows)} rows, {len(boards)} boards -> {directory}")
    return 0


def command_gaps():
    sources, gate, belief, manifest, results = gather()
    rows, gaps = matrix_rows(manifest, sources, gate, belief), load_gaps()
    boards = board_rows(manifest, results, gate, belief)
    count_boards(rows, boards)
    for gap in gaps:
        held = [entry["board"] for entry in boards if entry["panel"] and not entry["probe"] and any(covers(gap, key) for key in entry["blocked_by"].split())]
        keys = sorted({f"{key_of(entry)}@{entry['chip']}" for entry in rows if entry["finding"] and covers(gap, key_of(entry))})
        print(f"{gap['id']} {gap.get('issue') or 'policy'}: {len(keys)} rows, {len(held)} supported boards held back")
    return 0


def command_issues():
    problems = []
    for gap in load_gaps():
        if gap.get("issue"):
            number = gap["issue"].split("#")[1]
            looked = subprocess.run(["gh", "issue", "view", number, "--repo", "OWNER/lumilang", "--json", "state", "--jq", ".state"],
                                    capture_output=True, text=True)
            state = looked.stdout.strip() if looked.returncode == 0 else ""
            if state != "OPEN":
                problems.append(f"gap {gap['id']}: {gap['issue']} is {state or 'unreadable'}, not open")
    for problem in problems:
        print("probeparity:", problem)
    return 1 if problems else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter, epilog=textwrap.dedent(__doc__))
    parser.add_argument("command", choices=["check", "matrix", "gaps", "issues"])
    parser.add_argument("directory", nargs="?", default=".")
    arguments = parser.parse_args()
    sys.exit({"check": command_check, "matrix": lambda: command_matrix(arguments.directory), "gaps": command_gaps, "issues": command_issues}[arguments.command]())


if __name__ == "__main__":
    main()
