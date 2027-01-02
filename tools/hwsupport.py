#!/usr/bin/env python3
"""@req HW-150 @req HW-151 @req HW-155 @req HW-160 @req HW-173. What the firmware drives, read from the code, and which boards that makes supported (DEC-178).

    python3 tools/hwsupport.py generate [PATH]  write the manifest (default: the git-ignored boards/hardware-support.json)
    python3 tools/hwsupport.py diff OLD.json    boards whose verdict differs between an earlier generated file and the code
    python3 tools/hwsupport.py report    [--audit-table TSV]: verdict counts, the diff to the drivable audit and to the lines
    python3 tools/hwsupport.py issues    fail when an exception or a class issue is not open (needs gh)
    python3 tools/hwsupport.py wake                what each curated board's wake sources can do in each sleep mode its chip has, and why not (HW-173)
    python3 tools/hwsupport.py wake-header [PATH]  write panel/main/target_wake.h: the C wake_target_t of each chip an image is built for (committed; the test refuses a stale one)
    python3 tools/hwsupport.py drives IN.json OUT.json   for each [bus, controller] of IN, the chips whose panel image drives it (lumilang-tools' ranker, SRV-95)

The manifest holds the display rows, name tokens, touch, expander and RGB tables of components/board_io (the name tables
from a compiled dump, board_io_tables_json), the chips CI builds, and the exceptions of components/board_io/support_exceptions.yml. A board's verdict (supported, borrowed, blocked or unknown) is computed from its own
hardware tree against it; no per-board list exists. `borrowed` is a controller the panel sends the ILI9341 init (HW-160). Display and touch are separate levels. Needs cc and PyYAML.
The file is generated when something wants to read it and is not committed (CI-42); tests and tools call `build()`.
"""
import argparse
import csv
import json
import hashlib
import os
import re
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "components/board_io/test"))
import boardgen  # noqa: E402
import experimental_boards as generator  # noqa: E402
import boardview  # noqa: E402
import classifier  # noqa: E402
import derived_cache  # noqa: E402
import driver_table  # noqa: E402
import transient  # noqa: E402

MANIFEST = ROOT / "boards/hardware-support.json"  # git-ignored
SSD1683_SOURCES = 400   # one controller's columns, EPD_SSD1683_SOURCES of epd_ssd1683.h
EXCEPTIONS = ROOT / "components/board_io/support_exceptions.yml"
LINE_BUSES = ("spi", "i80", "qspi", "rgb", "dsi")
BUS_NAME = {"mipi_dsi": "dsi"}
BUS_OF_FLAG = {"BOARD_IO_BUS_SPI": "spi", "BOARD_IO_BUS_I80": "i80", "BOARD_IO_BUS_QSPI": "qspi", "BOARD_IO_BUS_EPD": "spi",
               "ILI9488_SERIAL_BUS": "spi"}
SOC_CAPS = ROOT / "components/board_io/idf_soc_caps.json"   # ESP-IDF's soc_caps.h per chip: the commit and the sha256 of each file
SOC_FLAGS = {"i80": "SOC_LCD_I80_SUPPORTED", "rgb": "SOC_LCD_RGB_SUPPORTED", "dsi": "SOC_MIPI_DSI_SUPPORTED"}
SCREEN_CRITICAL = re.compile(r"^(?:lcd|disp|bl_|backlight)")
PILOT = ["m5stack-tab5", "esp32-4848s040c", "waveshare-esp32-s3-smart-86-box", "lilygo_t_rgb", "elecrow_crowpanel_epaper_42", "ad35_s3",
         "adafruit_35_featherwing", "elecrow_crowpanel_hmi_35", "m5stack_cores3", "esp32_8048s043r",
         "waveshare_esp32_p4_wifi6_touch_lcd_10_1", "adafruit_feather_esp32s2_tft"]


def chip_name(target):
    """ESP-IDF's target spelling as the corpus writes the chip: esp32s3 is ESP32-S3."""
    found = re.fullmatch(r"esp32(\w\d+)?", target)
    return "ESP32" + (f"-{found.group(1).upper()}" if found and found.group(1) else "")


# ---------------------------------------------------------------------------------------------- the compiled classifier


class Oracle:
    """board_io_select.c compiled and asked; the manifest's tokens are checked against it, never the other way."""

    def __init__(self, directory, carried):
        self.program, self.carried, self.cache = classifier.build(directory), carried, {}

    def remember(self, key, make):
        if key not in self.cache:
            self.cache[key] = make()
        return self.cache[key]

    def panel_and_touch(self, name):
        return self.remember(("names", name), lambda: classifier.classify(self.program, [name])[name])

    def choice(self, name):
        return self.remember(("choice", name), lambda: classifier.choose(self.program, self.carried, [name])[name])

    def expander(self, chip):
        return self.remember(("expander", chip), lambda: self.ask("expander", chip))

    def rgb_init(self, name):
        return self.remember(("rgb", name), lambda: self.ask("rgb", name))

    def ask(self, *words):
        return subprocess.run([str(self.program), *words], capture_output=True, text=True, check=True).stdout.strip()

    def tables(self):
        """board_io's name tables as the compiled code holds them (board_io_tables_json), never a regex over the source (HW-157)."""
        return self.remember("tables", lambda: json.loads(self.ask("tables")))

    def dsi_families(self):
        return [line.split()[0] for line in self.ask("dsi").splitlines() if line.split()[1] == "1"]

    def touch_family(self, name):
        """(the touch family board_io names for this part, whether it sits on an SPI bus), or (None, False)."""
        family = self.panel_and_touch(name)[1]
        spi = {each["family"]: each["spi"] for each in self.tables()["touch"]}
        return (None, False) if family == "unknown" else (family, spi[family])

    def expander_driven(self, chip):
        return self.expander(chip) not in ("refused", "none")


# ---------------------------------------------------------------------------------------------- the manifest


def support_exceptions():
    document = yaml.safe_load(EXCEPTIONS.read_text())
    return document["classes"], document["exceptions"]


def display_rows():
    """One row per driver-table row of board_io_panel.c; its switch and constructor names exist only in that source."""
    on = {firmware: set(driver_table.switches_on(firmware)) for firmware in ("panel", "probe")}
    on["experimental"] = on["panel"] | set(driver_table.experimental_switches())   # @req HW-274: what the experimental images add
    return [{"family": family.lower(), "switch": f"CONFIG_{switch}", "constructor": f"create_{constructor}",
             "buses": sorted({BUS_OF_FLAG[flag.strip()] for flag in buses.split("|")}), "epd": "BOARD_IO_BUS_EPD" in buses,
             "firmwares": [firmware for firmware in ("panel", "probe", "experimental") if switch in on[firmware]]}
            for switch, family, buses, constructor in driver_table.table_rows()]


def display_section(tables):
    return {"rows": display_rows(), "name_tokens": tables["name_tokens"], "borrowed_init_names": tables["borrowed_init_names"],
            "rgb_controllers": tables["rgb_controllers"]}


def touch_section(tables):
    targets = json.loads((ROOT / "plugin/targets.json").read_text())["targets"]
    carried = sorted({chip_name(targets[path.name.rpartition(".")[2]]["chip"]) for path in (ROOT / "panel").glob("sdkconfig.*")
                      if "CONFIG_BOARD_IO_TOUCH_SPI=y" in path.read_text().splitlines()})   # the board classes and chips that turn the flag on
    section = {"families": [], "spi_links": {}}
    for family in tables["touch"]:
        section["families"].append(family)
        if family["spi"]:
            section["spi_links"][family["family"]] = carried
    return section


