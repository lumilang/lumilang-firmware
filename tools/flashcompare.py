#!/usr/bin/env python3
"""flashcompare - LVGL alone against LumiLang and the LVGL it links: flash per chip and tier, from ESP-IDF images.

    flashcompare.py all [TARGET...]                 build every image, then print the table
    flashcompare.py build [TARGET...] [--only KEY]  build images one at a time (-j2); each writes its census JSON
                                                    and its build tree is removed after
    flashcompare.py table [TARGET...] [--json OUT]  the table, from the census JSON alone
    flashcompare.py selftest                        the table arithmetic on a made-up census

Images (panel/test/lvglcmp/chip/): arm raw at tiers 0-2 (arm_raw.c, chip/main/raw_tier.c) and arm lumilang
(arm_lumilang.c), the shipped image's sdkconfig, both sides -Os ("os"); a target that ships -O2 also gets raw2 and
lumilang as shipped ("shipped").
Both arms link the same faces, the same LVGL config and a pointer input device. Bytes are code and read-only data:
tools/lumilangcensus.py's parts and tools/lvglcensus.py's modules, each string section at the length of its strings
(no alignment NULs, never the merged pool) and no .data. Fonts (faces, Montserrat) are the same on both sides and out
of both; features.json's FONLY, BOARD and LumiLang features above the tier have no counterpart and are listed apart.

  engine ratio  LumiLang / LVGL of the raw image
  total ratio   (LumiLang + LVGL of the LumiLang image) / LVGL of the raw image
"""
import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HERE = ROOT / "panel" / "test" / "lvglcmp"
CHIP = HERE / "chip"
CENSUS = CHIP / "build.census"
sys.path.insert(0, str(ROOT / "tools"))
import lumilangcensus  # noqa: E402
import lvglcensus  # noqa: E402

TARGETS = ["esp32c3-4mb", "esp32s3"]
TIERS = (0, 1, 2)
FACE = re.compile(r"libmain\.a\((?:hearth|icons_regular|icons_fill|mono_d)_\w+\.c\.obj\)$")
ICONS = re.compile(r"libmain\.a\(icons_compiled\.c\.obj\)$")
SCREENS = re.compile(r"libmain\.a\((?:arm_raw|raw_tier|arm_lumilang|chip_main)\.c\.obj\)$")
LVGL_FONT = re.compile(r"^font-(?:montserrat|unscii|dejavu|simsun)")
OPTIMISATION = re.compile(r"^CONFIG_COMPILER_OPTIMIZATION_(SIZE|PERF|DEBUG|NONE)=y$", re.M)
JOBS = {"MAKEFLAGS": "-j2", "CMAKE_BUILD_PARALLEL_LEVEL": "2", "IDF_PY_BUILD_JOBS": "2"}


def ship_config(target):
    return ROOT / "panel" / "sets" / target / "ship" / "sdkconfig"


def optimisation(sdkconfig):
    found = OPTIMISATION.search(Path(sdkconfig).read_text())
    return found.group(1).lower() if found else "unknown"


def images(target):
    """[(key, arm, tier, settings)]: the headline images, and the shipped pair when the target ships other than -Os."""
    rows = [(f"{target}.os.raw{tier}", "raw", tier, "os") for tier in TIERS] + [(f"{target}.os.lumilang", "lumilang", 2, "os")]
    if optimisation(ship_config(target)) != "size":
        rows += [(f"{target}.shipped.raw2", "raw", 2, "shipped"), (f"{target}.shipped.lumilang", "lumilang", 2, "shipped")]
    return rows


def ensure_ship(target):
    """The shipped image's sdkconfig, composed by plugc from CI's PANEL_SET when it is missing."""
    if ship_config(target).is_file():
        return
    found = re.search(r"^\s+PANEL_SET:\s*(.+)$", (ROOT / ".github" / "workflows" / "build.yml").read_text(), re.M)
    if not found:
        sys.exit(f"{target}: no {ship_config(target)} and no PANEL_SET in .github/workflows/build.yml to compose it")
    command = [sys.executable, str(ROOT / "plugin" / "plugc.py"), "--target", target, "build", *found.group(1).split(),
               "--name", "ship"]
    print(f"{target}: composing the shipped set (plugc build --name ship)", flush=True)
    if subprocess.run(command, cwd=ROOT, env=dict(os.environ, **JOBS)).returncode or not ship_config(target).is_file():
        sys.exit(f"{target}: plugc did not make {ship_config(target)}")


