#!/usr/bin/env python3
"""@req HW-276. What the probe can confirm and a published panel image cannot drive the same way, image by image.

    python3 tools/probeimages.py check     fail on a difference components/board_io/probe_image_exceptions.yml does not name, and on an entry
                                           nothing needs any more
    python3 tools/probeimages.py list      every difference, one line per image

Read from the build and the code, no second list by hand: the images from plugin/targets.json and the CI source parts, each image's
switches from the sdkconfig fragments plugc.py hands it, the probe's from its own, both over components/board_io/Kconfig's defaults. A
switch the probe has on counts as something it can confirm unless UNTESTED says which call would confirm it and probe/main makes none.
Reading code only: nothing here ran on glass. Needs cc, PyYAML and the lumilang-tools and engine submodules; no board corpus.
"""
import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT / "plugin"), str(ROOT / "tools")]
import firmware_headers  # noqa: E402
import plugc  # noqa: E402

EXCEPTIONS = ROOT / "components/board_io/probe_image_exceptions.yml"
KCONFIG = ROOT / "components/board_io/Kconfig"
SETUP_FIELDS = ROOT / "lumilang-tools/packages/board-fingerprint/setup_fields.json"
PANEL_PARTS = ROOT / ".github/workflows-src/030-panel"
# Linked by the probe's Kconfig defaults, confirmed by none of its tests: the call in probe/main that would confirm the part.
UNTESTED = {
    r"BOARD_IO_MOTION\w*": r"board_io_motion",
    r"BOARD_IO_TOUCH_BAR": r"board_io_touch_bar",
    r"BOARD_IO_COPROCESSOR_LINK": r"board_io_coprocessor",
    r"BOARD_IO_AT_MODEM": r"board_io_at_modem",
    r"BOARD_IO_SHIFT_REGISTER": r"board_io_shift_register",
    r"BOARD_IO_EPD_POWER": r"board_io_epd_power",
    r"BOARD_IO_BUZZER": r"board_io_buzzer|board_io_tone",
    r"BOARD_IO_LED_STRIP": r"board_io_pixel_(?:start|show|set|open)",
    r"BOARD_IO_EPD_GREY4": r"grey_planes|\.grey\s*=",
}
NEEDS_BUS = {"BOARD_IO_DSI_PANEL_ID": "dsi", "BOARD_IO_ST7701_MIXED_BUS": "rgb"}   # parts of one bus: no difference on a chip whose probe draws none
CLOCKED = ("spi", "i80", "qspi")   # dsi takes its timing from the setup line on both sides; rgb: setting_keys
BUSES = ("spi", "i80", "qspi", "rgb", "dsi")
# The call that opens each display bus; a firmware drives a bus when its sources make the call.
BUS_OPENS = {"spi": r"board_io_spi_bus_open", "i80": r"board_io_i80_bus_open", "qspi": r"board_io_qspi_bus_open",
             "rgb": r"board_io_rgb_open|esp_lcd_new_rgb_panel", "dsi": r"board_io_dsi_open"}
CHIPS = ("ESP32", "ESP32-S3", "ESP32-C3", "ESP32-P4")
CHIP_ENUM = {"ESP32": "PL_CHIP_ESP32", "ESP32-S3": "PL_CHIP_S3", "ESP32-C3": "PL_CHIP_C3", "ESP32-P4": "PL_CHIP_P4"}
BUS_ENUM = {"spi": "PL_BUS_SPI", "i80": "PL_BUS_I80", "qspi": "PL_BUS_QSPI", "rgb": "PL_BUS_RGB", "dsi": "PL_BUS_DSI"}
EXCEPTION_FIELDS = {"id", "keys", "images", "issue", "why", "person"}


def read(relative):
    return (ROOT / relative).read_text()


def without_comments(text):
    """C text without its comments, strings kept: a name a comment mentions is no use of it."""
    return re.sub(r'("(?:\\.|[^"\\])*")|/\*.*?\*/|//[^\n]*', lambda match: match.group(1) or " ", text, flags=re.S)


def sources(folder):
    return "\n".join(without_comments(path.read_text()) for path in sorted((ROOT / folder).glob("*.[ch]")))


# ---------------------------------------------------------------------------------------------- the two firmwares' sources (py reads them too)


