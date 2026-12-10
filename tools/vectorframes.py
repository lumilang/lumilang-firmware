#!/usr/bin/env python3
"""vectorframes - an esp32s3 image built with the vector bodies off links none of them and draws the frames the default image draws.

    python3 tools/vectorframes.py run [--out DIR] [--timeout SECONDS] [--no-build]
    python3 tools/vectorframes.py selftest

`run` builds the psramtrace bench image (tools/psramtrace.py: the launcher set for esp32s3, QEMU's quad PSRAM) twice, as it
stands and with tools/psramtrace/variants/vector-off.sdkconfig (CONFIG_PANEL_VECTOR_BODIES off). The off image must link no
vector body object and the default one must link them. Each of DOCUMENTS is then booted on each image under QEMU esp32s3 at
480x480 with the same state patches (tools/pixelbench.py), and every window's frame hash must be equal between the two: the
scalar loops a flag-off image keeps draw what the bodies draw. Exits 1 on a difference, a run that did not finish, or a
link that is not what the flag says. Needs IDF_PATH and Espressif's qemu-system-xtensa. @req UI-95
"""
import argparse
import json
import os
import re
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pixelbench  # noqa: E402
import psramtrace  # noqa: E402
from labcpu import cpu_quota  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OFF_FRAGMENT = ROOT / "tools" / "psramtrace" / "variants" / "vector-off.sdkconfig"
OFF_LINE = "# CONFIG_PANEL_VECTOR_BODIES is not set"
# Of the documents the blend kernels move (benchmarks/pixel-set.json's blend set): fills, masks, copies and covered rows.
DOCUMENTS = ("lumilang/examples/stone/stone.lumi.json", "lumilang/examples/composites/composites.lumi.json",
             "lumilang/examples/parking_gauge/parking_gauge.lumi.json")
SIZE, BAND, STEPS, SETTLE = "480x480", 51, 3, 30
BODY_OBJECT = re.compile(r"\((lv_blend_pie\.[cS]|pixel_blend_cover_pie\.S)\.obj\)")   # panel/main/lvhook/lv_blend_pie.cmake's sources


def fail(message):
    sys.exit(f"vectorframes: {message}")


def images(build):
    """{arm: build directory}, built unless `build` is false; one after the other, since both build the panel project."""
    directories = {"on": psramtrace.BUILD, "off": psramtrace.SETDIR / "build.vector-off"}
    if build:
        started = time.monotonic()
        psramtrace.build()
        print(f"vectorframes: the on image built in {time.monotonic() - started:.0f} s", flush=True)
        started = time.monotonic()
        psramtrace.build(psramtrace.FRAGMENTS + [str(OFF_FRAGMENT)], directories["off"], psramtrace.SETDIR / "sdkconfig.vector-off")
        print(f"vectorframes: the off image built in {time.monotonic() - started:.0f} s", flush=True)
    return directories


def pair_directory(out, document, arm):
    """Where one (document, arm) boot writes its resolved document and flash image: its own, since boots run side by side."""
    return Path(out) / arm / Path(document).name.removesuffix(".lumi.json")


def link_problems(arm, map_text, sdkconfig_text):
    """Why an image's link is not what its arm says: the flag in its sdkconfig and the bodies in its map."""
    off = OFF_LINE in sdkconfig_text.splitlines()
    linked = bool(BODY_OBJECT.search(map_text))
    if off != (arm == "off"):
        return [f"the {arm} image's sdkconfig has CONFIG_PANEL_VECTOR_BODIES {'off' if off else 'on'}"]
    return [f"the {arm} image links {'a vector body' if linked else 'no vector body'}"] if linked == off else []


def frames(boot):
    """[(window kind, frame hash)] of the windows that flushed in pixelbench.measure()'s result, and whether the bench finished."""
    return [(window["kind"], window["frame"]) for window in boot["windows"] if "frame" in window], boot["status"] == "ok"


def differences(name, on, off):
    """Why the off image's frames of one document are not the default image's."""
    (on_frames, on_done), (off_frames, off_done) = on, off
    problems = [f"{name}: the {arm} run did not finish" for arm, done in (("on", on_done), ("off", off_done)) if not done]
    if not on_frames:
        problems.append(f"{name}: no window flushed a frame")
    if len(on_frames) != len(off_frames):
        problems.append(f"{name}: {len(on_frames)} frames on, {len(off_frames)} off")
    problems += [f"{name}: window {index} ({kind}) differs: {hashed} on, {other} off"
                 for index, ((kind, hashed), (_, other)) in enumerate(zip(on_frames, off_frames)) if hashed != other]
    return problems


