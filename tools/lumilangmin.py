#!/usr/bin/env python3
"""lumilangmin - LumiLang-minimal: what the LumiLang engine and the LVGL it needs cost alone, per chip. @req MEA-22

    python3 tools/lumilangmin.py measure [--chip esp32c3 esp32s3] [--arm shipped size ha] [--link-only] [--out FILE] [--details FILE] [--picture DIR]
    python3 tools/lumilangmin.py parts [--chip esp32c3]      what each part costs: the minimal image with that part alone kept
    python3 tools/lumilangmin.py check [--pictures DIR]      [host] lumilang/test_minimal.py: the minimal engine draws the document as the
                                                          full engine does; DIR holds pictures of measure --picture to hold to it too
    python3 tools/lumilangmin.py selftest

The image is lumilang/minimal: the engine with every optional part out (LUMILANG_MINIMAL, lumilang/engine/lumilang_parts.h), LVGL
with every capability off and no face of its own, and a program that holds a stub display and the document
lumilang/minimal/minimal.lumi.json (two labels, two buttons) in flash. Nothing of the panel firmware is linked or counted.

`measure` builds it three times per chip: with the optimisation the chip's shipped image sets (`shipped`: esp32c3-4mb -Os,
esp32s3-4mb -O2 with lumilang.c's cold code -Os), with -Os (`size`), and as the Home Assistant cards build (`ha`: the shipped
optimisation with the parts HOME_ASSISTANT_CARDS keeps), and prints four records per chip:

  minimal_flash       LumiLang + LVGL flash [chip link], shipped optimisation: code, read-only data and initialised data of
                      LumiLang's and LVGL's objects in the linked image (tools/lumilangcensus.py, tools/lvglcensus.py)
  minimal_flash_size  the same at -Os
  minimal_flash_ha    the same for the Home Assistant cards build
  minimal_ram         RAM the document needs [QEMU, 480x480]: LumiLang's and LVGL's .bss and .data in the map (the pool's
                      own block left out), plus the LVGL pool's peak, plus the peak of the heap LumiLang takes

Parts of each record name the split. The heap is the fall of the free heap (heap_caps, lowest level since boot) below
its level before lv_init(), less the pool's block: the program allocates nothing itself and runs one task, so every byte
is LumiLang's or LVGL's. The program's own static RAM (its band buffer) and the task's stack are in --details, not in a
record. Figures are deterministic for one checkout path: a link map, and QEMU with -icount. Another path moves the flash
by tens of bytes (file names in assert strings: 56 B between a lab's /workspace and CI's runner), so figures are compared
within CI's size report, or within one lab.

`measure --link-only` links and reads the map, with no QEMU run: the flash records alone. A pull request's esp32c3 and esp32s3
panel legs use it (`--chip <leg's chip> --arm shipped`); push, the scheduled run, a pull request touching lumilang/minimal/
and the run-perf-gates label measure in full.
"""
import argparse
import glob
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import threading
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import sizerecords  # noqa: E402

PROJECT = ROOT / "lumilang" / "minimal"
SCHEMA = 1
# The fragments the shipped image of the class reads (plugin/targets.json), then the program's own.
CHIPS = {
    "esp32c3": {"fragments": ["panel/sdkconfig.defaults", "panel/sdkconfig.esp32c3-4mb"],
                "qemu": ("qemu-riscv32", "qemu-system-riscv32", ["-M", "esp32c3"])},
    # sdkconfig.psram sets the class's -O2; the program links no PSRAM driver, so the engine runs from internal RAM on both chips
    "esp32s3": {"fragments": ["panel/sdkconfig.defaults", "panel/sdkconfig.psram", "panel/sdkconfig.esp32s3-4mb"],
                "qemu": ("qemu-xtensa", "qemu-system-xtensa", ["-M", "esp32s3", "-m", "8M"])},
}
ARMS = {"shipped": [], "size": ["lumilang/minimal/sdkconfig.size"], "perf": ["lumilang/minimal/sdkconfig.perf"], "ha": []}
MINIMAL_PARTS = {"LUMILANG_PARTS": "LUMILANG_MINIMAL=1", "PANEL_FILL": "0", "PANEL_SHADOW": "0", "PANEL_EPAPER": "0"}
# The parts every lumilang/examples/ha_widgets* variant needs to draw as the full engine does [host, still and after a tap and a drag].
HOME_ASSISTANT_CARDS = {"LUMILANG_PARTS": "LUMILANG_MINIMAL=1 LUMILANG_SHAPES=1 LUMILANG_LINES=0 LUMILANG_SHAPE_TEXT=0 LUMILANG_IMAGES=1 LUMILANG_DRAG=1 "
                                          "LUMILANG_DRAG_POLAR=0 LUMILANG_DRAG_FLING=0 LUMILANG_DRAG_SPRING=0 LUMILANG_DRAG_THRESHOLD=0 LUMILANG_DRAG_EASE=0 "
                                          "LUMILANG_TIMED=1 LUMILANG_EASE=1 LUMILANG_FACE_NUMERAL_44=1 LUMILANG_FACE_MONTSERRAT_14=0 LUMILANG_FACE_TITLE_22=1 "
                                          "LUMILANG_FACE_BODY_17=1 LUMILANG_FACE_LABEL_14=1 LUMILANG_SCROLL=1 LUMILANG_GRID=1 LUMILANG_DOC_LAYERS=1 LUMILANG_COMPONENTS=1",
                        "PANEL_FILL": "1"}