def build(target, key, arm, tier, settings, output):
    """One image from clean, its census JSON written, its build tree removed."""
    ensure_ship(target)
    fragments = ([ship_config(target), CHIP / "sdkconfig.chip"]
                 + [CHIP / f"sdkconfig.raw{level}" for level in (1, 2) if arm == "raw" and tier >= level]
                 + [CHIP / "sdkconfig.qemu-s3"] * (target == "esp32s3") + [CHIP / "sdkconfig.os"] * (settings == "os"))
    tree = CHIP / f"build.{key}"
    shutil.rmtree(tree, ignore_errors=True)
    output.mkdir(parents=True, exist_ok=True)
    environment = dict(os.environ, LVGLCMP_ARM=arm, LVGLCMP_TIER=str(tier), **JOBS)
    common = f"-B {tree} -D SDKCONFIG={tree}/sdkconfig -D 'SDKCONFIG_DEFAULTS={';'.join(map(str, fragments))}'"
    script = (f"source $IDF_PATH/export.sh >/dev/null 2>&1 && cd {CHIP} && "
              f"idf.py {common} set-target {target.removesuffix('-4mb')} && idf.py {common} build")
    log = output / f"{key}.log"
    print(f"{key}: building", flush=True)
    with open(log, "w") as sink:
        if subprocess.run(["bash", "-c", script], env=environment, stdout=sink, stderr=subprocess.STDOUT).returncode:
            sys.exit(f"{key} did not build: {log}")
    figures = {"key": key, "target": target, "arm": arm, "tier": tier, "settings": settings,
               "optimisation": optimisation(tree / "sdkconfig"), **census(tree, arm == "lumilang")}
    (output / f"{key}.json").write_text(json.dumps(figures, indent=1, sort_keys=True) + "\n")
    shutil.rmtree(tree)


def string_bytes(path):
    """{string section: bytes of its strings, each with its NUL} of one ELF32 object; alignment NULs are left out."""
    data = Path(path).read_bytes()
    if data[:5] != b"\x7fELF\x01":
        return {}
    header_offset, = struct.unpack_from("<I", data, 0x20)
    size, count, names = struct.unpack_from("<HHH", data, 0x2E)
    count = count or struct.unpack_from("<10I", data, header_offset)[5]   # past 0xff00 sections the count is in section 0
    heads = [struct.unpack_from("<10I", data, header_offset + index * size) for index in range(count)]
    table = heads[names][4], heads[names][5]
    text = data[table[0]:table[0] + table[1]]
    found = {}
    for head in heads:
        name = text[head[0]:text.index(b"\0", head[0])].decode()
        if lumilangcensus.STRING_SECTION.match(name):
            found[name] = found.get(name, 0) + sum(len(string) + 1 for string in data[head[4]:head[4] + head[5]].split(b"\0") if string)
    return found


def reported(tree, name):
    """One census tool's own figures, as its measure command prints them."""
    shown = subprocess.run([sys.executable, str(ROOT / "tools" / name), "measure", str(tree), "--json"],
                           capture_output=True, text=True)
    if shown.returncode:
        sys.exit(f"{name} measure {tree}: {shown.stderr.strip()[:400]}")
    rows = {}
    for row in json.loads(shown.stdout):
        rows.setdefault(row["metric"], {})[row.get("part", "total")] = row["head"]
    return rows


def strings_at_length(tree, linked, paths):
    """Each string section of linked at the length of its strings, merged away or not."""
    for path, where in paths.items():
        for section, length in (string_bytes(tree / path) if where else {}).items():
            if section in linked[where]:
                linked[where][section] = (length, True)


def lumilang_parts(tree, linked, paths, lumilang_files):
    """lumilangcensus's parts of linked, .data left out."""
    code = {where: {section: figure for section, figure in linked[where].items()
                    if not section.startswith((".data", ".sdata"))}
            for where in lumilang_files if lumilangcensus.LUMILANG.reads(where)}
    nm = lvglcensus.tool_of(tree, "CMAKE_NM")
    sources = {where: lumilangcensus.symbol_sources(tree, nm, path) for path, where in paths.items() if where in code}
    return lumilangcensus.LUMILANG.holds(lumilangcensus.place(code, sources), lumilang_files)


