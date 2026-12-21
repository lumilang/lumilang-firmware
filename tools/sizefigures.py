#!/usr/bin/env python3
"""sizefigures - a panel leg's figures for the size report: every record of each image it built. @req CAP-9

    python3 tools/sizefigures.py collect --built FILE --sets "SET ..." --out FILE [--stop FILE]
    python3 tools/sizefigures.py full-colour --target CHIP --name SET --depth 24|32 --out FILE
    python3 tools/sizefigures.py selftest

imagebudget's figures and the three censuses (LumiLang, firmware, LVGL), totals and parts, as records (tools/sizerecords.py),
with `other`: flash less the three, and `lumilang_code` and `lvgl_code`: the executable part of the LumiLang and LVGL totals, the
figures CI-53 caps (the rest of each total is data). The `size report` job (tools/sizereport.py) compares them with main's. Apart from
sizereport.py so the panel job reaches no GitHub code. `full-colour` measures an image linked at 24 or 32 bits (CAP-11): no
shipped image is one, so it is a level the report shows and no gate charges, never a record of `measured` chips. `collect` always writes
its file: each of the leg's --sets it has no figures for is in `unmeasured` with the reason (the CI-9 stop's, from --stop, or a failed
build or measure), so the report never shows a chip silently empty (CI-14).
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
    lumilang, lumilang_code = lumilangcensus.measure(build, lumilangcensus.LUMILANG, split=True)
    return measured_records(target, image, (lumilang, lumilang_code), lumilangcensus.measure(build, lumilangcensus.FIRMWARE), lvglcensus.measure(build))


def measured_records(target, image, lumilang, firmware, modules):
    """The records of one image from the censuses' output: LumiLang's ({part: flash}, {part: code}), the firmware's {part: flash} and LVGL's modules."""
    lvgl = {name: row["flash"] for name, row in modules.items()}
    code = {"lumilang_code": sum(lumilang[1].values()), "lvgl_code": sum(row["code"] for row in modules.values())}
    return image_records(target, image, lumilang[0], firmware, lvgl, code)


NOT_BUILT = "not built: the build step failed or was cut short before this image linked"


def unbuilt_reason(stop_file):
    """Why a set of this leg has no image: the CI-9 stop's own reason when it stopped the job, else a failed build."""
    stop = Path(stop_file) if stop_file else None
    if stop and stop.is_file() and stop.read_text().strip():
        return f"not built: {stop.read_text().strip().split(', so this job')[0]} came first, so the CI-9 stop cut the build"
    return NOT_BUILT


def measure_all(targets, measure):
    """(records, measured targets, {target: why}) of each target: one image's failed measure keeps the others' figures and names itself."""
    records, measured, failed = [], [], {}
    with concurrent.futures.ProcessPoolExecutor(max_workers=max(1, min(4, len(targets)))) as pool:
        for target, future in [(target, pool.submit(measure, target)) for target in targets]:
            try:
                records += future.result()
                measured.append(target)
            except Exception as error:   # noqa: BLE001 - any failure of one image's measure is reported for that image
                failed[target] = f"the measure failed: {type(error).__name__}: {error}"
    return records, measured, failed


def command_collect(arguments, measure=None):
    built = Path(arguments.built)
    targets = list(dict.fromkeys(line.strip() for line in built.read_text().splitlines() if line.strip())) if built.is_file() else []
    if not targets and not arguments.sets.split():
        print(f"::error::{built} names no built image and --sets names no set: nothing to measure or to explain is not a pass (CI-14)")
        return 1
    unmeasured = dict.fromkeys([name for name in arguments.sets.split() if name not in targets], unbuilt_reason(arguments.stop))
    records, measured, failed = measure_all(targets, measure or measure_image)
    unmeasured.update(failed)
    Path(arguments.out).parent.mkdir(parents=True, exist_ok=True)
    Path(arguments.out).write_text(json.dumps({"schema": SCHEMA, "measured": measured, "unmeasured": unmeasured, "records": records}, indent=0))
    print(sizerecords.render([row for row in records if "part" not in row]))
    for name, why in unmeasured.items():
        print(f"::warning::{name}: {why}")
    return 1 if failed else 0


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


def image_records(target, image, lumilang, firmware, lvgl, code):
    """The records of one image from imagebudget's figures, the three censuses' {part: bytes} and the code totals {metric: bytes}."""
    records = sizerecords.image_records(target, image)
    for metric, parts in (("lumilang", lumilang), ("firmware", firmware), ("lvgl", lvgl)):
        records += sizerecords.part_records(target, metric, parts)
    flash = records[0]["head"]
    records += [sizerecords.record(target, metric, size) for metric, size in code.items()]
    return records + [sizerecords.record(target, "other", flash - sum(map(sum, (lumilang.values(), firmware.values(), lvgl.values()))))]


