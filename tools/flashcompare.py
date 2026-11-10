#!/usr/bin/env python3
"""flashcompare - LVGL alone against LumiLang and the LVGL it links: flash per chip and tier, from ESP-IDF images.

    flashcompare.py all [TARGET...]                 build every image, then print the table
    flashcompare.py build [TARGET...] [--only KEY]  build images one at a time (-j2); each writes its census JSON
                                                    and its build tree is removed after
    flashcompare.py table [TARGET...] [--json OUT] [--fonts in|out]
                                                    the table, from the census JSON alone
    flashcompare.py selftest                        the table arithmetic on a made-up census

Images (panel/test/lvglcmp/chip/): arm raw at tiers 0-2 (arm_raw.c, chip/main/raw_tier.c) and arm lumilang
(arm_lumilang.c), the shipped image's sdkconfig, both sides -Os ("os"); a target that ships -O2 also gets raw2 and
lumilang as shipped ("shipped").
Both arms link the same faces and a pointer input device; the raw arm turns on the LVGL its tier's features need.
Bytes are code and read-only data: tools/lumilangcensus.py's parts and tools/lvglcensus.py's modules, each string section
at the length of its strings (no alignment NULs, never the merged pool) and no .data; each census JSON keeps them per
symbol too. A job counts on both sides or on neither (features.json): each LumiLang part goes to its row, less the
symbols another row takes ("symbols"); the raw arm's own code doing a row's job counts with LVGL ("raw"); "neither"
names LVGL modules out of both; FONLY, BOARD and LumiLang features above the tier are listed apart; a row only partly
the same job is listed as open. --fonts out (default) leaves the font tables out of both sides, in counts each
image's own (the eight faces and Montserrat; the 1-bit faces stay BOARD).

  engine ratio  LumiLang / LVGL of the raw image
  total ratio   (LumiLang + LVGL of the LumiLang image) / LVGL of the raw image
"""
import argparse
import collections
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
                 + [CHIP / f"sdkconfig.raw{level}" for level in TIERS if arm == "raw" and tier >= level]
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
    """lumilangcensus's parts of linked as {part: {symbol: bytes}}, .data left out."""
    code = {where: {section: figure for section, figure in linked[where].items()
                    if not section.startswith((".data", ".sdata"))}
            for where in lumilang_files if lumilangcensus.LUMILANG.reads(where)}
    nm = lvglcensus.tool_of(tree, "CMAKE_NM")
    sources = {where: lumilangcensus.symbol_sources(tree, nm, path) for path, where in paths.items() if where in code}
    return lumilangcensus.LUMILANG.holds(lumilangcensus.place(code, sources, by_symbol=True), lumilang_files)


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
        basis["lumilang_symbols"] = lumilang_parts(tree, linked, paths, lumilang_files)
        basis["lumilang"] = {part: sum(symbols.values()) for part, symbols in basis["lumilang_symbols"].items()}
    objects = {name: sum(objects_by_symbol(linked, pattern).values())
               for name, pattern in (("fonts", FACE), ("icons", ICONS), ("screens", SCREENS))}
    return {"as_reported": as_reported, "basis": basis, "objects": objects,
            "screen_symbols": objects_by_symbol(linked, SCREENS)}


def objects_by_symbol(linked, pattern):
    """{symbol: flash bytes} of the linked objects pattern names."""
    found = collections.Counter()
    for where, sections in linked.items():
        for section, (size, flash) in sections.items() if pattern.search(where) else ():
            if flash:
                found[lumilangcensus.symbol_name(section) or section] += size
    return dict(found)


def rules():
    """features.json: its rows, and the LVGL modules that do a job neither side does."""
    found = json.loads((HERE / "features.json").read_text())
    return found["features"], found.get("neither", {})


def lvgl_of(image):
    """(LVGL bytes without font tables, LVGL font tables) of one image."""
    modules = image["basis"]["lvgl"]
    fonts = sum(size for name, size in modules.items() if LVGL_FONT.match(name))
    return sum(modules.values()) - fonts, fonts