ARM_PARTS = {"ha": HOME_ASSISTANT_CARDS}   # an arm that keeps parts: the shipped optimisation, its own parts
# Each part `parts` keeps alone in the minimal image: its name, the environment that keeps it, the LVGL fragment it needs.
PART_ARMS = {
    "shapes, lines, polygons, paths, flows, routes, 3D scenes": {"LUMILANG_PARTS": "LUMILANG_MINIMAL=1 LUMILANG_SHAPES=1"},
    "shapes without 3D scenes": {"LUMILANG_PARTS": "LUMILANG_MINIMAL=1 LUMILANG_SHAPES=1 LUMILANG_SCENE3D=0"},
    "slider, bar, arc, toggle, and drag, which they need": {"LUMILANG_PARTS": "LUMILANG_MINIMAL=1 LUMILANG_CONTROLS=1 LUMILANG_DRAG=1"},
    "input and the keyboard": {"LUMILANG_PARTS": "LUMILANG_MINIMAL=1 LUMILANG_TEXT_INPUT=1"},
    "image": {"LUMILANG_PARTS": "LUMILANG_MINIMAL=1 LUMILANG_IMAGES=1"},
    "drag": {"LUMILANG_PARTS": "LUMILANG_MINIMAL=1 LUMILANG_DRAG=1"},
    "the six text faces, the icon faces and LVGL's fallback face": {"LUMILANG_PARTS": "LUMILANG_MINIMAL=1 LUMILANG_FACES=1", "faces": True},
    "fills: a `gradient-to` ramp": {"PANEL_FILL": "1"},
    "fills: ramps and their keys (a middle stop, dither)": {"PANEL_FILL": "1", "LUMILANG_PARTS": "LUMILANG_MINIMAL=1 LUMILANG_FILL_KEYS=1"},
    "fills: ramps, the conic ramp and patterns": {"PANEL_FILL": "2"},
    "shadows": {"PANEL_SHADOW": "1"},
    "e-paper classes and faces": {"PANEL_EPAPER": "1"},
}
FACE = re.compile(r"^(hearth|icons_regular|icons_fill|mono_d)_\w+\.c$")
RAM_SECTION = re.compile(r"^\.(s?bss|s?data|dram|noinit|rtc)|^COMMON$")
STEP = re.compile(r"^@@MINIMAL (\{.*\})\s*$")
ROW = re.compile(r"^@@ROW (\d+) (\d+)((?: [0-9a-f]+\*\d+)+)\s*$")


class Refused(Exception):
    pass


def idf(script, environment=None, log=None):
    """One bash line under ESP-IDF's environment; its output goes to `log`."""
    command = ["bash", "-c", f"source $IDF_PATH/export.sh >/dev/null 2>&1 && {script}"]
    with open(log, "a") if log else open(os.devnull, "w") as sink:
        return subprocess.run(command, env=dict(os.environ, **(environment or {})), stdout=sink, stderr=subprocess.STDOUT).returncode


