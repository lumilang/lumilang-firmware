#!/usr/bin/env python3
"""@req HW-97. Golden esp_lcd call streams for the probe and the panel, and the known differences between them (HW-97).

check              rebuild both sides, compare their streams and the difference table with the committed goldens
write              rewrite the goldens after a deliberate change (read the diff before committing it)
switches FIRMWARE  the -D flags of the board_io driver switches FIRMWARE (probe or panel) leaves on (probe/test/host's Makefile)

The probe side is probe/test/host's backtest (its esp_lcd fake records the calls); the panel side is
components/board_io/test/test_board_io_golden.c. Each links board_io_panel.c's driver table with its own firmware's
switches: components/board_io/Kconfig turns every one on, FIRMWARE/sdkconfig.defaults may turn some off.
The cases are components/board_io/test/golden/cases.tsv. The init command bytes are the fake's stand-in rows
(lcd_trace.c), not the vendor tables. Nothing here has run on glass.
"""
import argparse
import difflib
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BOARD_IO = ROOT / "components/board_io"
GOLDEN = BOARD_IO / "test/golden"
PROBE_HOST = ROOT / "probe/test/host"
PANEL_SOURCE = ROOT / "panel/main/panel_display.c"
TABLE_SOURCE = BOARD_IO / "board_io_panel.c"
TRUTH = "t_display_s3_rail_hypothesis"

# Why a probe stream and a panel stream for one board may differ. A difference of any other kind fails the check.
KNOWN_KINDS = {
    "clock": "probe opens its panel io at 10 MHz; the panel at 40 MHz (spi, qspi) or 20 MHz (i80)",
    "queue": "probe queues 4 transfers; the panel 10",
    "callback": "probe registers the transfer-done callback when it opens the io; the panel registers it after LVGL starts",
    "buffer": "the panel gives the ILI9488 a staging buffer sized from its draw buffer; the probe lets the driver choose",
    "i80-options": "the probe's ladder can set the byte swap, clock edge and D/C polarity of an i80 io; the panel has no field",
    "rgb-timing": "the probe derives an rgb timing from the resolution; the panel takes the board's own figures",
    "order": "after create the probe orients before disp_on and sets the gap after it; the panel sets gap, invert, disp_on",
    "probe-only": "the probe orients (swap, mirror), draws its test picture and tears the panel down; the panel does neither here",
    "panel-only": "calls only the panel makes: an ST7735's restated invert and mirror (its init resets MADCTL), the RGB vsync restart",
    "driver": "the panel falls through to the ILI9341 init for a name with no driver of its own; the probe builds none (BOARD_IO_REJECT_NO_DRIVER)",
    "refused": "one side builds a driver the other refuses or does not have",
}
FIELD_KIND = {
    "pclk_hz": "clock", "queue": "queue", "done": "callback", "buffer": "buffer",
    "driver": "driver", "swap_bytes": "i80-options", "pclk_neg": "i80-options", "dc_cmd_level": "i80-options", "dc_data_level": "i80-options",
}
RGB_VERBS = ("rgb_panel", "rgb_pins")
CONSTRUCTION_VERBS = ("spi_bus", "io_spi", "i80_bus", "io_i80", "panel_new") + RGB_VERBS
# Lines of panel_display.c the test restates; if one is edited the restatement is reviewed with it.
ANCHORS = [
    "#define I80_PCLK_HZ (20 * 1000 * 1000)",
    "board_io_i80_io_t iocfg = {.cs = c->sig[3], .pclk_hz = I80_PCLK_HZ, .queue_depth = 10};",
    "board_io_qspi_io_t quad_io = {.cs = c->sig[5], .pclk_hz = 40 * 1000 * 1000,",
    ".spi_mode = board_io_qspi_mode(s_kind), .queue_depth = 10};",
    ".pclk_hz = (controller_is_epd(c) ? 10 : 40) * 1000 * 1000,",
    ".queue_depth = 10,",
    ".reset_gpio = c->sig[c->bus == PANEL_BUS_SPI ? 5 : c->bus == PANEL_BUS_QSPI ? 6 : 4],",
    ".quad = c->bus == PANEL_BUS_QSPI,",
    ".bgr = c->bgr,",
    "bool restate = !s_is_epd && s_kind == BOARD_IO_PANEL_ST7735;",
]
ORDERED = [  # each chain in file order: window_and_invert, then start_lcd
    ["ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, c->gap_x, c->gap_y));",
     "ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_panel, c->invert));",
     "ESP_ERROR_CHECK(esp_lcd_panel_mirror(s_panel, false, false));"],
    ["ESP_ERROR_CHECK(open_bus(c, &io));", "start_panel_driver(c, io, span);",
     "ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));", "ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));",
     "window_and_invert(c);", "ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));"],
]


def run(command, **options):
    done = subprocess.run(command, capture_output=True, text=True, **options)
    if done.returncode:
        sys.exit(f"{' '.join(map(str, command))}\n{done.stdout}{done.stderr}")
    return done.stdout