def split(symbols, takes, key, owner_of):
    """{owner: bytes} of {part: {symbol: bytes}}: a symbol one take's pattern finds goes to that take's row, the rest
    to owner_of(part); and the takes that found nothing. Two takes finding one symbol is refused."""
    found, used = collections.Counter(), set()
    for part, named in symbols.items():
        for symbol, size in named.items():
            rows = [(row, at) for row, at, pattern in takes if at in (part, None) and pattern.search(symbol)]
            if len(rows) > 1:
                sys.exit(f"{key}: {part}:{symbol} is taken by rows {', '.join(row for row, _ in rows)}; features.json must give it one")
            found[rows[0][0] if rows else owner_of(part)] += size
            used.update(rows)
    return found, sorted(f"{row}:{at or 'screens'}" for row, at, _ in takes if (row, at) not in used)


def lumilang_rows(lumilang, features):
    """{row id: bytes} of the LumiLang image ("?part" for a part no row holds), and the takes that found nothing."""
    owner = {part: row["id"] for row in features for part in row["parts"]}
    if len(owner) != sum(len(row["parts"]) for row in features):
        sys.exit("features.json lists a part in two rows")
    takes = [(row["id"], part, re.compile("|".join(patterns)))
             for row in features for part, patterns in row.get("symbols", {}).items()]
    symbols = lumilang["basis"].get("lumilang_symbols")
    if symbols is None:
        sys.exit(f"{lumilang['key']}: its census JSON predates the symbol split; rebuild it (build --only {lumilang['key']})")
    return split(symbols, takes, lumilang["key"], lambda part: owner.get(part, f"?{part}"))


def raw_app_of(raw, rows, counted_rows):
    """{row id: bytes} of the raw arm's own functions doing a counted row's job, and the patterns that found nothing."""
    takes = [(name, None, re.compile("|".join(rows[name]["raw"]))) for name in counted_rows if rows[name].get("raw")]
    if takes and "screen_symbols" not in raw:
        sys.exit(f"{raw['key']}: its census JSON predates the symbol split; rebuild it (build --only {raw['key']})")
    found, missed = split({"screens": raw.get("screen_symbols", {})}, takes, raw["key"], lambda _: "screen")
    found.pop("screen", None)
    return found, missed


def lumilang_counted(by_row, rows, tier, fonts):
    """(LumiLang bytes counted at the tier, {class: bytes} listed apart)."""
    apart = {"FONT": 0, "FONLY": 0, "BOARD": 0, "above_tier": 0}
    counted = 0
    for name, size in by_row.items():
        kind, row_tier = (rows[name]["class"], rows[name]["tier"]) if name in rows else ("EQ", 0)
        if kind == "EQ" and row_tier > tier:
            kind = "above_tier"
        if kind in apart and not (kind == "FONT" and fonts == "in"):
            apart[kind] += size
        else:
            counted += size
    return counted, apart