def build(chip, arm, parts=None, name=None, faces=False, engine="minimal"):
    """The image of `chip` at `arm`, linked from clean settings; `parts` is the environment that names the engine's parts,
    and engine "full" keeps every part and LVGL's faces, as a shipped image's engine is built."""
    if engine != "minimal" and arm in ARM_PARTS:
        raise Refused(f"the {arm} arm keeps parts of the minimal engine: the full engine has every part")
    environment = dict(MINIMAL_PARTS, **(parts or ARM_PARTS.get(arm) or {})) if engine == "minimal" else {}
    lean = not faces and engine == "minimal"
    fragments = (CHIPS[chip]["fragments"] + ["lumilang/minimal/sdkconfig.minimal"]
                 + ["lumilang/minimal/sdkconfig.parts-off"] * lean + ARMS[arm])
    tree = PROJECT / f"build.{name or f'{chip}.{arm}'}"
    log = PROJECT / f"build.{name or f'{chip}.{arm}'}.log"
    log.unlink(missing_ok=True)
    (tree / "sdkconfig").unlink(missing_ok=True)   # a set's sdkconfig is made again from its fragments (MEA-1)
    common = (f"-B {tree} -D SDKCONFIG={tree}/sdkconfig "
              f"-D 'SDKCONFIG_DEFAULTS={';'.join(str(ROOT / fragment) for fragment in fragments)}'")
    script = f"cd {PROJECT} && idf.py {common} set-target {chip} && idf.py {common} build"
    if idf(script, environment, log):
        raise Refused(f"{chip} {arm} did not build: {log}")
    return tree


def optimisation(tree):
    """How the image was compiled, from its sdkconfig and what lumilang's CMakeLists does with it."""
    text = (tree / "sdkconfig").read_text()
    if "CONFIG_COMPILER_OPTIMIZATION_SIZE=y" in text:
        return "-Os"
    if "CONFIG_COMPILER_OPTIMIZATION_PERF=y" in text:
        return "-O2, lumilang.c -Os outside its hot parts (LUMILANG_LEAN)"
    return "unknown"


def flash(tree):
    """{"lumilang_code", "lumilang_data", "lumilang_faces", "lvgl_code", "lvgl_data", "lvgl_faces"} of one linked image."""
    import lumilangcensus
    import lvglcensus
    lumilang, lumilang_code = lumilangcensus.measure(tree, lumilangcensus.LUMILANG, split=True)
    modules = lvglcensus.measure(tree)
    lumilang_faces = sum(size for part, size in lumilang.items() if FACE.match(part))
    lvgl_faces = sum(row["flash"] for name, row in modules.items() if name.startswith("font-") and name != "font-engine")
    lvgl_code = sum(row["code"] for row in modules.values())
    return {"lumilang_code": sum(lumilang_code.values()), "lumilang_data": sum(lumilang.values()) - sum(lumilang_code.values()) - lumilang_faces,
            "lumilang_faces": lumilang_faces, "lvgl_code": lvgl_code,
            "lvgl_data": sum(row["flash"] for row in modules.values()) - lvgl_code - lvgl_faces, "lvgl_faces": lvgl_faces}


def static_ram(tree):
    """{"lumilang", "lvgl", "pool_block", "program"}: .bss and .data per owner from the map; the pool's block is LVGL's static array where it has one."""
    import lumilangcensus
    import lvglcensus
    linked, _ = lvglcensus.map_sections((tree / "panel.map").read_text(errors="replace"))
    pool_bytes = int(re.search(r"^CONFIG_PANEL_LVGL_POOL_SIZE=(\d+)", (tree / "sdkconfig").read_text(), re.M).group(1))
    found = {"lumilang": 0, "lvgl": 0, "pool_block": 0, "program": 0}
    for where, sections in linked.items():
        owner = ("lumilang" if lumilangcensus.ENGINE_ARCHIVE.search(where) else "lvgl" if lvglcensus.is_lvgl(where)
                 else "program" if "libmain.a(" in where else None)
        for section, (size, in_flash) in sections.items():
            if not owner or not RAM_SECTION.match(section) or (in_flash and not section.startswith((".data", ".sdata"))):
                continue
            if owner == "lvgl" and size >= pool_bytes:
                found["pool_block"] += size
            else:
                found[owner] += size
    return found


