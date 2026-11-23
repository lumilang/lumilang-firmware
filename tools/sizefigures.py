#!/usr/bin/env python3
"""sizefigures - a panel leg's figures for the size report: every record of each image it built. @req CAP-9

    python3 tools/sizefigures.py collect --built FILE --out FILE
    python3 tools/sizefigures.py full-colour --target CHIP --name SET --depth 24|32 --out FILE
    python3 tools/sizefigures.py selftest

imagebudget's figures and the three censuses (LumiLang, firmware, LVGL), totals and parts, as records (tools/sizerecords.py),
with `other`: flash less the three, and `lumilang_code` and `lvgl_code`: the executable part of the LumiLang and LVGL totals, the
figures CI-53 caps (the rest of each total is data), and the code of the LumiLang objects (the figure a pull request that builds no image is judged on,
CI-53). The `size report` job (tools/sizereport.py) compares them with main's. Apart from
sizereport.py so the panel job reaches no GitHub code. `full-colour` measures an image linked at 24 or 32 bits (CAP-11): no
shipped image is one, so it is a level the report shows and no gate charges, never a record of `measured` chips.
"""
import argparse
import concurrent.futures
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sizerecords  # noqa: E402

SCHEMA = 1


def measure_image(target):
    """Every record of one linked image: imagebudget's figures and the three censuses, totals and parts."""
    import lumilangcensus
    import lumilangobjects
    import imagebudget
    import lvglcensus
    build = imagebudget.SETS / target / "ship" / "build"
    image = imagebudget.measure(build)
    lumilang, lumilang_code = lumilangcensus.measure(build, lumilangcensus.LUMILANG, split=True)
    objects = {name: row["code"] for name, row in lumilangobjects.measure(build).items() if name != "total"}
    return measured_records(target, image, (lumilang, lumilang_code), lumilangcensus.measure(build, lumilangcensus.FIRMWARE), lvglcensus.measure(build), objects)


def measured_records(target, image, lumilang, firmware, modules, objects):
    """The records of one image from the censuses' output: LumiLang's ({part: flash}, {part: code}), the firmware's {part: flash}, LVGL's modules and the LumiLang objects' {object: code}."""
    lvgl = {name: row["flash"] for name, row in modules.items()}
    code = {"lumilang_code": sum(lumilang[1].values()), "lvgl_code": sum(row["code"] for row in modules.values())}
    return image_records(target, image, lumilang[0], firmware, lvgl, code, objects)


def command_collect(arguments):
    import imagebudget
    targets = imagebudget.built_targets(arguments.built)
    with concurrent.futures.ProcessPoolExecutor(max_workers=min(4, len(targets))) as pool:
        records = [row for rows in pool.map(measure_image, targets) for row in rows]
    Path(arguments.out).parent.mkdir(parents=True, exist_ok=True)
    Path(arguments.out).write_text(json.dumps({"schema": SCHEMA, "measured": targets, "records": records}, indent=0))
    print(sizerecords.render([row for row in records if "part" not in row]))
    return 0


def command_full_colour(arguments):
    """One 24-bit or 32-bit image's flash, image and LVGL bytes, outside the records every gate reads. @req CAP-11"""
    import imagebudget
    import lvglcensus
    build = imagebudget.SETS / arguments.target / arguments.name / "build"
    image = imagebudget.measure(build)
    entry = {"chip": arguments.target, "depth": arguments.depth, "flash": image["flash_code"] + image["flash_rodata"],
             "image_bytes": image["image_bytes"], "lvgl": sum(row["flash"] for row in lvglcensus.measure(build).values())}
    Path(arguments.out).parent.mkdir(parents=True, exist_ok=True)
    Path(arguments.out).write_text(json.dumps({"schema": SCHEMA, "measured": [], "full_colour": [entry]}))
    print(json.dumps(entry))
    return 0


def image_records(target, image, lumilang, firmware, lvgl, code, objects):
    """The records of one image from imagebudget's figures, the three censuses' {part: bytes}, the code totals {metric: bytes} and the LumiLang objects' {object: code}."""
    records = sizerecords.image_records(target, image)
    for metric, parts in (("lumilang", lumilang), ("firmware", firmware), ("lvgl", lvgl), ("lumilang_objects_code", objects)):
        records += sizerecords.part_records(target, metric, parts)
    flash = records[0]["head"]
    records += [sizerecords.record(target, metric, size) for metric, size in code.items()]
    return records + [sizerecords.record(target, "other", flash - sum(map(sum, (lumilang.values(), firmware.values(), lvgl.values()))))]


def _code_split(image):
    """measured_records() on made-up census output: (LumiLang, its code, LVGL, its code) totals."""
    rows = measured_records("esp32s3", image, ({"lumilang.c": 300, "lumilang_words.c": 80}, {"lumilang.c": 250}), {"plug_doc.c": 100},
                            {"widget-label": {"flash": 200, "code": 150}, "font-engine": {"flash": 90, "code": 40}}, {"lumilang.c.obj": 340})
    found = {row["metric"]: row["head"] for row in rows if "part" not in row}
    return (found["lumilang"], found["lumilang_code"], found["lvgl"], found["lvgl_code"]) == (380, 250, 290, 190)


def selftest():
    image = {"flash_code": 1000, "flash_rodata": 500, "dram_static": 40, "iram_code": 30, "image_bytes": 2000}
    rows = image_records("esp32s3", image, {"lumilang.c": 300}, {"plug_doc.c": 100}, {"widget-label": 200}, {"lumilang_code": 250, "lvgl_code": 150},
                         {"lumilang.c.obj": 340, "luminode.c.obj": 60})
    totals = {row["metric"]: row["head"] for row in rows if "part" not in row}
    cases = [("flash is code plus read-only data", totals["flash"] == 1500),
             ("the code totals are the code parts' sums, not the flash totals: LumiLang 250 of 380, LVGL 190 of 290", _code_split(image)),
             ("other is flash less LumiLang, firmware and LVGL", totals["other"] == 1500 - 600),
             ("each census has its total and its parts", totals["lumilang"] == 300 and any(row.get("part") == "lumilang.c" for row in rows)),
             ("the code of LumiLang and of LVGL is a total of its own, no part", totals["lumilang_code"] == 250 and totals["lvgl_code"] == 150
              and not any("part" in row for row in rows if row["metric"] in ("lumilang_code", "lvgl_code"))),
             ("the LumiLang objects' code is a metric of its own, the sum of their parts, and no part of `other`",
              totals.get("lumilang_objects_code") == 400 and totals["other"] == 1500 - 600)]
    bad = [name for name, ok in cases if not ok]
    for name in bad:
        print(f"BAD {name}")
    print(f"sizefigures selftest: {len(cases) - len(bad)}/{len(cases)} ok")
    return 1 if bad else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    collect = commands.add_parser("collect")
    collect.add_argument("--built", required=True)
    collect.add_argument("--out", required=True)
    full = commands.add_parser("full-colour")
    full.add_argument("--target", required=True)
    full.add_argument("--name", required=True)
    full.add_argument("--depth", type=int, choices=(24, 32), required=True)
    full.add_argument("--out", required=True)
    commands.add_parser("selftest")
    arguments = parser.parse_args(argv)
    if arguments.command == "selftest":
        return selftest()
    return command_full_colour(arguments) if arguments.command == "full-colour" else command_collect(arguments)


if __name__ == "__main__":
    sys.exit(main())