def capability_file_text(chip, pin, name="soc_caps.h", key="files"):
    """One chip's soc_caps.h (or rtc_io_channel.h, key `rtc_io_channel`) at the pinned ESP-IDF commit: the cache ($FETCHDEP_CACHE, default ~/.cache/fetchdep) or a fetch, refused unless its bytes hash to the pin (REG-7)."""
    wanted = pin[key][chip]
    cache = Path(os.environ.get("FETCHDEP_CACHE") or Path.home() / ".cache" / "fetchdep") / "soc_caps" / f"{wanted[:16]}.h"
    if not cache.is_file():
        url = f"https://raw.githubusercontent.com/espressif/esp-idf/{pin['commit']}/components/soc/{chip.lower().replace('-', '')}/include/soc/{name}"
        body = transient.read(url)
        if hashlib.sha256(body).hexdigest() != wanted:
            sys.exit(f"hwsupport: {url} does not hash to the pin in {SOC_CAPS.relative_to(ROOT)}")
        cache.parent.mkdir(parents=True, exist_ok=True)
        cache.write_bytes(body)
    return cache.read_text()


def lcd_bus_chips(pin=None):
    """{bus: chips whose soc_caps.h defines the bus's SOC_*_SUPPORTED as 1}, read from the pinned files; no committed copy of them (HW-150)."""
    pin = pin or json.loads(SOC_CAPS.read_text())
    texts = {chip: capability_file_text(chip, pin) for chip in pin["files"]}
    return {bus: sorted(chip for chip, text in texts.items() if re.search(rf"^#define {flag}\s+1\b", text, re.M)) for bus, flag in SOC_FLAGS.items()}


def panel_image_targets(parts_text, published):
    """The plugin/targets.json targets of the panel images the CI source parts build: each `plugc.py --target NAME build`, `class_image NAME` and `p4_image NAME`."""
    names = set(re.findall(r"plugc\.py --target (esp32[\w-]*) build", parts_text)) | set(re.findall(r"^\s*\( ?(?:class|p4)_image (\S+)", parts_text, re.M))
    if not names:
        sys.exit("hwsupport: no panel image is built by .github/workflows-src/030-panel; a tree fetched without that directory reads as built for []")
    unknown = sorted(name for name in names if name not in published)
    if unknown:
        sys.exit(f"hwsupport: CI builds panel images {unknown} that plugin/targets.json does not name")
    return sorted(names)


def panel_image_chips(parts_text, published):
    """The chips of the panel images the CI source parts build."""
    return sorted(chip_name(published[name]["chip"]) for name in panel_image_targets(parts_text, published))


def targets_section():
    # the probe matrix's every-leg fallback, `{"target":[...]}` (a pull request's matrix may hold fewer, CI-15)
    matrix = re.search(r'"target":\s*\[([^\]]+)\]', (ROOT / ".github/workflows-src/020-probe/00-job.part").read_text()).group(1)
    targets = json.loads((ROOT / "plugin/targets.json").read_text())["targets"]
    built = panel_image_targets("".join(path.read_text() for path in sorted((ROOT / ".github/workflows-src/030-panel").glob("*.part"))), targets)
    panel = sorted({chip_name(targets[name]["chip"]) for name in built})
    probe = sorted(chip_name(name.strip().strip('"')) for name in matrix.split(","))
    if panel != probe:
        sys.exit(f"hwsupport: the panel images are built for {panel} and the probe matrix for {probe}; the verdict reads one list of built chips")
    revisions = {}   # @req HW-208 - the silicon revisions (major x 100 + minor) the built images of a chip boot, where a target bounds them
    for name in built:
        if targets[name].get("chip_revisions"):
            revisions.setdefault(chip_name(targets[name]["chip"]), []).append(targets[name]["chip_revisions"])
    return {"built_chips": panel,
            "published_images": {name: image["chip"] for name, image in sorted(targets.items()) if image.get("publish")},
            "chip_revisions": {chip: sorted(ranges) for chip, ranges in sorted(revisions.items())}, "lcd_bus_chips": lcd_bus_chips()}


def build_manifest(oracle):
    """The manifest without verdicts: every row read from a table or a build file of this tree."""
    classes, exceptions = support_exceptions()
    tables = oracle.tables()
    display = display_section(tables)
    display["dsi_families"] = oracle.dsi_families()
    return {"v": 1, "targets": targets_section(), "display": display, "touch": touch_section(tables),
            "expanders": tables["expanders"],
            "classes": classes, "exceptions": exceptions}


# ---------------------------------------------------------------------------------------------- wake targets (PWR-9, HW-173)

WAKE_TARGETS = ROOT / "components/board_io/wake_targets.yml"
FLAG_TRUE = "(?:1|\\(1\\)|\\(1U\\)|\\(1u\\))"


def define_text(text, name):
    """The right-hand side of `#define NAME ...` without its trailing comment, or None."""
    found = re.search(rf"^#define\s+{name}\s+(.*?)\s*(?:/[*/].*)?$", text, re.M)
    return found.group(1) if found else None


def define_number(text, name, _depth=0):
    """A #define's integer value: literals, BITn, the other defines of the file and C's operators; None if absent or not a number."""
    value = define_text(text, name)
    if value is None or _depth > 4:
        return None
    value = re.sub(r"\bBIT\((\d+)\)|\bBIT(\d+)\b", lambda found: f"(1<<{found.group(1) or found.group(2)})", value)
    value = re.sub(r"\b(0[xX][0-9A-Fa-f]+|\d+)[uUlL]*\b", r"\1", value)
    for other in sorted(set(re.findall(r"\b[A-Za-z_]\w*\b", value))):
        inner = define_number(text, other, _depth + 1)
        if inner is None:
            return None
        value = re.sub(rf"\b{other}\b", str(inner), value)
    if not re.fullmatch(r"[0-9a-fA-Fx()|&~<>+\- ]+", value):
        return None
    return int(eval(value, {"__builtins__": {}}, {}))   # noqa: S307  digits and C operators only, checked above


def define_on(text, name):
    value = define_text(text, name)
    return value is not None and re.fullmatch(FLAG_TRUE, value.strip()) is not None


def pinned_text(chip, pin, name, key):
    """capability_file_text for one of the pinned files; None when the chip has none (the C3 has no rtc_io_channel.h)."""
    if chip not in pin.get(key, {}):
        return None
    return capability_file_text(chip, pin, name, key)


def wake_deep_pads(caps_text, channel_text, hand):
    """The pins that wake deep sleep: rtc_io_channel.h's channels, else the hand row, and none on a chip without deep sleep."""
    pads = {int(number) for number in re.findall(r"^#define RTCIO_CHANNEL_\d+_GPIO_NUM\s+(\d+)", channel_text or "", re.M)}
    if not pads and hand.get("deep_pads"):
        pads = boardgen.wake_pads(hand["deep_pads"])
    return pads if define_on(caps_text, "SOC_DEEP_SLEEP_SUPPORTED") else set()


def wake_class_modes(caps, sleeping, deep_pads):
    """The modes each wake class can take on a chip whose soc_caps.h is `caps`."""
    pad_modes = ["display_off"] + [mode for mode in ("light", "deep", "hibernate") if mode in sleeping and (mode == "light" or deep_pads)]
    coprocessor = any(define_on(caps, flag) for flag in ("SOC_ULP_FSM_SUPPORTED", "SOC_RISCV_COPROC_SUPPORTED", "SOC_LP_CORE_SUPPORTED"))
    deep_light = [mode for mode in ("light", "deep") if mode in sleeping]
    serial = define_on(caps, "SOC_UART_SUPPORT_WAKEUP_INT") or define_on(caps, "SOC_PM_SUPPORT_USB_WAKEUP")
    class_modes = {"timer": sleeping, "control": ["display_off"], "voice": ["active", "display_off"],
                   "serial": ["light"] if serial else [], "network": ["light"] if define_on(caps, "SOC_PM_SUPPORT_WIFI_WAKEUP") else [],
                   "ulp": deep_light if coprocessor else [], "touch_pad": deep_light if define_on(caps, "SOC_TOUCH_SUPPORT_SLEEP_WAKEUP") else []}
    for name in ("gpio", "touch", "expander", "pmic", "rtc_alarm", "motion", "presence"):
        class_modes[name] = pad_modes + (["power_off_alarm"] if name in ("pmic", "rtc_alarm") else [])
    return class_modes