def qemu_binary(chip):
    folder, binary, _ = CHIPS[chip]["qemu"]
    roots = (os.environ.get("IDF_TOOLS_PATH", os.path.expanduser("~/.espressif")), "/opt/esp")
    found = sorted(path for root in roots for path in glob.glob(f"{root}/tools/{folder}/*/qemu/bin/{binary}"))
    if not found:
        raise Refused(f"no {binary} (idf_tools.py install {folder})")
    return found[-1]


def boot(chip, tree, timeout=180):
    """(the steps the program printed, {(x, y): RGB565}) of one boot under QEMU with -icount."""
    image = tree / "flash.bin"
    if idf(f"cd {tree} && python -m esptool --chip {chip} merge-bin --fill-flash-size 4MB -o {image} @flash_args"):
        raise Refused(f"{tree}: esptool could not merge the image")
    command = [qemu_binary(chip), "-nographic", *CHIPS[chip]["qemu"][2], "-icount", "shift=3,sleep=off",
               "-drive", f"file={image},if=mtd,format=raw", "-serial", "mon:stdio"]
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, text=True, errors="replace")
    steps, rows, lines = {}, {}, []
    timer = threading.Timer(timeout, process.kill)
    timer.start()
    try:
        for line in process.stdout:
            lines.append(line)
            step = STEP.match(line)
            row = ROW.match(line)
            if step:
                record = json.loads(step.group(1))
                steps[record["step"]] = record
                if record["step"] == "done":
                    break
            elif row:
                rows[int(row.group(1))] = row_pixels(int(row.group(2)), row.group(3))
            elif re.search(r"Guru Meditation|abort\(\) was called|Backtrace:", line):
                break
    finally:
        timer.cancel()
        process.kill()
        process.wait()
    image.unlink(missing_ok=True)
    if "done" not in steps or "refused" in steps:
        raise Refused(f"{tree.name}: the program did not finish under QEMU:\n" + "".join(lines[-12:]))
    return steps, rows


def row_pixels(first, runs):
    pixels = [0] * first
    for run in runs.split():
        colour, count = run.split("*")
        pixels += [int(colour, 16)] * int(count)
    return pixels


def ram(tree, steps):
    """The RAM records' parts: static per owner, the pool's peak, and the heap LumiLang took at its peak, inside and outside."""
    static = static_ram(tree)
    last = steps["tap"]
    block = steps["pool"]["internal_block"] + steps["pool"]["external_block"]
    heap_internal = last["internal_peak"] - steps["pool"]["internal_block"]
    heap_external = last["external_peak"] - steps["pool"]["external_block"]
    return {"lumilang_static": static["lumilang"], "lvgl_static": static["lvgl"], "pool_peak": last["pool_peak"],
            "lumilang_heap_internal": heap_internal, "lumilang_heap_external": heap_external,
            "pool_block": static["pool_block"] + block, "program_static": static["program"],
            "stack_used": steps["init"]["stack_free_lowest"] - last["stack_free_lowest"]}


def measure_chip(chip, arms, picture=None, engine="minimal", link_only=False):
    """{arm: {"optimisation", "flash", "ram", "steps"}} of one chip; link_only: {arm: {"optimisation", "flash"}}, nothing booted."""
    found = {}
    for arm in arms:
        tree = build(chip, arm, engine=engine)
        if link_only:
            found[arm] = {"optimisation": optimisation(tree), "flash": flash(tree)}
            shutil.rmtree(tree)
            continue
        steps, rows = boot(chip, tree)
        found[arm] = {"optimisation": optimisation(tree), "flash": flash(tree), "ram": ram(tree, steps),
                      "steps": {name: {key: step[key] for key in ("instructions", "hash") if key in step}
                                for name, step in steps.items() if name in ("build", "draw", "patch", "press", "tap")}}
        if picture:
            Path(picture).mkdir(parents=True, exist_ok=True)
            write_png(Path(picture) / f"minimal-{chip}-{arm}-qemu.png", rows)
        found[arm]["picture_rows"] = len(rows)
        shutil.rmtree(tree)
    return found


RAM_PARTS = (("lumilang_static", "LumiLang static"), ("lvgl_static", "LVGL static, pool block left out"), ("pool_peak", "LVGL pool peak"),
             ("lumilang_heap_internal", "LumiLang heap peak, internal"), ("lumilang_heap_external", "LumiLang heap peak, PSRAM"))