def census(tree, lumilang):
    """The censuses as their tools report them, and the same census functions on the code-and-rodata basis."""
    as_reported = {**reported(tree, "lvglcensus.py"), **(reported(tree, "lumilangcensus.py") if lumilang else {})}
    text = (tree / "panel.map").read_text(errors="replace")
    linked, references = lvglcensus.map_sections(text)
    lumilangcensus.add_premerge_strings(text, linked)
    lumilang_files = {where for where in linked if lumilangcensus.LINKED_OBJECT.search(where)}
    wanted = {where for where in linked if lvglcensus.is_lvgl(where)} | lvglcensus.lvgl_callers(linked, references)
    paths = lvglcensus.object_files(tree, wanted | lumilang_files)
    strings_at_length(tree, linked, paths)
    tables = lvglcensus.symbol_tables(tree, paths, lvglcensus.tool_of(tree, "CMAKE_OBJDUMP"), wanted | lumilang_files)
    modules = lvglcensus.census(linked, tables, lvglcensus.lvgl_sources(paths))
    basis = {"lvgl": {name: row["flash"] for name, row in modules.items()},
             "lvgl_unreached": {name: row["dead"] for name, row in modules.items() if row["dead"]}}
    if lumilang:
        basis["lumilang"] = lumilang_parts(tree, linked, paths, lumilang_files)
    objects = {name: sum(size for where, sections in linked.items() if pattern.search(where)
                         for size, flash in sections.values() if flash)
               for name, pattern in (("fonts", FACE), ("icons", ICONS), ("screens", SCREENS))}
    return {"as_reported": as_reported, "basis": basis, "objects": objects}


def classes():
    rows = json.loads((HERE / "features.json").read_text())["features"]
    return {part: (row["class"], row["tier"]) for row in rows for part in row["parts"]}


def lvgl_of(image):
    """(LVGL bytes without font tables, LVGL font tables) of one image."""
    modules = image["basis"]["lvgl"]
    fonts = sum(size for name, size in modules.items() if LVGL_FONT.match(name))
    return sum(modules.values()) - fonts, fonts


def ratios(raw, lumilang, tier, of):
    """One row: every figure of the raw arm from the raw image, every LumiLang figure from the LumiLang image."""
    lvgl_raw, fonts_raw = lvgl_of(raw)
    lvgl_lumilang, fonts_lvgl_lumilang = lvgl_of(lumilang)
    apart = {"FONT": 0, "FONLY": 0, "BOARD": 0, "above_tier": 0}
    counted, unclassed = 0, []
    for part, size in lumilang["basis"]["lumilang"].items():
        kind, part_tier = of.get(part, ("EQ", 0))
        if part not in of:
            unclassed.append(part)
        if kind in apart:
            apart[kind] += size
        elif kind == "EQ" and part_tier > tier:
            apart["above_tier"] += size
        else:
            counted += size
    return {"tier": tier, "raw_image": raw["key"], "lumilang_image": lumilang["key"],
            "optimisation": [raw["optimisation"], lumilang["optimisation"]],
            "lvgl_raw": lvgl_raw, "lumilang": counted, "lvgl_in_lumilang": lvgl_lumilang,
            "engine_ratio": round(counted / lvgl_raw, 3), "total_ratio": round((counted + lvgl_lumilang) / lvgl_raw, 3),
            "apart": apart, "fonts_raw": fonts_raw + raw["objects"]["fonts"], "fonts_lumilang": fonts_lvgl_lumilang + apart["FONT"],
            "lvgl_unreached": [sum(raw["basis"]["lvgl_unreached"].values()), sum(lumilang["basis"]["lvgl_unreached"].values())],
            "unclassed": sorted(unclassed)}


def table(targets, census_path, of=None):
    of, rows = of or classes(), []
    for target in targets:
        found = {path.stem: json.loads(path.read_text()) for path in census_path.glob(f"{target}.*.json")}
        for settings in ("os", "shipped"):
            lumilang = found.get(f"{target}.{settings}.lumilang")
            for tier in TIERS:
                raw = found.get(f"{target}.{settings}.raw{tier}")
                if lumilang and raw:
                    rows.append({"target": target, "settings": settings, **ratios(raw, lumilang, tier, of)})
                elif settings == "os":
                    print(f"{target} T{tier}: no row, census JSON missing for "
                          + " and ".join(key for key, image in ((f"{target}.os.raw{tier}", raw), (f"{target}.os.lumilang", lumilang)) if not image))
    return rows