def ratios(raw, lumilang, tier, features, neither, fonts="out"):
    """One row: every figure of the raw arm from the raw image, every LumiLang figure from the LumiLang image."""
    rows = {row["id"]: row for row in features}
    by_row, unmatched = lumilang_rows(lumilang, features)
    counted_rows = [row["id"] for row in features if row["tier"] <= tier and row["class"] in ("EQ", "FLOOR")]
    raw_app, missed = raw_app_of(raw, rows, counted_rows)
    counted, apart = lumilang_counted(by_row, rows, tier, fonts)
    lvgl_raw, fonts_raw = lvgl_of(raw)
    lvgl_lumilang, fonts_lvgl_lumilang = lvgl_of(lumilang)
    out = {module: [raw["basis"]["lvgl"].get(module, 0), lumilang["basis"]["lvgl"].get(module, 0)] for module in neither}
    lvgl_raw += sum(raw_app.values()) - sum(pair[0] for pair in out.values())
    lvgl_lumilang -= sum(pair[1] for pair in out.values())
    fonts_raw += raw["objects"]["fonts"]
    if fonts == "in":
        lvgl_raw += fonts_raw
        lvgl_lumilang += fonts_lvgl_lumilang
    open_rows = [{"id": name, "lumilang": by_row.get(name, 0), "raw_app": raw_app.get(name, 0), **rows[name]["open"]}
                 for name in counted_rows if rows[name].get("open")]
    return {"tier": tier, "fonts": fonts, "raw_image": raw["key"], "lumilang_image": lumilang["key"],
            "optimisation": [raw["optimisation"], lumilang["optimisation"]],
            "lvgl_raw": lvgl_raw, "lumilang": counted, "lvgl_in_lumilang": lvgl_lumilang,
            "engine_ratio": round(counted / lvgl_raw, 3), "total_ratio": round((counted + lvgl_lumilang) / lvgl_raw, 3),
            "apart": apart, "by_row": dict(sorted(by_row.items())), "raw_app": dict(sorted(raw_app.items())),
            "neither": out, "open": open_rows,
            "fonts_raw": fonts_raw, "fonts_lumilang": fonts_lvgl_lumilang + by_row_fonts(by_row, rows),
            "lvgl_unreached": [sum(raw["basis"]["lvgl_unreached"].values()), sum(lumilang["basis"]["lvgl_unreached"].values())],
            "unclassed": sorted(name[1:] for name in by_row if name.startswith("?")),
            "unmatched": unmatched + (missed if tier == max(TIERS) else [])}


def by_row_fonts(by_row, rows):
    return sum(size for name, size in by_row.items() if name in rows and rows[name]["class"] == "FONT")


def table(targets, census_path, features=None, fonts="out"):
    (features, neither), rows = features or rules(), []
    for target in targets:
        found = {path.stem: json.loads(path.read_text()) for path in census_path.glob(f"{target}.*.json")}
        for settings in ("os", "shipped"):
            lumilang = found.get(f"{target}.{settings}.lumilang")
            for tier in TIERS:
                raw = found.get(f"{target}.{settings}.raw{tier}")
                if lumilang and raw:
                    rows.append({"target": target, "settings": settings, **ratios(raw, lumilang, tier, features, neither, fonts)})
                elif settings == "os":
                    print(f"{target} T{tier}: no row, census JSON missing for "
                          + " and ".join(key for key, image in ((f"{target}.os.raw{tier}", raw), (f"{target}.os.lumilang", lumilang)) if not image))
    return rows


def show(rows):
    fonts = rows[0]["fonts"] if rows else "out"
    print(f"bytes: code + read-only data; fonts {fonts} of both ratios; FONLY, BOARD and LumiLang features above the tier "
          "out of both; raw app = the raw arm's own code doing an engine job, counted with LVGL raw")
    print(f"{'target':<12} {'settings':<8} tier {'LVGL raw':>9} {'raw app':>8} {'LumiLang':>9} {'LVGL in F':>9} {'engine':>7}"
          f" {'total':>7} {'FONLY':>7} {'BOARD':>7} {'>tier':>7} {'fonts raw/F':>15}")
    for row in rows:
        apart = row["apart"]
        print(f"{row['target']:<12} {row['settings']:<8} T{row['tier']}   {row['lvgl_raw']:>9,} {sum(row['raw_app'].values()):>8,} "
              f"{row['lumilang']:>9,} {row['lvgl_in_lumilang']:>9,} {row['engine_ratio']:>7.3f} {row['total_ratio']:>7.3f} "
              f"{apart['FONLY']:>7,} {apart['BOARD']:>7,} {apart['above_tier']:>7,} {row['fonts_raw']:>7,}/{row['fonts_lumilang']:<7,}")
    for row in rows:
        name = f"  {row['target']} {row['settings']} T{row['tier']}"
        if row["settings"] == "os" and row["optimisation"] != ["size", "size"]:
            print(f"{name}: an 'os' image was built {row['optimisation']}, not -Os")
        if row["unclassed"]:
            print(f"{name}: parts features.json does not class (counted as EQ tier 0): {', '.join(row['unclassed'])}")
        if row["unmatched"]:
            print(f"{name}: features.json patterns that found nothing: {', '.join(row['unmatched'])}")
        if row["tier"] == max(TIERS):
            print(f"{name} out of both (LVGL raw/in LumiLang): "
                  + ", ".join(f"{module} {pair[0]:,}/{pair[1]:,}" for module, pair in row["neither"].items()))
            print(f"{name} open, counted although only partly the same job: "
                  + "; ".join(f"{entry['id']} LumiLang {entry['lumilang']:,} raw app {entry['raw_app']:,} (favours {entry['favours']})"
                              for entry in row["open"]))