def wake_target(chip, pin=None):
    """What `chip` can wake from, per class and mode: soc_caps.h and rtc_io_channel.h at the pinned commit, with the hand rows of
    components/board_io/wake_targets.yml where ESP-IDF's files do not say. Pads are [[first, last]] ranges (boardgen.wake_pads)."""
    pin = pin or json.loads(SOC_CAPS.read_text())
    caps = capability_file_text(chip, pin)
    hand = (yaml.safe_load(WAKE_TARGETS.read_text()) or {}).get(chip, {})
    light = define_on(caps, "SOC_LIGHT_SLEEP_SUPPORTED")
    valid = define_number(caps, "SOC_GPIO_VALID_GPIO_MASK") or 0
    light_pads = {pad for pad in range(boardgen.WAKE_PIN_MAX + 1) if valid >> pad & 1} if light else set()
    deep_pads = wake_deep_pads(caps, pinned_text(chip, pin, "rtc_io_channel.h", "rtc_io_channel"), hand)
    sleeping = (["light"] if light else []) + (["deep", "hibernate"] if define_on(caps, "SOC_DEEP_SLEEP_SUPPORTED") else [])
    has_pad_wake = define_on(caps, "SOC_PM_SUPPORT_EXT1_WAKEUP")
    per_pin = define_on(caps, "SOC_PM_SUPPORT_EXT1_WAKEUP_MODE_PER_PIN") if has_pad_wake else hand.get("level_per_pin", False)
    return {"sleep_modes": ["display_off"] + sleeping + ["power_off_alarm"], "class_modes": wake_class_modes(caps, sleeping, deep_pads),
            "deep_pads": boardgen.wake_ranges(deep_pads), "light_pads": boardgen.wake_ranges(light_pads), "level_per_pin": bool(per_pin)}


def wake_target_for(board, pin=None):
    """The target of a board file's chip (`mcu.chip`, the corpus spelling), or None for a chip not pinned."""
    chip = str((board.get("mcu") or {}).get("chip", "")).upper()
    pin = pin or json.loads(SOC_CAPS.read_text())
    return wake_target(chip, pin) if chip in pin["files"] else None


def wake_row(name, modes):
    return f"[WAKE_CLASS_{name.upper()}] = " + (" | ".join(f"(1u << SLEEP_MODE_{mode.upper()})" for mode in modes) or "0")


def wake_table_text(chip, common, pin=None):
    """One chip's wake_target_t initialiser; the rows every built chip shares are the WAKE_COMMON_ROWS macro, the rest three to a line."""
    target = wake_target(chip, pin)
    rows = [wake_row(name, modes) for name, modes in target["class_modes"].items() if name not in common]
    mask = lambda ranges: "0x%xull" % sum(1 << pad for pad in boardgen.wake_pads(ranges))   # noqa: E731
    lines = [", ".join(rows[start:start + 3]) + "," for start in range(0, len(rows), 3)]
    return "\n".join(["static const wake_target_t TARGET_WAKE = {", "    .class_mode_mask = { WAKE_COMMON_ROWS"] + [f"        {line}" for line in lines] +
                     ["    },", f"    .deep_gpio_mask = {mask(target['deep_pads'])}, .light_gpio_mask = {mask(target['light_pads'])},",
                      f"    .level_per_pin = {'true' if target['level_per_pin'] else 'false'},", "};"])


def wake_header_text(chips=None, pin=None):
    """panel/main/target_wake.h: the wake_target_t of each chip an image is built for, chosen by the build's target. Committed, as board_keys.h is,
    because a firmware build fetches nothing; test_hwsupport.py fails when it differs from the pinned ESP-IDF files."""
    chips = chips or targets_section()["built_chips"]
    modes = {chip: wake_target(chip, pin)["class_modes"] for chip in chips}
    first = modes[chips[0]]
    common = {name for name in first if all(modes[chip][name] == first[name] for chip in chips)}
    lines = ["/* Generated by the wake-header command of the hwsupport tool from ESP-IDF's pinned soc_caps.h and rtc_io_channel.h and",
             " * components/board_io/wake_targets.yml - do not edit. @req HW-173 */", "#pragma once", '#include "wake_source.h"', "",
             "#define WAKE_COMMON_ROWS \\"] + [f"    {wake_row(name, first[name])}, \\" for name in first if name in common] + [""]
    for position, chip in enumerate(chips):
        lines += [("#if" if position == 0 else "#elif") + f" CONFIG_IDF_TARGET_{chip.replace('-', '')}", wake_table_text(chip, common, pin)]
    return "\n".join(lines + ['#else', '#error "no wake table for this target: run the wake-header command of the hwsupport tool"', "#endif", ""])


def wake_report_lines(board, target):
    """One line per source of a board file: its modes and, for each sleeping mode the chip has, whether it would be accepted there
    and, if not, the rule and the pads that would work. A board without `wake:` is said to take the keys-on-RTC-pads rule."""
    if not board.get("wake"):
        return [f"{board['id']}: no wake: block; its keys wake deep sleep on the chip's RTC pads"]
    sources, problems = boardgen.wake_sources_of(board, target)
    lines = [f"{board['id']}: modes {sorted((board['wake'].get('sleep_modes') or {'display_off': {}}))}"]
    for source in sources:
        verdicts = []
        for mode in target["sleep_modes"]:
            trial = dict(source, modes=[mode])
            status = boardgen.wake_add([], target, trial)
            verdicts.append(f"{mode} {'yes' if status == 'ok' else boardgen.wake_message(status, target, trial)}"
                            + (" (listed)" if mode in source["modes"] else " (not listed)"))
        lines.append(f"  {source['id']} ({source['class']}, GPIO {source['pin']}): " + "; ".join(verdicts))
    return lines + [f"  PROBLEM {each}" for each in problems]


# ---------------------------------------------------------------------------------------------- nodes


def node(kind, key, state, why="", issue_class=None, level="display", image=None):
    """One fact of a board's tree; `image` "experimental" when only the experimental images carry what it needs."""
    return {"node": kind, "key": key, "state": state, "why": why, "level": level, "issue_class": issue_class if state == "blocked" else None,
            **({"image": image} if image else {})}


def target_nodes(manifest, chip, revision):
    targets = manifest["targets"]
    if not chip or not re.fullmatch(r"ESP32(-[A-Z]\d+)?", chip):
        return [node("target", "chip", "unknown", f"the sources state no usable chip ({chip!r})")]
    if chip not in targets["built_chips"]:
        return [node("target", chip, "blocked", f"no panel or probe image is built for {chip}", "target")]
    ranges = targets["chip_revisions"].get(chip)
    if ranges and revision and not any(lowest <= revision * 100 <= highest for lowest, highest in ranges):
        booted = ", ".join(f"{lowest // 100} to {highest // 100}" for lowest, highest in ranges)
        return [node("target", "revision", "blocked", f"rev {revision} silicon; the images boot rev {booted}", "target-revision")]
    return [node("target", chip, "ok")]


