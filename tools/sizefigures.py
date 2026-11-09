#!/usr/bin/env python3
"""sizefigures - a panel leg's figures for the size report: every record of each image it built. @req CAP-9

    python3 tools/sizefigures.py collect --built FILE --out FILE
    python3 tools/sizefigures.py selftest

imagebudget's figures and the three censuses (LumiLang, firmware, LVGL), totals and parts, as records (tools/sizerecords.py),
with `other`: flash less the three. The `size report` job (tools/sizereport.py) compares them with main's. Apart from
sizereport.py so the panel job reaches no GitHub code.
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
    import imagebudget
    import lvglcensus
    build = imagebudget.SETS / target / "ship" / "build"
    image = imagebudget.measure(build)
    lumilang = lumilangcensus.measure(build, lumilangcensus.LUMILANG)
    firmware = lumilangcensus.measure(build, lumilangcensus.FIRMWARE)
    lvgl = {name: row["flash"] for name, row in lvglcensus.measure(build).items()}
    return image_records(target, image, lumilang, firmware, lvgl)


def command_collect(arguments):
    import imagebudget
    targets = imagebudget.built_targets(arguments.built)
    with concurrent.futures.ProcessPoolExecutor(max_workers=min(4, len(targets))) as pool:
        records = [row for rows in pool.map(measure_image, targets) for row in rows]
    Path(arguments.out).parent.mkdir(parents=True, exist_ok=True)
    Path(arguments.out).write_text(json.dumps({"schema": SCHEMA, "measured": targets, "records": records}, indent=0))
    print(sizerecords.render([row for row in records if "part" not in row]))
    return 0


def image_records(target, image, lumilang, firmware, lvgl):
    """The records of one image from imagebudget's figures and the three censuses' {part: bytes}."""
    records = sizerecords.image_records(target, image)
    for metric, parts in (("lumilang", lumilang), ("firmware", firmware), ("lvgl", lvgl)):
        records += sizerecords.part_records(target, metric, parts)
    flash = records[0]["head"]
    return records + [sizerecords.record(target, "other", flash - sum(map(sum, (lumilang.values(), firmware.values(), lvgl.values()))))]


def selftest():
    image = {"flash_code": 1000, "flash_rodata": 500, "dram_static": 40, "iram_code": 30, "image_bytes": 2000}
    rows = image_records("esp32s3", image, {"lumilang.c": 300}, {"plug_doc.c": 100}, {"widget-label": 200})
    totals = {row["metric"]: row["head"] for row in rows if "part" not in row}
    cases = [("flash is code plus read-only data", totals["flash"] == 1500),
             ("other is flash less LumiLang, firmware and LVGL", totals["other"] == 1500 - 600),
             ("each census has its total and its parts", totals["lumilang"] == 300 and any(row.get("part") == "lumilang.c" for row in rows))]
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
    commands.add_parser("selftest")
    arguments = parser.parse_args(argv)
    return selftest() if arguments.command == "selftest" else command_collect(arguments)


if __name__ == "__main__":
    sys.exit(main())