def run(arguments):
    out = Path(arguments.out)
    out.mkdir(parents=True, exist_ok=True)
    directories = images(not arguments.no_build)
    problems = []
    for arm, directory in directories.items():
        sdk = psramtrace.SDK if arm == "on" else psramtrace.SETDIR / "sdkconfig.vector-off"
        problems += link_problems(arm, (directory / "panel.map").read_text(errors="replace"), sdk.read_text())
    def boot(document, arm):
        path, name = ROOT / document, Path(document).name.removesuffix(".lumi.json")
        state_path = path.with_name(f"{name}.state.json")
        state = json.loads(state_path.read_text()) if state_path.exists() else {}
        directory = pair_directory(out, document, arm)
        directory.mkdir(parents=True, exist_ok=True)
        return frames(pixelbench.measure(psramtrace, path, pixelbench.numeric_patches(state, STEPS), SIZE, SETTLE, BAND, directory,
                                         arguments.timeout, build=directories[arm]))

    workers = min(cpu_quota(), len(DOCUMENTS) * len(directories))
    started = time.monotonic()
    with ThreadPoolExecutor(workers) as pool:   # each boot is one QEMU process; -icount keeps its frames apart from the load
        futures = {(document, arm): pool.submit(boot, document, arm) for document in DOCUMENTS for arm in directories}
        boots = {key: future.result() for key, future in futures.items()}
    print(f"vectorframes: {len(boots)} boots in {time.monotonic() - started:.0f} s, {workers} at a time", flush=True)
    for document in DOCUMENTS:
        name = Path(document).name.removesuffix(".lumi.json")
        found = differences(name, boots[(document, "on")], boots[(document, "off")])
        print(f"{name}: {len(boots[(document, 'on')][0])} frames, {'identical' if not found else f'{len(found)} problem(s)'}", flush=True)
        problems += found
    for problem in problems:
        print(f"FAIL {problem}")
    print(f"vectorframes [QEMU esp32s3, {SIZE}]: {len(DOCUMENTS)} documents, " + ("vector bodies off draw the same frames" if not problems else "FAILED"))
    return 1 if problems else 0


def quota_cases():
    import tempfile
    with tempfile.TemporaryDirectory() as scratch:
        limited, unlimited = Path(scratch, "limited"), Path(scratch, "unlimited")
        limited.write_text("300000 100000\n")
        unlimited.write_text("max 100000\n")
        return cpu_quota(limited) == 3 and cpu_quota(unlimited) == len(os.sched_getaffinity(0)) \
            and cpu_quota(Path(scratch, "gone")) == len(os.sched_getaffinity(0))


def selftest(_arguments=None):
    same, done = [("draw", "a1"), ("patch", "b2")], True
    lines = "@@W 1 draw 0 100 1 0\n@@H 1 draw 0 flush=f1 frame=a1 bytes=9\n"
    cases = [
        ("equal frames pass", differences("d", (same, done), (same, done)) == []),
        ("one differing window fails, naming it", any("window 1 (patch) differs" in line for line in differences("d", (same, done), ([same[0], ("patch", "c3")], done)))),
        ("a missing frame fails", any("2 frames on, 1 off" in line for line in differences("d", (same, done), (same[:1], done)))),
        ("an unfinished run fails", any("off run did not finish" in line for line in differences("d", (same, done), (same, False)))),
        ("a document that flushed nothing fails", any("no window flushed" in line for line in differences("d", ([], done), ([], done)))),
        ("a boot's result reads as frames", frames({"status": "ok", "windows": pixelbench.parse(lines)}) == ([("draw", "a1")], True)),
        ("an unfinished boot reads as such", frames({"status": "unfinished", "windows": []}) == ([], False)),
        ("an off image that links a body fails", link_problems("off", "x(lv_blend_pie.S.obj)", OFF_LINE) == ["the off image links a vector body"]),
        ("an on image that links none fails", link_problems("on", "", "CONFIG_PANEL_VECTOR_BODIES=y") == ["the on image links no vector body"]),
        ("each image as its arm says passes", link_problems("off", "", OFF_LINE) == [] and link_problems("on", "(pixel_blend_cover_pie.S.obj)", "") == []),
        ("the fragment turns the flag off", OFF_LINE in OFF_FRAGMENT.read_text().splitlines()),
        ("the documents exist", all((ROOT / document).is_file() for document in DOCUMENTS)),
        ("each (document, arm) boot writes to its own directory",
         len({pair_directory("o", document, arm) for document in DOCUMENTS for arm in ("on", "off")}) == 2 * len(DOCUMENTS)),
        ("the pool follows the cgroup's quota, not the node's CPUs", quota_cases()),
    ]
    bad = [name for name, ok in cases if not ok]
    for name in bad:
        print(f"BAD {name}")
    print(f"vectorframes selftest: {len(cases) - len(bad)}/{len(cases)} ok")
    return 1 if bad else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    command = commands.add_parser("run")
    command.add_argument("--out", default="/tmp/vectorframes")
    command.add_argument("--timeout", type=int, default=900)
    command.add_argument("--no-build", action="store_true")
    commands.add_parser("selftest")
    arguments = parser.parse_args(argv)
    return {"run": run, "selftest": selftest}[arguments.command](arguments)


if __name__ == "__main__":
    sys.exit(main())