def bus_nodes(manifest, chip, bus):
    if bus is None:
        return [node("bus", "bus", "unknown", "the sources state no display bus")]
    if bus not in LINE_BUSES:
        return [node("bus", bus, "blocked", f"the panel image opens no {bus} display bus", "bus-i2c")]
    allowed = manifest["targets"]["lcd_bus_chips"].get(bus)
    if allowed and chip and chip not in allowed:
        return [node("bus", f"{bus}@{chip}", "blocked", f"{chip} has no {bus} LCD peripheral", "bus-chip")]
    return [node("bus", bus, "ok")]


def exception_for(manifest, bus, name):
    """The exception naming this controller prefix on this bus, or None."""
    for row in manifest["exceptions"]:
        prefix, row_bus = row["node"].removeprefix("controller:").split("@")
        if row_bus == bus and name.upper().startswith(prefix.upper()):
            return row
    return None


def controller_nodes(manifest, oracle, bus, name, technology):
    if bus not in LINE_BUSES:
        return []
    if not name.strip():
        return [node("controller", "controller", "unknown", "the source names no display controller")]
    key, held = f"{name}@{bus}", exception_for(manifest, bus, name)
    if held:
        return [node("controller", key, "blocked", held["why"], "exception:" + held["node"])]
    if bus == "dsi":
        known = oracle.panel_and_touch(name)[0] in manifest["display"]["dsi_families"]
        return [node("controller", key, "ok" if known else "blocked", "" if known else "no DSI driver for this controller", "controller-dsi")]
    if bus == "rgb":
        known = any(name.upper().startswith(prefix.upper()) for prefix, _ in manifest["display"]["rgb_controllers"])
        return [node("controller", key, "ok" if known else "blocked", "" if known else "an RGB controller with no row: board_io sends it nothing", "controller-rgb")]
    return [panel_node(manifest, oracle, bus, name, technology)]


def panel_node(manifest, oracle, bus, name, technology):
    """An SPI, i80 or QSPI controller: its own row on this bus, a row on another bus, or the borrowed ILI9341 init."""
    key, (choice, family) = f"{name}@{bus}", oracle.choice(name)
    row = next((row for row in manifest["display"]["rows"] if row["family"] == family), None) if choice == "own" else None
    if row and bus in row["buses"]:
        return own_driver_node(key, family, row)
    if row:
        return node("controller", key, "blocked", f"the {family} driver is not registered on {bus}", "controller-borrowed")
    issue_class = ("controller-qspi" if bus == "qspi" else "controller-epaper" if technology == "epaper"
                   else "controller-gc9107" if name.upper().startswith("GC9107") else "controller-borrowed")
    if issue_class == "controller-borrowed" and choice == "fallthrough" and carries_ili9341(manifest, bus):
        return node("controller", key, "borrowed", "borrows the ILI9341 init: no sequence of its own, never seen on a real screen")
    if choice != "fallthrough":
        return node("controller", key, "blocked", "own init sequence required", "bus-i2c" if name.upper().startswith("SH1107") else issue_class)
    return node("controller", key, "blocked", "no driver of its own (borrows the ILI9341 init)", issue_class)


def own_driver_node(key, family, row):
    """A controller with its own driver row on this bus: in the proven images, or only in the experimental ones (HW-274)."""
    if "panel" not in row["firmwares"]:
        return node("controller", key, "ok", f"{family} init: own, in the experimental images only", image="experimental")
    return node("controller", key, "ok", f"{family} init: own")


def carries_ili9341(manifest, bus):
    """Whether the panel image carries the ILI9341 driver, whose init a fallthrough controller is sent, on `bus`."""
    return any(row["family"] == "ili9341" and bus in row["buses"] and "panel" in row["firmwares"] for row in manifest["display"]["rows"])


def expander_problems(oracle, held, level, bus):
    """Nodes for an expander the line cannot use: several, no chip, a chip without a driver, a role the line has no field for."""
    expander, roles = held[0]
    chip, found = str(expander.get("chip") or "unnamed"), []
    if len(held) > 1:
        found.append(node("expander", "several", "blocked", "more than one expander carries display or touch lines", "expander-several", level))
    if expander.get("chip") is None:
        found.append(node("expander", "chip", "unknown", "the expander's chip is not named", level=level))
    elif oracle.expander(chip) in ("refused", "none"):
        found.append(node("expander", chip, "blocked", f"no board_io driver for {chip}", "expander-chip", level))
    unmapped = sorted(generator.role_plan(bus, roles)[2])
    if unmapped:
        found.append(node("expander", f"role:{unmapped[0]}", "blocked", "the setup line has no field for this expander role", "expander-role", level))
    return found


def expander_nodes(oracle, entry):
    """(nodes, the record a line would carry or None, the pin roles a blocked expander stands in for)."""
    held = generator.screen_expanders(entry)
    if not held:
        return [], None, {}
    expander, roles = held[0]
    bus = entry["panel"]["bus"]
    mapped, holds, _ = generator.role_plan(bus, roles)
    stands = dict.fromkeys([*mapped.values(), *holds], 0)
    level = "display" if any(SCREEN_CRITICAL.match(role) for role in roles) else "touch"
    problems = expander_problems(oracle, held, level, bus)
    if problems:
        return problems, None, stands
    found, record = expander_record(oracle, entry, expander, roles, level)
    return found, record, stands


def expander_record(oracle, entry, expander, roles, level):
    """([node], the record a line carries or None) for an expander whose chip has a driver."""
    chip, address = str(expander["chip"]), expander.get("addr")
    if oracle.expander(chip) != "ch422g" and not (isinstance(address, str) and re.fullmatch(r"0x[0-9a-f]{2}", address)):
        return [node("expander", "address", "unknown", f"the {chip} expander's address is not stated", level=level)], None
    pair, why = generator.expander_pair(entry, expander, chip)
    pins, low, holds, why = (None, None, None, why) if why else generator.expander_pins(roles, chip, entry["panel"]["bus"], None if oracle.expander(chip) == "ch422g" else address)
    if why:
        return [node("expander", "wiring", "unknown", why, level=level)], None
    untried = untried_expander(oracle, chip)
    return [node("expander", chip, "ok", "in the experimental images only" if untried else "", level=level, image="experimental" if untried else None)], {"chip": chip, "address": address if chip != "CH422G" else None,
                                                         "sda": pair[0], "scl": pair[1], "pins": pins, "low": low, "holds": holds}


def untried_expander(oracle, chip):
    """Whether only the experimental images drive `chip`: its kind, or a name row mapped onto a proven kind (a PCAL6416A is
    driven as the XL9535), is in components/board_io/experimental_drivers.yml. @req HW-274"""
    names = driver_table.experimental_names()
    return oracle.expander(chip) in names or any(name in chip.lower() for name in names)


def touch_nodes(manifest, oracle, entry, bus, chip, shown):
    touch = entry.get("touch")
    if not isinstance(touch, dict) or not touch.get("controller"):
        return [], None
    name = str(touch["controller"])
    family = oracle.panel_and_touch(name)[1]
    if family == "unknown":
        return [node("touch", name, "blocked", f"board_io names no driver for {name}", "touch-no-driver", "touch")], None
    links = manifest["touch"]["spi_links"]
    record, note = generator.touch_of(entry, shown, oracle)
    if family in links and (chip not in links[family] or (record and bus != "spi" and "sck" not in record)):   # panel_display.c: the display's SPI bus, or the touch's own
        return [node("touch", f"{family}@{chip}/{bus}", "blocked", f"{family} is linked on {links[family]} only, on the panel's spi bus or on its own",
                     "touch-spi-port", "touch")], None
    if record is None and note:
        return [node("touch", name, "unknown", note, level="touch")], None
    return [node("touch", family, "ok", level="touch")], record