def read_cases():
    cases = []
    for line in (GOLDEN / "cases.tsv").read_text().splitlines():
        if line and not line.startswith("#"):
            columns = line.split("\t")
            cases.append(dict(zip(["id", "controller", "bus", "width", "height", "sig", "data", "flags", "source"], columns)))
    return cases


def check_anchors(source):
    missing = [anchor for anchor in ANCHORS if anchor not in source]
    for chain in ORDERED:
        position = -1
        for anchor in chain:
            found = source.find(anchor)
            if found < 0:
                missing.append(anchor)
            elif found < position:
                missing.append(f"{anchor}   (out of order)")
            else:
                position = found
    if missing:
        sys.exit("panel_display.c no longer reads as test_board_io_golden.c restates it; update both:\n  " + "\n  ".join(missing))


def kconfig_switches():
    """{switch: the switches it depends on} for each option of board_io's Kconfig."""
    switches, current = {}, None
    for line in (BOARD_IO / "Kconfig").read_text().splitlines():
        words = line.split()
        if words[:1] == ["config"]:
            current = words[1]
            switches[current] = []
        elif words[:2] == ["depends", "on"] and current:
            switches[current].append(words[2])
    return switches


def switches_on(firmware):
    """The switches FIRMWARE/sdkconfig.defaults leaves on (Kconfig defaults every one to y)."""
    defaults = (ROOT / firmware / "sdkconfig.defaults").read_text()
    off = {match.group(1) or match.group(2) for match in
           re.finditer(r"^# CONFIG_(BOARD_IO_\w+) is not set$|^CONFIG_(BOARD_IO_\w+)=n$", defaults, re.M)}
    return [switch for switch, needs in kconfig_switches().items() if switch not in off and not off & set(needs)]


def table_rows():
    """(switch, family, buses, driver) for each row of board_io_panel.c's driver table."""
    table = TABLE_SOURCE.read_text().split("DRIVERS[] = {", 1)[1].split("};", 1)[0]
    rows = re.findall(r"#if CONFIG_(\w+)\n\s+\{BOARD_IO_PANEL_(\w+), ([^,]+), create_(\w+)\},\n#endif", table)
    if not rows:
        sys.exit("board_io_panel.c: the DRIVERS table is not where tools/lcdgolden.py looks")
    return rows


def switch_flags(firmware):
    return [f"-DCONFIG_{switch}=1" for switch in switches_on(firmware)]


def panel_stream(cases):
    check_anchors(PANEL_SOURCE.read_text())
    with tempfile.TemporaryDirectory() as scratch:
        binary = Path(scratch) / "golden"
        sources = [BOARD_IO / "test/test_board_io_golden.c", BOARD_IO / "test/lcd_trace.c"] + [
            BOARD_IO / name for name in ("board_io_panel.c", "board_io_bus.c", "board_io_select.c", "board_io_rgb.c", "board_io_st7701.c")]
        run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O1", "-DESP_PLATFORM", f"-I{PROBE_HOST}/idf", f"-I{BOARD_IO}/include",
             f"-I{BOARD_IO}/test", "-o", str(binary)] + switch_flags("panel") + [str(path) for path in sources])
        stream = run([str(binary), str(GOLDEN / "cases.tsv")])
    carried = {driver for switch, _, _, driver in table_rows() if switch in switches_on("panel")}
    uncovered = carried - set(re.findall(r"panel_new driver=(\w+)", stream))
    if uncovered:
        sys.exit(f"driver table rows the panel carries with no case in cases.tsv: {', '.join(sorted(uncovered))}")
    return stream


def probe_commands(case):
    words = f"id={case['id']} ctrl={case['controller']} bus={case['bus']} w={case['width']} h={case['height']}"
    flags = case["flags"].split(",")
    for flag in ("bgr", "invert", "swap_bytes"):
        words += f" {flag}=1" if flag in flags else ""
    for flag in flags:
        if flag.startswith("gap="):
            words += " gap=" + flag[4:].replace(":", ",")
    if case["data"] != "-":
        words += f" dw={len(case['data'].split(','))}"
    commands = [f"lamp map {words}", f"lamp map sig={case['sig']}"]
    if case["data"] != "-":
        commands.append(f"lamp map data={case['data']}")
    return commands + ["draw corner hold=1000" if "epaper" in flags else "lamp white=1 hold=1000"]   # an e-paper has no lamp (HW-98)


def probe_stream(cases):
    run(["make", "-s", "-C", str(PROBE_HOST), "build/backtest"])
    backtest = str(PROBE_HOST / "build/backtest")
    stream = ""
    for case in cases:
        commands = probe_commands(case)
        trace = run([backtest, "lcdtrace", TRUTH] + commands)
        if not trace:  # a refusal must be the one the case expects, or an empty stream hides a mistyped map line
            needle = "lamp map refused bus" if case["bus"] == "qspi" else '"using":"none"'
            seen = subprocess.run([backtest, "console", TRUTH, needle] + commands, capture_output=True, text=True)
            if seen.returncode:
                sys.exit(f"{case['id']}: the probe drew nothing and did not say {needle}\n{seen.stdout}")
            trace = "(no esp_lcd call: the probe refuses this map)\n"
        stream += f"== {case['id']} {case['bus']}\n{trace}"
    return stream