def show(rows):
    print("bytes: code + read-only data; fonts, FONLY, BOARD and LumiLang features above the tier out of both ratios")
    print(f"{'target':<12} {'settings':<8} tier {'LVGL raw':>9} {'LumiLang':>9} {'LVGL in F':>9} {'engine':>7} {'total':>7}"
          f" {'FONLY':>7} {'BOARD':>7} {'>tier':>7} {'fonts raw/F':>15}")
    for row in rows:
        apart = row["apart"]
        print(f"{row['target']:<12} {row['settings']:<8} T{row['tier']}   {row['lvgl_raw']:>9,} {row['lumilang']:>9,} "
              f"{row['lvgl_in_lumilang']:>9,} {row['engine_ratio']:>7.3f} {row['total_ratio']:>7.3f} {apart['FONLY']:>7,} "
              f"{apart['BOARD']:>7,} {apart['above_tier']:>7,} {row['fonts_raw']:>7,}/{row['fonts_lumilang']:<7,}")
    for row in rows:
        if row["settings"] == "os" and row["optimisation"] != ["size", "size"]:
            print(f"  {row['target']} T{row['tier']}: an 'os' image was built {row['optimisation']}, not -Os")
        if row["unclassed"]:
            print(f"  {row['target']}: parts features.json does not class (counted as EQ tier 0): {', '.join(row['unclassed'])}")


def selftest():
    def image(key, lvgl, lumilang=None):
        basis = {"lvgl": lvgl, "lvgl_unreached": {"widget-chart": 10}, **({"lumilang": lumilang} if lumilang else {})}
        return {"key": key, "optimisation": "size", "basis": basis, "objects": {"fonts": 300, "icons": 0, "screens": 9}}
    with tempfile.TemporaryDirectory() as directory:
        out = Path(directory)
        for figures in (image("t.os.raw2", {"style": 900, "font-montserrat-14": 100}),
                        image("t.os.lumilang", {"style": 400, "font-montserrat-14": 100},
                              {"lumilang.c": 1000, "lumilang_arc.inc": 80, "lumilang_scene3d.inc": 70, "hearth_body_17.c": 300,
                               "lumilang_ink.inc": 60, "new.inc": 20})):
            (out / f"{figures['key']}.json").write_text(json.dumps(figures))
        rows = table(["t"], out, {"lumilang.c": ("FLOOR", 0), "lumilang_arc.inc": ("EQ", 1), "lumilang_scene3d.inc": ("FONLY", 2),
                                  "hearth_body_17.c": ("FONT", 0), "lumilang_ink.inc": ("BOARD", 9)})
    row = rows[0]
    checks = [("one row per tier with both images", len(rows) == 1 and row["tier"] == 2, True),
              ("engine ratio leaves fonts, FONLY and BOARD out", row["engine_ratio"], round(1100 / 900, 3)),
              ("total ratio adds the LumiLang image's LVGL", row["total_ratio"], round(1500 / 900, 3)),
              ("listed apart", row["apart"], {"FONT": 300, "FONLY": 70, "BOARD": 60, "above_tier": 0}),
              ("the same fonts on both sides", (row["fonts_raw"], row["fonts_lumilang"]), (400, 400)),
              ("an unclassed part is named", row["unclassed"], ["new.inc"])]
    failed = [f"{name}: {got!r}, expected {want!r}" for name, got, want in checks if got != want]
    print("\n".join(failed) or f"flashcompare selftest: {len(checks)} checks pass")
    return 1 if failed else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("mode", choices=("all", "build", "table", "selftest"))
    parser.add_argument("targets", nargs="*", default=TARGETS)
    parser.add_argument("--only", help="build one image key, e.g. esp32c3-4mb.os.lumilang")
    parser.add_argument("--census", type=Path, default=CENSUS, help="where the census JSON goes and is read from")
    parser.add_argument("--json", type=Path, help="write the table rows here too")
    arguments = parser.parse_args()
    if arguments.mode == "selftest":
        return selftest()
    if arguments.mode in ("all", "build"):
        for target in arguments.targets:
            ensure_ship(target)
            for key, arm, tier, settings in images(target):
                if not arguments.only or arguments.only == key:
                    build(target, key, arm, tier, settings, arguments.census)
        if arguments.mode == "build":
            return 0
    rows = table(arguments.targets, arguments.census)
    show(rows)
    if arguments.json:
        arguments.json.write_text(json.dumps(rows, indent=1) + "\n")
    return 0 if rows else 1


if __name__ == "__main__":
    sys.exit(main())