def unknown_from(why):
    """The fact a generator refusal names, as an unknown node."""
    found = re.search(r"states no (\w+)( pin)?", why)
    return node("wiring", found.group(1) if found else "wiring", "unknown", why)


def is_epaper(manifest, oracle, name, technology):
    """An e-paper by the board's own word or by a board_io row of any spelling of its controller (BOARD_IO_BUS_EPD)."""
    families = {oracle.choice(part)[1] for part in name.split(" / ")}
    return technology == "epaper" or any(row["epd"] and row["family"] in families for row in manifest["display"]["rows"])


def backlight_nodes(manifest, oracle, entry, name, technology, stands):
    """The backlight a pin-less board has: none (e-paper), a PMIC rail (blocked), or nothing said."""
    pins = entry.setdefault("pins", {})
    own = generator.int_pin(pins.get("backlight"))
    if not ((own is None or own < 0) and "backlight" not in stands):
        return []
    if is_epaper(manifest, oracle, name, technology):
        pins["backlight"] = -1
        return [node("backlight", "none (e-paper)", "absent-ok", "an e-paper panel has no backlight")]
    power_chip = entry.get("pmic")
    if isinstance(power_chip, dict):
        pins["backlight"] = -1
        label = power_chip.get("chip") or (re.search(r"AXP\w+", str(entry.get("notes") or entry.get("note") or "")) or [f"PMIC@{power_chip.get('addr')}"])[0]
        return [pmic_node(str(label), power_chip.get("display_rails"), entry)]
    return []


def pmic_node(label, rails, entry):
    """A board with a power chip and no backlight pin, by what its record says of the display's rails (`pmic.display_rails`): `none`,
    a rail board_io sets for that board in the image it takes, else blocked. @req HW-285"""
    if rails == "none":
        return node("pmic", label, "absent-ok", "the panel and its light need no rail of the power chip")
    if rails in generator.PMIC_RAILS:
        why = generator.rail_image_problem(entry)
        if why:
            return node("pmic", label, "blocked", why, "pmic")
        untried = "BOARD_IO_PMIC_PANEL" in driver_table.experimental_switches()
        return node("pmic", label, "ok", f"{rails}: in the experimental images only" if untried else "", image="experimental" if untried else None)
    return node("pmic", label, "blocked", "the display depends on a PMIC rail board_io does not set for this board", "pmic")


def size_nodes(entry):
    panel = entry.get("panel") or {}
    found = []
    width, height = panel.get("width"), panel.get("height")
    if not (generator.int_pin(width) and generator.int_pin(height) and width > 0 and height > 0):
        found.append(node("size", "pixels", "unknown", "the source does not state the screen size"))
    if isinstance(panel.get("controller"), str) and panel["controller"].upper().startswith(generator.WINDOWED) and generator.window_of(panel) is None:
        found.append(node("window", "offset", "unknown", f"where the {panel['controller']} glass sits in the controller's RAM is not stated"))
    return found


def scan_nodes(work, stand_in):
    """(nodes, scan or None) for an RGB or DSI panel's timing and link."""
    scan, why = generator.scan_of(work, stand_in)
    if not why:
        return [], scan
    idle = "idles high" in why
    return [node("scan", "de-idle-high" if idle else "timing", "blocked" if idle else "unknown", why, "scan-line-field" if idle else None)], None


def wiring_nodes(entry, work, bus, stand_in):
    """(nodes, pins and data lines or None, scan or None) for the display pins, the sources' agreement and the scan."""
    shown, why = generator.display_pins(work, stand_in)
    if why:
        return [unknown_from(why)], None, {}
    if entry.get("conflict") and {"pins." + role for role in generator.ROLES[entry["panel"]["bus"]]} & set(entry.get("conflict_on") or []):
        return [node("wiring", "conflict", "unknown", "the sources disagree on a display pin")], None, {}
    found, scan = scan_nodes(work, stand_in) if bus in ("rgb", "dsi") else ([], {})
    return found, shown, scan


def spelled_entry(oracle, entry, name):
    """(a copy of the entry whose controller is the first of several spellings of one family, that spelling)."""
    work = json.loads(json.dumps(entry))
    parts = name.split(" / ")
    families = {oracle.panel_and_touch(part)[0] for part in parts}
    first = parts[0] if len(families) == 1 and "unknown" not in families else name
    work["panel"] = {**(entry.get("panel") or {}), "controller": first}
    if not isinstance(work.get("pins"), dict):
        work["pins"] = {}
    return work, first


def supply_nodes(entry):
    """An unknown node for a GPIO display supply whose level no source states: the generator drops it and the glass stays dark.
    Two display rows may name one GPIO, each from its own source; the level of one is enough."""
    supplies = [supply for supply in entry.get("power_enable") or [] if "expander" not in supply and "display" in str(supply.get("powers") or "").split(",")]
    stated = {supply.get("pin") for supply in supplies if supply.get("level") in ("high", "low") and (supply.get("pin") or 0) >= 0}
    loose = [supply.get("pin") for supply in supplies if supply.get("pin") not in stated]
    return [node("wiring", f"supply:{loose[0]}", "unknown", f"the source states no level for the display supply on GPIO {loose[0]}")] if loose else []


def data_nodes(manifest, oracle, entry, bus, name, technology, chip):
    """Nodes of one reference entry's facts, checked with the pin and consistency functions the generator uses."""
    found = size_nodes(entry) + supply_nodes(entry)
    if bus not in LINE_BUSES:
        return found
    expander_found, expander, stands = expander_nodes(oracle, entry)
    found += expander_found
    work, first = spelled_entry(oracle, entry, name)
    found += backlight_nodes(manifest, oracle, work, first, technology, stands)
    stand_in = expander if expander else ({"pins": stands} if stands else None)
    if not expander and stands:
        work["expanders"] = [{**each, "stub": True} for each in work.get("expanders") or []]
    wiring, shown, scan = wiring_nodes(entry, work, bus, stand_in)
    touch_found, touch_record = touch_nodes(manifest, oracle, entry, bus, chip, shown[0] if shown else {})
    found += wiring + touch_found
    if shown and scan is not None and generator.chip_key(entry.get("mcu")) in generator.reserved_pins(ROOT) and all(each["state"] in ("ok", "absent-ok") for each in found):
        found += pin_use_nodes(entry, shown, {"scan": scan, "coprocessor": generator.coprocessor_of(entry), "supplies": generator.supplies_of(entry),
                                              "expander": expander}, touch_record)
    return found


def pin_use_nodes(entry, shown, extra, touch_record):
    """An unknown node when the display, touch, coprocessor, supply and init pins cannot all be this chip's."""
    problem = generator.pins_problem(entry, generator.pins_in_use(shown[0], shown[1], touch_record), extra, generator.reserved_pins(ROOT))
    return [node("wiring", "reserved-or-shared", "unknown", problem)] if problem else []


# ---------------------------------------------------------------------------------------------- verdicts