FLASH_PARTS = (("lumilang_code", "LumiLang code"), ("lumilang_data", "LumiLang data"), ("lumilang_faces", "LumiLang faces"),
               ("lvgl_code", "LVGL code"), ("lvgl_data", "LVGL data"), ("lvgl_faces", "LVGL faces"))


def records_of(chip, found):
    """The three records of one chip and their parts; the RAM record is the shipped arm's, absent from a link-only measure."""
    rows = []
    for metric, arm in (("minimal_flash", "shipped"), ("minimal_flash_size", "size"), ("minimal_flash_ha", "ha")):
        if arm in found:
            rows += sizerecords.part_records(chip, metric, {title: found[arm]["flash"][key] for key, title in FLASH_PARTS})
    for metric, arm in (("minimal_ram", "shipped"), ("minimal_ram_size", "size")):
        if "ram" in found.get(arm, {}):
            rows += sizerecords.part_records(chip, metric, {title: found[arm]["ram"][key] for key, title in RAM_PARTS})
    return rows


def write_png(path, rows):
    """An 8-bit RGB PNG of {y: [RGB565]}."""
    height = max(rows) + 1 if rows else 0
    width = max((len(row) for row in rows.values()), default=0)
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        for colour in (rows.get(y) or []) + [0] * (width - len(rows.get(y) or [])):
            red, green, blue = colour >> 11 & 31, colour >> 5 & 63, colour & 31
            raw += bytes((red << 3 | red >> 2, green << 2 | green >> 4, blue << 3 | blue >> 2))

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                           + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


def headline(records):
    return [row for row in records if "part" not in row and row["metric"] in ("minimal_flash", "minimal_flash_size", "minimal_flash_ha", "minimal_ram")]


def command_measure(arguments):
    if arguments.link_only and arguments.picture:
        raise Refused("--link-only boots nothing, so it draws no picture")
    records, details = [], {}
    arms = [arm for arm in arguments.arm if arguments.engine == "minimal" or arm not in ARM_PARTS]   # the full engine keeps every part
    for chip in arguments.chip:
        details[chip] = measure_chip(chip, arms, arguments.picture, arguments.engine, arguments.link_only)
        records += records_of(chip, details[chip])
    if arguments.out and arguments.engine != "minimal":
        raise Refused("--out is the minimal engine's records: the full engine's figures go to --details")
    if arguments.out:
        Path(arguments.out).parent.mkdir(parents=True, exist_ok=True)
        Path(arguments.out).write_text(json.dumps({"schema": SCHEMA, "measured": [], "minimal": sizerecords.order(records)}, indent=0))
    if arguments.details:
        Path(arguments.details).write_text(json.dumps(details, indent=1, sort_keys=True))
    print(sizerecords.render(headline(records) if not arguments.all else records, arguments.format))
    return 0


def command_parts(arguments):
    """Each part's flash: the minimal image with that part alone kept, less the minimal image [chip link, -Os]."""
    rows = []
    for chip in arguments.chip:
        floor = flash(build(chip, "size", name=f"{chip}.floor"))
        floor_total = sum(floor.values())
        rows.append(sizerecords.record(chip, "minimal_flash_size", floor_total))
        for title, environment in PART_ARMS.items():
            environment = dict(environment)
            tree = build(chip, "size", parts=environment, name=f"{chip}.part", faces=bool(environment.pop("faces", False)))
            rows.append(sizerecords.record(chip, "minimal_flash_size", sum(flash(tree).values()), part="with " + title, base=floor_total))
            shutil.rmtree(tree)
        shutil.rmtree(PROJECT / f"build.{chip}.floor")
    if arguments.out:
        Path(arguments.out).write_text(json.dumps(rows, indent=1))
    print(sizerecords.render(rows, arguments.format))
    return 0


def command_check(arguments):
    """[host] lumilang/test_minimal.py: the minimal engine's pixels held to the full engine's, and with --pictures the ones QEMU drew."""
    command = [sys.executable, str(ROOT / "lumilang" / "test_minimal.py")] + (["--pictures", arguments.pictures] if arguments.pictures else [])
    return subprocess.run(command).returncode