def _code_split(image):
    """measured_records() on made-up census output: (LumiLang, its code, LVGL, its code) totals."""
    rows = measured_records("esp32s3", image, ({"lumilang.c": 300, "lumilang_words.c": 80}, {"lumilang.c": 250}), {"plug_doc.c": 100},
                            {"widget-label": {"flash": 200, "code": 150}, "font-engine": {"flash": 90, "code": 40}})
    found = {row["metric"]: row["head"] for row in rows if "part" not in row}
    return (found["lumilang"], found["lumilang_code"], found["lvgl"], found["lvgl_code"]) == (380, 250, 290, 190)


def _fake_measure(target):
    """A measure for the selftest: one flash record, or a failure for a target named `broken`."""
    if target == "broken":
        raise ValueError("no panel.map")
    return [sizerecords.record(target, "flash", 1500)]


def _collected(directory, built, sets, stop):
    """(exit code, the file collect wrote) with _fake_measure, the built-images lines `built` (None: no file) and the stop file's text."""
    import contextlib
    import io
    import types
    built_file, stop_file, out = directory / "built-images", directory / "ci9-stop", directory / "sizes" / "sizes.json"
    for path, text in ((built_file, built), (stop_file, stop)):
        path.unlink(missing_ok=True)
        if text is not None:
            path.write_text(text)
    with contextlib.redirect_stdout(io.StringIO()):
        code = command_collect(types.SimpleNamespace(built=str(built_file), out=str(out), sets=sets, stop=str(stop_file)), _fake_measure)
    return code, json.loads(out.read_text())


def _collect_cases():
    import contextlib
    import io
    import tempfile
    import types
    with tempfile.TemporaryDirectory() as temporary:
        directory = Path(temporary)
        stopped = _collected(directory, None, "esp32s3-4mb esp32s3-4mb-quad", "CI-9: logic: names: failure, so this job stopped\n")
        failed = _collected(directory, "esp32s3-4mb\n", "esp32s3-4mb esp32s3-4mb-quad", None)
        broken = _collected(directory, "esp32c3-4mb\nbroken\n", "esp32c3-4mb", None)
        with contextlib.redirect_stdout(io.StringIO()):
            empty = command_collect(types.SimpleNamespace(built=str(directory / "none"), out=str(directory / "empty.json"), sets="", stop=""), _fake_measure)
        empty_written = (directory / "empty.json").exists()
    return [("a leg the CI-9 stop cut before any image linked still writes its file, each set named with the stop's reason",
             stopped[0] == 0 and stopped[1]["measured"] == [] and set(stopped[1]["unmeasured"]) == {"esp32s3-4mb", "esp32s3-4mb-quad"}
             and all(why.startswith("not built: CI-9: logic") for why in stopped[1]["unmeasured"].values())),
            ("a set the build did not reach is named as not built, the one it linked is measured",
             failed[0] == 0 and failed[1]["measured"] == ["esp32s3-4mb"] and failed[1]["unmeasured"] == {"esp32s3-4mb-quad": NOT_BUILT}),
            ("a failed measure keeps the other image's figures, names its error and fails the step",
             broken[0] == 1 and broken[1]["measured"] == ["esp32c3-4mb"] and "no panel.map" in broken[1]["unmeasured"]["broken"]),
            ("no built image and no set to explain is refused, never an empty pass", empty == 1 and not empty_written)]


def selftest():
    image = {"flash_code": 1000, "flash_rodata": 500, "dram_static": 40, "iram_code": 30, "image_bytes": 2000}
    rows = image_records("esp32s3", image, {"lumilang.c": 300}, {"plug_doc.c": 100}, {"widget-label": 200}, {"lumilang_code": 250, "lvgl_code": 150})
    totals = {row["metric"]: row["head"] for row in rows if "part" not in row}
    cases = [("flash is code plus read-only data", totals["flash"] == 1500),
             ("the code totals are the code parts' sums, not the flash totals: LumiLang 250 of 380, LVGL 190 of 290", _code_split(image)),
             ("other is flash less LumiLang, firmware and LVGL", totals["other"] == 1500 - 600),
             ("each census has its total and its parts", totals["lumilang"] == 300 and any(row.get("part") == "lumilang.c" for row in rows)),
             ("the code of LumiLang and of LVGL is a total of its own, no part", totals["lumilang_code"] == 250 and totals["lvgl_code"] == 150
              and not any("part" in row for row in rows if row["metric"] in ("lumilang_code", "lvgl_code")))] + _collect_cases()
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
    collect.add_argument("--sets", required=True, help="the leg's sets: one the build did not link is named in `unmeasured` with the reason")
    collect.add_argument("--stop", default="", help="the CI-9 stop's file ($RUNNER_TEMP/ci9-stop), its reason for a set that was not built")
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