def read_sources(root=ROOT):
    """{firmware: text} of the display sources whose calls say what each firmware drives."""
    probe = "\n".join(path.read_text() for path in sorted((root / "probe/main").glob("*.c")))
    panel = "\n".join([(root / "panel/main" / name).read_text() for name in ("panel_display.c", "panel_xpt2046.c")]
                      + [(root / "components/board_io/board_io_screen.c").read_text()])
    return {"panel": panel, "probe": probe}


def carried_buses(source):
    return {bus for bus, call in BUS_OPENS.items() if re.search(call, source)}


def probe_gate():
    """{(chip, bus): bool} from pl_bus_probe_draws compiled out of probe/main/logic.c; a bus the probe's enum lacks is False."""
    cases = "".join(f'printf("%s %s %d\\n", "{chip}", "{bus}", pl_bus_probe_draws({BUS_ENUM[bus]}, {CHIP_ENUM[chip]}));'
                    for chip in CHIPS for bus in BUS_ENUM)
    program = f'#include <stdio.h>\n#include "logic.h"\nint main(void) {{ {cases} return 0; }}\n'
    firmware_headers.write(["probe"])
    with tempfile.TemporaryDirectory() as directory:
        Path(directory, "gate.c").write_text(program)
        subprocess.run(["cc", f"-I{ROOT / 'probe/main'}", f"-I{ROOT / 'components/board_fp/include'}", f"-I{ROOT / 'components/board_io/include'}", "-o", f"{directory}/gate", f"{directory}/gate.c",
                        str(ROOT / "probe/main/logic.c"), str(ROOT / "components/board_fp/bfp_core.c"), "-lm"], check=True)
        answer = subprocess.run([f"{directory}/gate"], capture_output=True, text=True, check=True).stdout.split("\n")
    gate = {(chip, bus): False for chip in CHIPS for bus in BUSES}
    for line in filter(None, answer):
        chip, bus, value = line.split()
        gate[(chip, bus)] = value == "1"
    return gate


# ---------------------------------------------------------------------------------------------- the switches of an image


def kconfig_defaults(text):
    """{switch: (default, [switches it depends on])} of board_io's bool switches; a switch computed from others is left out."""
    switches = {}
    for block in re.split(r"^\s*config ", text, flags=re.M)[1:]:
        name = block.split()[0]
        default = re.search(r"^\s*default (\S+)(.*)$", block, re.M)
        if default and default.group(2).strip():
            continue
        if not default or default.group(1) not in ("y", "n") or not re.search(r'^\s*bool "', block, re.M):
            sys.exit(f"probeimages: Kconfig's {name} is no plain switch with a y or n default, and this check reads only those")
        switches[name] = (default.group(1) == "y", re.findall(r"^\s*depends on (\w+)\s*$", block, re.M))
    return switches


def fragment_values(folder, names, chip):
    """{CONFIG_ name: value} of the fragments in ESP-IDF's order: each file, then its `.<chip>` twin where one exists; the last one wins."""
    values = {}
    for name in names:
        if not (folder / name).is_file():
            sys.exit(f"probeimages: {folder.name}/{name} is named by a build and missing")
        for path in (folder / name, folder / f"{name}.{chip}"):
            for line in path.read_text().splitlines() if path.is_file() else ():
                off = re.fullmatch(r"# CONFIG_(\w+) is not set", line.strip())
                on = re.fullmatch(r"CONFIG_(\w+)=(.*)", line.strip())
                if off or on:
                    values[(off or on).group(1)] = "n" if off else on.group(2)
    return values


def switched_on(defaults, values):
    """The board_io switches on in a build with these fragment values."""
    def is_on(name):
        default, needs = defaults[name]
        return values.get(name, "y" if default else "n") == "y" and all(is_on(need) for need in needs)
    return {name for name in defaults if is_on(name)}


def published_images():
    """{image: {chip, psram_modes, values}}: every published class and each experimental twin CI builds of one."""
    targets = json.loads(read("plugin/targets.json"))["targets"]
    twins = set(re.findall(r"\( exp_image (\S+)", "".join(path.read_text() for path in sorted(PANEL_PARTS.glob("*.part")))))
    if not twins:
        sys.exit("probeimages: no exp_image call in .github/workflows-src/030-panel: the experimental images are read from there")
    images = {}
    for name, record in sorted(targets.items()):
        for twin in (False, True) if record.get("publish") else ():
            if twin and name not in twins:
                continue
            environment = {plugc.EXPERIMENTAL_ENV: "1"} if twin else {}
            fragments = plugc.sdk_selection(record, environment, "")[3]
            fragments = [each for each in fragments if each != f"sdkconfig.defaults.{record['chip']}"]   # fragment_values adds the twins itself
            fragments += plugc.extra_fragments(record, environment, "")
            images[name + (plugc.EXPERIMENTAL_SUFFIX if twin else "")] = {
                "chip": record["chip"], "psram_modes": record["psram_modes"], "values": fragment_values(ROOT / "panel", fragments, record["chip"])}
    return images