def selftest():
    found = {"shipped": {"flash": {"lumilang_code": 100, "lumilang_data": 20, "lumilang_faces": 7, "lvgl_code": 50, "lvgl_data": 5, "lvgl_faces": 0},
                         "ram": {"lumilang_static": 10, "lvgl_static": 20, "pool_peak": 30, "lumilang_heap_internal": 40, "lumilang_heap_external": 0}},
             "size": {"flash": {"lumilang_code": 90, "lumilang_data": 20, "lumilang_faces": 7, "lvgl_code": 40, "lvgl_data": 5, "lvgl_faces": 0},
                      "ram": {"lumilang_static": 10, "lvgl_static": 20, "pool_peak": 30, "lumilang_heap_internal": 41, "lumilang_heap_external": 0}}}
    totals = {row["metric"]: row["head"] for row in headline(records_of("esp32c3", found))}
    linked = {"shipped": {"flash": found["shipped"]["flash"]}, "ha": {"flash": dict(found["shipped"]["flash"], lumilang_code=300)}}
    link_only = {row["metric"]: row["head"] for row in headline(records_of("esp32c3", linked))}
    header = (ROOT / "lumilang" / "engine" / "lumilang_parts.h").read_text()
    flags = set(re.findall(r"^#ifndef (LUMILANG_[A-Z0-9_]+)$", header, re.M))
    named = [word.split("=")[0] for word in HOME_ASSISTANT_CARDS["LUMILANG_PARTS"].split()]
    rows = {1: row_pixels(2, " f800*2 1f*1")}
    cases = [
        ("the three records are the sums of their parts", totals == {"minimal_flash": 182, "minimal_flash_size": 162, "minimal_ram": 100}),
        ("a link-only measure is the shipped flash record and the ha arm's", link_only == {"minimal_flash": 182, "minimal_flash_ha": 382}),
        ("every part the ha arm names is a flag of lumilang_parts.h", bool(named) and set(named) <= flags),
        ("a row of runs is its pixels, from its first column", rows[1] == [0, 0, 0xF800, 0xF800, 0x1F]),
        ("a .bss section is RAM, a .rodata one is not", bool(RAM_SECTION.match(".bss.s_tree")) and not RAM_SECTION.match(".rodata.CHAIN")),
        ("a face is told from the engine's code", bool(FACE.match("hearth_caption_12.c")) and not FACE.match("lumilang_fonts.c")),
    ]
    for title, passed in cases:
        print(f"{'ok  ' if passed else 'FAIL'} {title}")
    return 0 if all(passed for _, passed in cases) else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    measure = commands.add_parser("measure")
    measure.add_argument("--chip", nargs="+", choices=sorted(CHIPS), default=sorted(CHIPS))
    measure.add_argument("--arm", nargs="+", choices=sorted(ARMS), default=["shipped", "size", "ha"],
                         help="perf (-O2 on a chip that ships -Os) has no record: its figures are in --details; ha is the Home Assistant cards build")
    measure.add_argument("--out", help="the records, for the size report")
    measure.add_argument("--details", help="every figure of every arm, as JSON")
    measure.add_argument("--picture", help="a directory for the picture QEMU drew, per chip and arm")
    measure.add_argument("--all", action="store_true", help="print the parts of each record too")
    measure.add_argument("--link-only", action="store_true", help="link and read the map only: the flash records, no QEMU run")
    measure.add_argument("--engine", choices=("minimal", "full"), default="minimal",
                         help="full: the engine with every part, in the same program, to set the minimal one against")
    sizerecords.add_format(measure)
    parts = commands.add_parser("parts")
    parts.add_argument("--chip", nargs="+", choices=sorted(CHIPS), default=["esp32c3"])
    parts.add_argument("--out")
    sizerecords.add_format(parts)
    check = commands.add_parser("check")
    check.add_argument("--pictures", help="a directory of measure --picture PNGs, each held to the full engine's host render")
    commands.add_parser("selftest")
    arguments = parser.parse_args()
    try:
        if arguments.command == "selftest":
            return selftest()
        return {"measure": command_measure, "parts": command_parts, "check": command_check}[arguments.command](arguments)
    except Refused as refusal:
        print(f"lumilangmin: {refusal}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