def parse(stream):
    blocks, name = {}, None
    for line in stream.splitlines():
        if line.startswith("== "):
            name = line[3:].split()[0]
            blocks[name] = []
        else:
            blocks[name].append(line)
    return blocks


def fields(line):
    verb, _, rest = line.partition(" ")
    return verb, dict(pair.split("=", 1) for pair in rest.split() if "=" in pair)


def calls_after_construction(lines):
    for index, line in enumerate(lines):
        if line.startswith(("panel_new", "rgb_pins")):
            return lines[index + 1:]
    return []


def construction(lines):
    built = {}
    for line in lines:
        verb, values = fields(line)
        if verb in CONSTRUCTION_VERBS:
            built[verb] = values
    return built


def refusal_text(lines, refused):
    return lines[0] if refused else "builds " + next(line for line in lines if line.startswith("panel_new"))


def figure_differences(probe_lines, panel_lines):
    probe_built, panel_built = construction(probe_lines), construction(panel_lines)
    rows = []
    for verb in CONSTRUCTION_VERBS:
        for key in sorted(set(probe_built.get(verb, {})) | set(panel_built.get(verb, {}))):
            probe_value, panel_value = probe_built.get(verb, {}).get(key), panel_built.get(verb, {}).get(key)
            if probe_value != panel_value:
                kind = "rgb-timing" if verb in RGB_VERBS else FIELD_KIND.get(key, f"unexplained:{verb}.{key}")
                rows.append((kind, f"{verb}.{key} probe={probe_value} panel={panel_value}"))
    return rows


def call_names(lines):
    """Each call by its verb, a tx_param by its whole line: the bytes are part of the call."""
    return [line if line.startswith("tx_param") else line.split()[0] for line in calls_after_construction(lines)]


def call_differences(probe_lines, panel_lines):
    probe_calls, panel_calls = call_names(probe_lines), call_names(panel_lines)
    rows = []
    for kind, calls, other in (("probe-only", probe_calls, panel_calls), ("panel-only", panel_calls, probe_calls)):
        extra = [call for call in calls if call not in other]
        if extra:
            rows.append((kind, " ".join(dict.fromkeys(extra))))
    shared_probe = [call for call in probe_calls if call in panel_calls]
    shared_panel = [call for call in panel_calls if call in probe_calls]
    if shared_probe != shared_panel:
        rows.append(("order", f"probe: {' '.join(shared_probe)} | panel: {' '.join(shared_panel)}"))
    return rows


def differences(probe_lines, panel_lines):
    probe_refused, panel_refused = probe_lines[0].startswith("("), panel_lines[0].startswith("refused")
    if probe_refused or panel_refused:
        return [("refused", f"probe: {refusal_text(probe_lines, probe_refused)} | panel: {refusal_text(panel_lines, panel_refused)}")]
    return figure_differences(probe_lines, panel_lines) + call_differences(probe_lines, panel_lines)


def difference_table(probe, panel):
    lines = ["# Expected differences between the probe's and the panel's streams for one board (tools/lcdgolden.py)."]
    lines += [f"# {kind}: {reason}" for kind, reason in KNOWN_KINDS.items()]
    for name in panel:
        for kind, detail in differences(probe[name], panel[name]):
            if kind not in KNOWN_KINDS:
                sys.exit(f"{name}: a difference of no known kind: {detail}\nexplain it in KNOWN_KINDS or remove it")
            lines.append(f"{name}\t{kind}\t{detail}")
    return "\n".join(lines) + "\n"


def compare(path, fresh, write):
    if write:
        path.write_text(fresh)
        return True
    committed = path.read_text() if path.exists() else ""
    if committed == fresh:
        return True
    sys.stdout.writelines(difflib.unified_diff(committed.splitlines(True), fresh.splitlines(True), str(path), "now"))
    return False


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("action", choices=["check", "write", "switches"])
    parser.add_argument("firmware", nargs="?", choices=["probe", "panel"], help="for switches")
    arguments = parser.parse_args()
    action = arguments.action
    if action == "switches":
        if not arguments.firmware:
            parser.error("switches needs FIRMWARE: probe or panel")
        print(" ".join(switch_flags(arguments.firmware)))
        return
    cases = read_cases()
    probe, panel = probe_stream(cases), panel_stream(cases)
    table = difference_table(parse(probe), parse(panel))
    GOLDEN.mkdir(exist_ok=True)
    results = [compare(GOLDEN / name, fresh, action == "write")
               for name, fresh in (("probe.trace", probe), ("panel.trace", panel), ("differences.txt", table))]
    if not all(results):
        sys.exit("the streams moved: make this change deliberately with `tools/lcdgolden.py write`, and read the diff")
    print(f"lcdgolden {action}: {len(cases)} boards, {len(table.splitlines()) - len(KNOWN_KINDS) - 1} known differences")


if __name__ == "__main__":
    main()