def load_boards():
    """[(id, hand-written file or None, reference entry or None)] for each board of the board data bundle and each entry it leaves out."""
    population = [item["id"] for item in boardview.bundle()["boards"]]
    entries = {str(entry["id"]): entry for entry in generator.catalogue_document(ROOT)["boards"]}
    population += sorted(ident for ident, entry in entries.items() if any(entry.get(flag) for flag in boardview.NO_CANDIDATE))   # the bundle leaves them out
    files = {}
    for path in sorted((ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text()) or {}
        if board.get("id"):
            files[board["id"]] = board
    return [(ident, files.get(ident), entries.get(ident)) for ident in population]


def controller_text(value):
    return " / ".join(str(each) for each in value) if isinstance(value, list) else "" if value is None else str(value)


def board_facts(board, entry):
    """(bus, chip, revision, controller name, technology) of a hand-written file or a reference entry."""
    if board is not None:
        panel, mcu = board.get("panel") or {}, board.get("mcu") or {}
        return BUS_NAME.get(panel.get("interface"), panel.get("interface")), mcu.get("chip"), None, controller_text(panel.get("controller")), panel.get("tech")
    panel = entry.get("panel") or {}
    return BUS_NAME.get(panel.get("bus"), panel.get("bus")), entry.get("mcu"), (entry.get("module") or {}).get("chip_revision"), controller_text(panel.get("controller")), panel.get("tech")


def strongest(nodes, default):
    """blocked, else unknown, else the default: the worst state among the nodes."""
    states = {each["state"] for each in nodes}
    return next((state for state in ("blocked", "unknown") if state in states), default)


def entry_of_file(board):
    """A hand-written board file in the shape the generator's pin checks read (a reference entry): chip, panel bus, controller and pins; `none` is an unused role, and the RGB lines (D0-D15 in esp_lcd order) go back to the catalogue's R, G, B order."""
    panel, mcu = board.get("panel") or {}, board.get("mcu") or {}
    flat = {role: panel[role] for role in ("sck", "mosi", "miso", "cs", "dc", "rst", "backlight", "wr", "rd", "de", "vsync", "hsync", "pclk", "data") if role in panel}   # a generated board file states them in the panel itself
    pins = {role: (-1 if pin == "none" else pin) for role, pin in {**flat, **(panel.get("pins") or {})}.items()}
    data = pins.get("data")
    entry = {"id": board["id"], "mcu": mcu.get("chip"), "module": {"flash_mb": mcu.get("flash_mb")}, "pins": pins,
             "panel": {"bus": panel.get("interface"), "controller": panel.get("controller"), "tech": panel.get("tech"), "width": panel.get("width"), "height": panel.get("height")}}
    if panel.get("interface") == "rgb" and isinstance(data, list) and len(data) == 16:
        pins["data"], entry["data_order"] = data[11:] + data[5:11] + data[:5], generator.RGB_ORDER
    return entry


def file_pin_nodes(oracle, board):
    """The pin checks a generated entry goes through, over a hand-written file: the display's roles stated, none given to two functions, none a pin the chip lacks or its flash and PSRAM hold (HW-150). Its timing and init are the file's own and are not read here."""
    entry = entry_of_file(board)
    bus, name = entry["panel"]["bus"], controller_text(entry["panel"]["controller"])
    if BUS_NAME.get(bus, bus) not in LINE_BUSES or bus not in generator.ROLES:
        return []
    work, _ = spelled_entry(oracle, entry, name)
    shown, why = generator.display_pins(work, None)
    if why:
        return [unknown_from(why)]
    if generator.chip_key(entry["mcu"]) not in generator.reserved_pins(ROOT):
        return []
    touch = {role: pin for role, pin in ((board.get("touch") or {}).get("pins") or {}).items() if isinstance(pin, int) and not isinstance(pin, bool) and pin >= 0}
    return pin_use_nodes(entry, shown, {"scan": {}, "coprocessor": None, "supplies": [], "expander": None}, touch)


def file_touch_nodes(oracle, board):
    """A hand-written file is its own complete data; its touch part is looked up, its pins are checked by file_pin_nodes."""
    touch_name = str((board.get("touch") or {}).get("controller") or "")
    if not touch_name:
        return []
    family = oracle.panel_and_touch(touch_name)[1]
    if family == "unknown":
        return [node("touch", touch_name, "blocked", f"board_io names no driver for {touch_name}", "touch-no-driver", "touch")]
    return [node("touch", family, "ok", level="touch")]


def resolve_board(manifest, oracle, ident, board, entry):
    """The verdict record of one board: supported, blocked (nodes with issues) or unknown (facts), and the touch level."""
    if entry is not None and entry.get("driver_only"):
        return driver_only_result(manifest, entry)
    bus, chip, revision, name, technology = board_facts(board, entry)
    driver = target_nodes(manifest, chip, revision) + bus_nodes(manifest, chip, bus) + controller_nodes(manifest, oracle, bus, name, technology)
    nodes = driver + (file_touch_nodes(oracle, board) + file_pin_nodes(oracle, board) if board is not None else data_nodes(manifest, oracle, entry, bus, name, technology, chip))
    nodes += untried_option_nodes(name, bus, (board if board is not None else entry).get("panel") or {})
    return {**verdict_of(manifest, driver, nodes), "chip": chip, "bus": bus, "controller": name, "epaper": is_epaper(manifest, oracle, name, technology),
            "driver_why": next((each["why"] or f"{each['node']} {each['key']}" for each in driver if each["state"] not in ("ok", "borrowed")), None)}


def untried_option_nodes(controller, bus, panel):
    """What a panel needs beyond its controller's row while only the experimental images carry it (HW-274): the UC8179's four greys
    (HW-207), two SSD1683 for a glass wider than one drives (HW-236), and an ILI9488 over SPI (HW-283)."""
    cascade = "1683" in str(controller) and int(panel.get("width") or 0) > SSD1683_SOURCES
    needs = (("UC8179 four greys", "BOARD_IO_EPD_GREY4", panel.get("grey_levels") == 4),
             ("SSD1683 cascade", "BOARD_IO_DRIVER_SSD1683_CASCADE", cascade),
             ("ILI9488 over SPI", "BOARD_IO_DRIVER_ILI9488_SPI", bus == "spi" and "9488" in str(controller)))
    untried = driver_table.experimental_switches()
    return [node("controller", name, "ok", f"{name}: in the experimental images only", image="experimental")
            for name, switch, needed in needs if needed and switch in untried]


def driver_only_result(manifest, entry):
    """A board with a connector and no panel is blocked as a class of its own, never unknown and never supported (HW-155)."""
    nodes = [node("board", "driver_only", "blocked", "a driver board without a panel; the user's panel is not supported yet", "driver-only")]
    panel = entry.get("panel") or {}
    return {**verdict_of(manifest, nodes, nodes), "chip": entry.get("mcu"), "bus": BUS_NAME.get(panel.get("bus"), panel.get("bus")),
            "controller": controller_text(panel.get("controller"))}


def in_state(nodes, level, state):
    return [each for each in nodes if each["level"] == level and each["state"] == state]


def verdict_of(manifest, driver, nodes):
    shown = [each for each in nodes if each["level"] == "display"]
    touching = [each for each in nodes if each["level"] == "touch"]
    borrowed = [f"{each['node']}:{each['key']}" for each in in_state(nodes, "display", "borrowed")]
    return {"verdict": strongest(shown, "borrowed" if borrowed else "supported"), "borrowed": borrowed, "driver": all(each["state"] == "ok" for each in driver),
            "touch": strongest(touching, "driven" if touching else "none stated"), "blocked": [named(manifest, each) for each in in_state(nodes, "display", "blocked")],
            "unknown": [f"{each['node']}:{each['key']}" for each in in_state(nodes, "display", "unknown")],
            "touch_blocked": [named(manifest, each) for each in in_state(nodes, "touch", "blocked")],
            "experimental": sorted({f"{each['node']}:{each['key']}" for each in nodes if each.get("image") == "experimental"})}


def named(manifest, each):
    return {"node": f"{each['node']}:{each['key']}", "issue": issue_of(manifest, each)}


def issue_of(manifest, each):
    """The issue a blocked node resolves to, or None: an exception's own, else its class's."""
    if each["issue_class"] and each["issue_class"].startswith("exception:"):
        return next(row.get("issue") for row in manifest["exceptions"] if row["node"] == each["issue_class"].removeprefix("exception:"))
    return manifest["classes"].get(each["issue_class"])


def resolve_all(manifest, oracle):
    return {ident: resolve_board(manifest, oracle, ident, board, entry) for ident, board, entry in load_boards()}


STORED = ("verdict", "touch", "blocked", "unknown", "touch_blocked", "borrowed", "experimental")


class Support:
    """What the firmware drives for this tree, asked by the page and the board generator: the compiled classifier, the manifest and every board's result (CI-42)."""

    def __init__(self, directory):
        self.oracle = Oracle(directory, [row["family"] for row in display_rows() if "experimental" in row["firmwares"]])
        self.manifest = build_manifest(self.oracle)
        self.results = resolve_all(self.manifest, self.oracle)
        self.entries = {}
        self.manifest["verdicts"] = {ident: {key: result[key] for key in STORED} for ident, result in sorted(self.results.items())}

    def result_of(self, board):
        """The result of a board file the page lists: the tree's own, else resolved from the file (a generated board by its catalogue id)."""
        ident = board.get("catalogue_id") or board["id"]
        return self.results.get(ident) or resolve_board(self.manifest, self.oracle, ident, board, None)

    def result_of_entry(self, entry):
        """The result of a reference entry (any tree's), resolved once while the entry lives."""
        if id(entry) not in self.entries:
            self.entries[id(entry)] = (entry, resolve_board(self.manifest, self.oracle, str(entry["id"]), None, entry))
        return self.entries[id(entry)][1]


def drives(manifest, oracle, bus, chip, controller):
    """Whether the panel image drives a display of this controller on this bus of this chip: a built chip, the chip's peripheral and the controller's own driver; the reading of a name that lists several spellings is the manifest's (spelled_entry)."""
    if chip not in manifest["targets"]["built_chips"] or bus not in LINE_BUSES or chip not in manifest["targets"]["lcd_bus_chips"].get(bus, [chip]):
        return False
    parts = controller.split(" / ")
    families = {oracle.panel_and_touch(part)[0] for part in parts}
    name = parts[0] if len(families) == 1 and "unknown" not in families else controller
    return all(each["state"] == "ok" for each in controller_nodes(manifest, oracle, bus, name, "")) and bool(name.strip())


def driven_chips(support, pairs):
    """{"bus|controller": [chips]} for each [bus, controller] of `pairs`, over every chip any board names or CI builds."""
    manifest, oracle = support.manifest, support.oracle
    chips = sorted({each["chip"] for each in support.results.values() if each["chip"]} | set(manifest["targets"]["built_chips"]))
    return {f"{bus}|{controller}": [chip for chip in chips if drives(manifest, oracle, bus, chip, controller)] for bus, controller in sorted(map(tuple, pairs))}


def build(directory):
    """(manifest with verdicts, the full results) of this tree."""
    support = Support(directory)
    return support.manifest, support.results


SUPPORTS = {}


def support():
    """The tree's Support, built once per run: it compiles board_io_select.c and resolves every board, about a second; under TREE_SHARE once per harness run, its classifier kept there."""
    if "tree" not in SUPPORTS:
        if derived_cache.share():
            SUPPORTS["tree"] = derived_cache.shared("support", lambda: Support(derived_cache.share()))
        else:
            directory = tempfile.TemporaryDirectory()
            SUPPORTS["tree"] = Support(directory.name)
            SUPPORTS["directory"] = directory
    return SUPPORTS["tree"]


def text_of(manifest):
    return json.dumps(manifest, indent=1, sort_keys=True) + "\n"


def differences(old, new):
    """Lines naming each board whose verdict moved (with the nodes involved) and the manifest sections that changed."""
    lines = [f"manifest section {section} changed" for section in ("targets", "display", "touch", "expanders", "exceptions", "classes") if old.get(section) != new.get(section)]
    moved = other = unlocked = lent = 0
    for ident in sorted(set(old["verdicts"]) | set(new["verdicts"])):
        before, after = old["verdicts"].get(ident), new["verdicts"].get(ident)
        if before == after:
            continue
        if not before or not after or before["verdict"] == after["verdict"]:
            other += 1
            continue
        nodes = sorted({each["node"] for each in before["blocked"] + after["blocked"]} | set(before["unknown"] + after["unknown"]))
        lines.append(f"{ident}: {before['verdict']} -> {after['verdict']} ({', '.join(nodes)})")
        moved += 1
        unlocked += after["verdict"] == "supported"
        lent += after["verdict"] == "borrowed"
    lines.append(f"{moved} board verdict(s) moved, {other} more changed nodes or touch level; this unlocks {unlocked} board(s) and lends {lent} a borrowed init")
    return lines


def missing_issues(manifest):
    """Blocked nodes (display or touch level) that resolve to no issue, and exceptions without one."""
    pattern = re.compile(r"display-fleet#\d+")
    found = {f"exception {row['node']}" for row in manifest["exceptions"] if not pattern.fullmatch(str(row.get("issue")))}
    found |= {f"class {issue_class}" for issue_class, issue in manifest["classes"].items() if not pattern.fullmatch(str(issue))}
    for ident, verdict in manifest["verdicts"].items():
        found |= {f"{each['node']} ({ident})" for each in verdict["blocked"] + verdict["touch_blocked"] if not each["issue"]}
    return sorted(found)


# ---------------------------------------------------------------------------------------------- the report


def audit_rows(path):
    with open(path) as handle:
        return {row["id"]: row for row in csv.DictReader(handle, delimiter="\t")}


def lines_today():
    """({board id: the setup line the install page serves, or None}, the ids that state a diagonal), built the way the catalogue vendoring does. Needs boardsite."""
    import boardsite
    targets = json.loads((ROOT / "plugin/targets.json").read_text())["targets"]
    builds = [{"chipFamily": boardsite.CHIP_FAMILY[image["chip"]], "parts": [], **({"class": name} if image["publish"] == "class" else {})}
              for name, image in targets.items() if image.get("publish")]
    files = [board for board in map(boardsite.read_board, sorted((ROOT / "boards").glob("*.yml"))) if board.get("id")]
    experimental, left_out = generator.install_inputs(boardsite.read_board_text, support(), ROOT)
    with tempfile.TemporaryDirectory() as hidden:
        entries, lines = boardsite.install_boards(files, experimental, left_out, builds, [], Path(hidden), "1", support())
    generated = {item["id"]: item for item in generator.catalogue(support(), ROOT)["boards"]}
    by_file = {board["id"]: board for board in files + experimental}
    served, diagonal = {}, set()
    for item in entries:
        extra = generated.get(item["id"])
        served.update(dict.fromkeys(listed_ids(item, extra), served_line(item, extra, by_file.get(item["id"]), lines)))
        if item.get("inch"):
            diagonal |= listed_ids(item, extra)
    return served, diagonal


def served_line(item, extra, board, lines):
    """The setup line one install-page entry serves (its own, the generated catalogue's, else the file's), or None when it is not offered."""
    import boardsite
    if item["status"] not in ("ready", "soon") or not board:
        return None
    return (lines.get(item["id"]) or {}).get("setup") or (extra or {}).get("setup") or boardsite.board_setup(board, unverified_ok=True)


def listed_ids(item, extra):
    """The catalogue ids one install-page entry stands for."""
    return {item["id"]} | ({extra["catalogue_id"], *extra["also_listed_as"]} if extra else set())


def say_table(rows, header):
    widths = [max(len(str(cell)) for cell in column) for column in zip(header, *rows)]
    return "\n".join("  ".join(str(cell).ljust(width) for cell, width in zip(row, widths)).rstrip() for row in [header, *rows])


def describe(result):
    return result["verdict"] + (f" blocked_by={[each['node'] for each in result['blocked']]}" if result["blocked"] else "") \
        + (f" unknown={result['unknown']}" if result["unknown"] else "") + f" touch={result['touch']}"


def report_counts(manifest, results):
    counts = Counter(result["verdict"] for result in results.values())
    print(f"tier: host (static analysis of this tree, a compiled board_io_select.c); nothing ran on glass or QEMU. {len(results)} boards.")
    print(f"verdicts: supported {counts['supported']}, borrowed init {counts['borrowed']}, blocked {counts['blocked']}, unknown {counts['unknown']}; display driver level ok: {sum(each['driver'] for each in results.values())}")
    print(f"boards the panel sends a borrowed ILI9341 init: {sum(bool(each['borrowed']) for each in results.values())}")
    print("touch level of the supported: " + str(dict(Counter(each["touch"] for each in results.values() if each["verdict"] == "supported"))))
    blocked = Counter(f"{each['node'].split(':')[0]}:{each['issue']}" for result in results.values() for each in result["blocked"])
    print("blocked nodes by issue: " + ", ".join(f"{key} {count}" for key, count in blocked.most_common()))
    unknown = Counter(":".join(fact.split(":")[:2]) for result in results.values() for fact in result["unknown"])
    print("unknown facts: " + ", ".join(f"{key} {count}" for key, count in unknown.most_common()))
    print(f"blocked nodes with no issue: {missing_issues(manifest)}")
    print(f"hand rows: {len(manifest['exceptions'])} exceptions ({', '.join(row['node'] for row in manifest['exceptions'])}) + 3 lcd bus rows (soc_caps)")


def report_audit(results, audit_path):
    audit = audit_rows(audit_path)
    drivable = [ident for ident, row in audit.items() if row["new_flag"] == "true"]
    print(f"\naudit {audit_path}: {len(drivable)} drivable; the resolver's display driver level agrees on {len([ident for ident in drivable if results[ident]['driver']])}")
    for ident in sorted(results):
        if results[ident]["driver"] != (audit[ident]["new_flag"] == "true"):
            result = results[ident]
            print(f"  DIFF {ident}: audit drivable={audit[ident]['new_flag']} class={audit[ident]['blocker_class']!r}; resolver {describe(result)}; "
                  f"{result['chip']} {result['bus']} {result['controller']!r}")


def report_lines(results):
    served, _ = lines_today()
    have = {ident for ident, line in served.items() if line and ident in results}
    supported = {ident for ident, result in results.items() if result["verdict"] == "supported"}
    print(f"\ninstall-page lines today: {len(have)} boards; supported by the manifest: {len(supported)}; both {len(have & supported)}")
    print(f"line today, not supported ({len(have - supported)}):")
    for ident in sorted(have - supported):
        print(f"  {ident}: {describe(results[ident])}")
    print(f"supported, no line today ({len(supported - have)}): " + ", ".join(sorted(supported - have)))


def line_shares(served, diagonal, corpus):
    """One sentence per population for the share of boards with a setup line, each naming its definition (the figures 58 of 191, 77 of 358 and 130 of 393 are three populations)."""
    listed, with_line = set(served), {ident for ident, line in served.items() if line}
    on_corpus = set(corpus) & listed
    stated = diagonal & listed
    return [f"catalogue = every board the install page lists: {len(with_line)} of {len(listed)} have a setup line",
            f"ranker corpus = every map of lumilang-tools' corpus.json that is a listed board (by catalogue id): {len(with_line & on_corpus)} of {len(on_corpus)} have a setup line",
            f"with a diagonal = listed boards that state one: {len(with_line & stated)} of {len(stated)} have a setup line, {len(stated - with_line)} have none"]


def report_shares():
    import fingerprint_data
    fingerprint_data.ensure()
    served, diagonal = lines_today()
    corpus = json.loads((fingerprint_data.PACKAGE / "corpus.json").read_text())["candidates"]
    print("\nsetup-line share, by population:")
    print("\n".join("  " + line for line in line_shares(served, diagonal, [each["id"] for each in corpus])))


def report(manifest, results, audit_path, with_lines):
    report_counts(manifest, results)
    if audit_path:
        report_audit(results, audit_path)
    if with_lines:
        report_lines(results)
        report_shares()
    print("\nthe 12 pilot boards")
    print(say_table([[ident, describe(results[ident])] for ident in PILOT], ["board", "verdict"]))


# ---------------------------------------------------------------------------------------------- commands


def open_issue_problems(manifest):
    """Issues of exceptions and classes that gh does not report open."""
    wanted = sorted({row["issue"] for row in manifest["exceptions"]} | set(manifest["classes"].values()))
    problems = []
    for issue in wanted:
        done = subprocess.run(["gh", "issue", "view", issue.split("#")[1], "--json", "state", "-q", ".state"], cwd=ROOT, capture_output=True, text=True)
        state = done.stdout.strip() if done.returncode == 0 else "unreadable"
        if state != "OPEN":
            problems.append(f"{issue} is {state}")
    return problems


def wake_command(arguments):
    if arguments.command == "wake":
        for path in sorted((ROOT / "boards").glob("*.yml")):
            board = yaml.safe_load(path.read_text()) or {}
            target = wake_target_for(board) if board.get("id") else None
            if target:
                print("\n".join(wake_report_lines(board, target)))
    else:
        Path(arguments.path or ROOT / "panel/main/target_wake.h").write_text(wake_header_text())


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("generate", "diff", "report", "issues", "drives", "wake", "wake-header"))
    parser.add_argument("path", nargs="?", help="generate: where to write; diff: an earlier generated manifest; drives: the [bus, controller] list; wake-header: where to write")
    parser.add_argument("out", nargs="?", help="drives: where to write {\"drives\": {...}}")
    parser.add_argument("--audit-table", help="report: a drivable audit TSV to compare the display driver level with")
    parser.add_argument("--lines", action="store_true", help="report: also compare with the install page's lines (imports mksite)")
    arguments = parser.parse_args()
    if arguments.command in ("wake", "wake-header"):
        return wake_command(arguments)
    if arguments.command == "drives":
        if not (arguments.path and arguments.out):
            sys.exit("drives needs IN.json and OUT.json")
        with tempfile.TemporaryDirectory() as directory:
            table = driven_chips(Support(directory), json.loads(Path(arguments.path).read_text()))
        Path(arguments.out).write_text(json.dumps({"format": "firmware-drives", "v": 1, "drives": table}, indent=1, sort_keys=True) + "\n")
        return
    with tempfile.TemporaryDirectory() as directory:
        manifest, results = build(directory)
    if arguments.command == "generate":
        target = Path(arguments.path) if arguments.path else MANIFEST
        target.write_text(text_of(manifest))
        print(f"wrote {target}: {len(manifest['display']['rows'])} driver rows, {len(manifest['verdicts'])} boards")
    elif arguments.command == "diff":
        if not arguments.path:
            sys.exit("diff needs the earlier generated manifest")
        print("\n".join(differences(json.loads(Path(arguments.path).read_text()), manifest)))
    elif arguments.command == "issues":
        problems = open_issue_problems(manifest)
        sys.exit("\n".join(problems)) if problems else print("every exception and class issue is open")
    else:
        report(manifest, results, arguments.audit_table, arguments.lines)


if __name__ == "__main__":
    main()