# ---------------------------------------------------------------------------------------------- the differences


def chip_name(target):
    """The probe gate's name of a build target: esp32s3 is ESP32-S3."""
    return "ESP32" + (f"-{target[5:].upper()}" if target[5:] else "")


def confirmed(switch, probe_source):
    """Whether a part the probe links is one a probe test can call working."""
    call = next((call for pattern, call in UNTESTED.items() if re.fullmatch(pattern, switch)), None)
    return call is None or bool(re.search(call, probe_source))


def switch_keys(defaults, chip, image_on, probe_source, gate):
    def reachable(name):
        return name not in NEEDS_BUS or gate[(chip_name(chip), NEEDS_BUS[name])]
    probe_on = switched_on(defaults, fragment_values(ROOT / "probe", ["sdkconfig.defaults"], chip))
    return {f"switch:{name}" for name in probe_on - image_on if reachable(name) and confirmed(name, probe_source)}


def bus_keys(chip, gate, panel_source):
    """The display buses the probe draws on this chip and the panel's sources never open."""
    name = chip_name(chip)
    return {f"bus:{bus}" for bus in BUSES if gate[(name, bus)] and bus not in carried_buses(panel_source)}


def setting_keys(chip, gate, probe_source, values):
    """The settings the probe draws a picture at and the panel does not: clock and drive must come from one board_io name on both sides (the
    panel sets no drive, so its pads keep the reset strength board_io_pad_default() names),
    an rgb picture from the map's own timing, and its DMA restart from the build setting the panel has."""
    drawn = {bus for bus in BUSES if gate[(chip_name(chip), bus)]}
    keys = set()
    if "gpio_set_drive_capability(" in probe_source and not re.search(r"gpio_set_drive_capability\([^;]*\bboard_io_pad_default\(", probe_source):
        keys.add("drive:display")   # gpio_reset_pin() keeps a pin's drive, so one the wiring tests weakened draws weakly
    if not re.search(r"\bboard_io_screen_open\(", probe_source):
        keys |= {f"clock:{bus}" for bus in drawn & set(CLOCKED) if not re.search(rf"\bpclk_hz\s*=\s*BOARD_IO_{bus.upper()}_PCLK_HZ\b", probe_source)}
    if "rgb" in drawn and re.search(r"(?<!pl_rgb_timing_src_t )\bpl_rgb_timing\(", probe_source):
        keys.add("timing:rgb")
    restart = "LCD_RGB_RESTART_IN_VSYNC"
    if "rgb" in drawn and fragment_values(ROOT / "probe", ["sdkconfig.defaults"], chip).get(restart) == "y" and values.get(restart) != "y":
        keys.add("restart:rgb")
    return keys


def frame_keys(record, probe_source, panel_display):
    """The e-paper frame: PSRAM alone in the panel, any memory in the probe. An image without PSRAM, or one that also serves boards without."""
    panel = re.search(r"b1 = heap_caps_aligned_alloc\(4, buffer_bytes \+ packed, ([^)]+)\)", panel_display)
    probe = re.search(r"\*frame = heap_caps_malloc\(bytes, ([^)]+)\)", probe_source)
    if not panel or not probe:
        sys.exit("probeimages: the e-paper frame's allocation moved in panel_display.c or probe/main/display.c; this check no longer finds it")
    needs_psram = "MALLOC_CAP_SPIRAM" in panel.group(1) and "MALLOC_CAP_SPIRAM" not in probe.group(1)
    return {"memory:epaper-frame"} if needs_psram and (record["values"].get("SPIRAM") != "y" or "none" in record["psram_modes"]) else set()