def selftest():
    def image(key, lvgl, lumilang=None, screens=None):
        basis = {"lvgl": lvgl, "lvgl_unreached": {"widget-chart": 10}, **({"lumilang_symbols": lumilang} if lumilang else {})}
        return {"key": key, "optimisation": "size", "basis": basis, "objects": {"fonts": 300, "icons": 0, "screens": 9},
                "screen_symbols": screens or {}}
    features = [{"id": "floor", "tier": 0, "class": "FLOOR", "parts": ["lumilang.c"]},
                {"id": "arc", "tier": 1, "class": "EQ", "parts": ["lumilang_arc.inc"], "raw": ["^raw_arc"],
                 "open": {"favours": "LVGL", "why": "t"}},
                {"id": "theme", "tier": 0, "class": "EQ", "parts": [], "symbols": {"lumilang_theme.c": ["^hold$"]}},
                {"id": "derive", "tier": 2, "class": "FONLY", "parts": ["lumilang_theme.c", "lumilang_scene3d.inc"]},
                {"id": "fonts", "tier": 0, "class": "FONT", "parts": ["hearth_body_17.c"]},
                {"id": "mono", "tier": 9, "class": "BOARD", "parts": ["lumilang_ink.inc"]}]
    with tempfile.TemporaryDirectory() as directory:
        out = Path(directory)
        for figures in (image("t.os.raw2", {"style": 900, "widget-chart": 50, "font-montserrat-14": 100},
                              screens={"raw_arc_event": 40, "build_screen": 60}),
                        image("t.os.lumilang", {"style": 400, "widget-chart": 50, "font-montserrat-14": 100},
                              {"lumilang.c": {"a": 1000}, "lumilang_arc.inc": {"b": 80}, "lumilang_scene3d.inc": {"c": 70},
                               "lumilang_theme.c": {"hold": 30, "derive": 20}, "hearth_body_17.c": {"d": 300},
                               "lumilang_ink.inc": {"e": 60}, "new.inc": {"f": 20}})):
            (out / f"{figures['key']}.json").write_text(json.dumps(figures))
        rows = table(["t"], out, (features, {"widget-chart": "unreached"}))
        fonts_in = table(["t"], out, (features, {"widget-chart": "unreached"}), "in")[0]
    row = rows[0]
    checks = [("one row per tier with both images", len(rows) == 1 and row["tier"] == 2, True),
              ("engine ratio: split symbols, raw app with LVGL, a module of neither out of both", row["engine_ratio"],
               round(1130 / 940, 3)),
              ("total ratio adds the LumiLang image's LVGL", row["total_ratio"], round(1530 / 940, 3)),
              ("listed apart", row["apart"], {"FONT": 300, "FONLY": 90, "BOARD": 60, "above_tier": 0}),
              ("the same fonts on both sides", (row["fonts_raw"], row["fonts_lumilang"]), (400, 400)),
              ("fonts in counts each side's", (fonts_in["lumilang"], fonts_in["lvgl_raw"], fonts_in["lvgl_in_lumilang"]), (1430, 1340, 500)),
              ("the open row carries its bytes", row["open"], [{"id": "arc", "lumilang": 80, "raw_app": 40, "favours": "LVGL", "why": "t"}]),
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
    parser.add_argument("--fonts", choices=("in", "out"), default="out",
                        help="out: font tables out of both sides; in: each image's own on its side")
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
    rows = table(arguments.targets, arguments.census, fonts=arguments.fonts)
    show(rows)
    if arguments.json:
        arguments.json.write_text(json.dumps(rows, indent=1) + "\n")
    return 0 if rows else 1


if __name__ == "__main__":
    sys.exit(main())