def key_differences(probe_source, fields):
    """Setup-line keys the probe's map takes and the panel's table lacks, and a touch bus of its own the probe opens and no key states."""
    table = re.search(r"\} LAMP_KEYS\[\] = \{(.*?)\n\};", probe_source, re.S)
    if not table:
        sys.exit("probeimages: probe/main has no LAMP_KEYS table; this check reads the map's keys there")
    keys = set(re.findall(r'^\s*\{"(\w+)"', table.group(1), re.M)) | {"ctrl", "bus", "pwr", "rgb"}
    found = {f"key:{key}" for key in keys - fields}
    own_bus = re.search(r'"sck"\)\s*\?\s*probe_pin_number\(value, &job->clock\)', probe_source)
    return found | ({"touch-bus:own-spi-pins"} if own_bus and not {"tsck", "tmosi"} <= fields else set())


def differences(state=None):
    """{(key, image)} for every published image."""
    state = state or gather()
    found = set()
    for image, record in state["images"].items():
        chip, values = record["chip"], record["values"]
        keys = switch_keys(state["defaults"], chip, switched_on(state["defaults"], values), state["probe"], state["gate"]) \
            | bus_keys(chip, state["gate"], state["panel"]) | setting_keys(chip, state["gate"], state["probe"], values) \
            | frame_keys(record, state["probe"], state["panel_display"]) | key_differences(state["probe"], state["fields"])
        found |= {(key, image) for key in keys}
    return found


def gather():
    return {"images": published_images(), "defaults": kconfig_defaults(KCONFIG.read_text()), "gate": probe_gate(),
            "probe": sources("probe/main"), "panel": without_comments(read_sources()["panel"]), "panel_display": without_comments(read("panel/main/panel_display.c")),
            "fields": {field["key"] for field in json.loads(SETUP_FIELDS.read_text())["fields"]}}


# ---------------------------------------------------------------------------------------------- the exceptions


def load_exceptions(text=None):
    return yaml.safe_load(text if text is not None else EXCEPTIONS.read_text())["exceptions"]


def named_images(entry, images):
    """The images an entry covers: a list, `all`, or `proven` (all but the experimental twins)."""
    if entry["images"] == "all":
        return list(images)
    return [image for image in images if not image.endswith(plugc.EXPERIMENTAL_SUFFIX)] if entry["images"] == "proven" else entry["images"]


def shape_problems(entry):
    label = f"exception {entry.get('id')}"
    problems = [f"{label} has unknown fields {sorted(set(entry) - EXCEPTION_FIELDS)}"] if set(entry) - EXCEPTION_FIELDS else []
    if not re.fullmatch(r"lumilang-firmware#\d+", str(entry.get("issue", ""))) and entry.get("person") != "nothing":
        problems.append(f"{label} names no lumilang-firmware issue")
    if not entry.get("why") or not entry.get("person"):
        problems.append(f"{label} lacks its reason (why) or what the person meets (person)")
    return problems


def judge(found, exceptions, images):
    """[problem]: a difference no entry names, an entry's key or image that differs no more, an entry that lacks its issue, reason or words."""
    problems, named = [], set()
    for entry in exceptions:
        covered = {(key, image) for key in entry["keys"] for image in named_images(entry, images)}
        problems += shape_problems(entry)
        problems += [f"exception {entry.get('id')} names {key} on {image}, which differs no more: remove it"
                     for key, image in sorted(covered - found)]
        named |= covered
    return problems + [f"the probe can confirm {key} and the image {image} does not drive it the same way: fix it, or name it in "
                       f"{EXCEPTIONS.relative_to(ROOT)} with an issue" for key, image in sorted(found - named)]


def command_check():
    state = gather()
    found = differences(state)
    problems = judge(found, load_exceptions(), sorted(state["images"]))
    for problem in problems:
        print("probeimages:", problem)
    if not problems:
        print(f"probeimages ok: {len(state['images'])} images, {len(found)} known differences, each named with its issue")
    return 1 if problems else 0


def command_list():
    state = gather()
    images = sorted(state["images"])
    owner = {(key, image): f"{entry['id']} {entry.get('issue', 'nothing to meet')}"
             for entry in load_exceptions() for key in entry["keys"] for image in named_images(entry, images)}
    for key, image in sorted(differences(state), key=lambda each: each[::-1]):
        print(f"{image:22} {key:42} {owner.get((key, image), 'NOT NAMED')}")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=["check", "list"])
    sys.exit({"check": command_check, "list": command_list}[parser.parse_args().command]())


if __name__ == "__main__":
    main()
