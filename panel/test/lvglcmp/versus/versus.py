#!/usr/bin/env python3
"""The figures of the LumiLang-against-LVGL comparison page, measured by one command.

    python3 panel/test/lvglcmp/versus/versus.py all   [--out DIR]   # in a lab: every stage, writes DIR/figures.json
    python3 panel/test/lvglcmp/versus/versus.py check [--out DIR]   # the instrument against known cases, no valgrind or ESP-IDF
    ... host | rows | ram | flash | docs | climate | climate-chip          # one stage, merged into DIR/figures.json

What is compared, what each figure means and what went wrong before: README.md beside this file. @req MEA-24
"""
import argparse
import collections
import contextlib
import datetime
import hashlib
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
CMP = HERE.parent
ROOT = CMP.parent.parent.parent
SCREENS = HERE / "screens"
FLASH = HERE / "flash"
ENGINE = ROOT / "lumilang" / "engine"
LVGL94_TAG = "v9.4.0"
# Both sides are compiled alike: LVGL under every arm, the engine and the screens. The host harness's own default is -O1.
OPT = "-Os"
os.environ["HOST_OPT"] = OPT
os.environ["LUMILANG_PIXEL_METER"] = "0"
os.environ["LVGLCMP_PRODUCT"] = "1"   # LVGL as a product builds it, for both sides: harness.py
# LVGL is a shared library here: bound at its first call, each function would add a symbol lookup of some 700 Ir that no board makes.
os.environ["LD_BIND_NOW"] = "1"
# 64-bit pointers make LVGL's objects larger than on a chip: 200 rows overflow the board's 96 KB pool here only. Every arm gets the same pool.
POOL_FACTOR = 4
os.environ["LVGLCMP_POOL_FACTOR"] = str(POOL_FACTOR)
sys.path[:0] = [str(CMP), str(ROOT / "plugin" / "host"), str(ROOT / "tools")]

SCREEN = {"clock": ("value", 1), "keypad": ("grid", 24), "list": ("list", 50)}
C_ARMS = ("c96", "c94", "xml94", "own96", "own94", "xmlown94")   # own: LVGL's widgets for many parts, screens_own.c and xml/own/
OWN = ("own96", "own94", "xmlown94")
LVGLS = "c96, own96: C on LVGL 9.6; c94, own94, xml94, xmlown94: C and XML on 9.4; own = lv_buttonmatrix and lv_table"
GROWN = (10, 50, 200)   # rows, README.md "The rows of the page"
PITCH, SPEED = 60, 16   # a list row with its gap, and a steady drag: px, px a 33 ms frame
WIDTH, HEIGHT = 480, 320   # cmp_main.c's own size; known_cases() holds it


class Fault(SystemExit):
    """A figure that must not be written."""


def run(argv, **options):
    done = subprocess.run([str(a) for a in argv], capture_output=True, text=True, **options)
    if done.returncode:
        raise Fault(f"{' '.join(str(a) for a in argv[:6])} ...: exit {done.returncode}\n{(done.stdout + done.stderr)[-3000:]}")
    return done.stdout


def idf(script, log, environment=None):
    with open(log, "a") as sink:
        code = subprocess.run(["bash", "-c", f"source $IDF_PATH/export.sh >/dev/null 2>&1 && {script}"], stdout=sink,
                              stderr=subprocess.STDOUT, env=dict(os.environ, **(environment or {}))).returncode
    if code:
        raise Fault(f"build failed, see {log}:\n" + Path(log).read_text(errors="replace")[-3000:])


# ---------------------------------------------------------------- host: binaries

def lvgl94_library(home, source, flags, header):
    """The shared library, built again when its configuration is not the one it was built from."""
    import harness
    library, stamp = home / "liblvgl94.so", home / "built.from"
    made_from = hashlib.sha256("\n".join((LVGL94_TAG, OPT, harness.CC, *flags, header.read_text())).encode()).hexdigest()
    if not library.exists() or not stamp.exists() or stamp.read_text() != made_from:   # an older configuration's library is not this one
        stamp.unlink(missing_ok=True)
        import concurrent.futures
        objects = home / "obj"
        objects.mkdir(exist_ok=True)

        def one(path):
            target = objects / (str(path.relative_to(source)).replace("/", "_") + ".o")
            run([harness.CC, OPT, "-std=gnu17", "-w", "-fPIC", *flags, "-c", path, "-o", target])
            return target
        with concurrent.futures.ThreadPoolExecutor(int(os.environ.get("VERSUS_JOBS", "4"))) as pool:
            built = list(pool.map(one, sorted((source / "src").rglob("*.c"))))
        run([harness.CC, "-shared", "-o", library, *built, "-lm"])
        stamp.write_text(made_from)
    return library


def lvgl94(out):
    """LVGL 9.4.0 (the last version whose XML loader is in the MIT library), configured as the 9.6 reference and built alike."""
    import harness
    home = out / "lv94"
    source = home / "lvgl"
    if not (source / "src").exists():
        run(["git", "clone", "-q", "--depth", "1", "--branch", LVGL94_TAG, "https://github.com/lvgl/lvgl", source])
    conf = Path(harness.ref_lv_config(harness.SCALE_REFERENCE)).read_text()
    conf = conf.replace("#define CONFIG_LV_MEM_SIZE_KILOBYTES 0", f"#define CONFIG_LV_MEM_SIZE_KILOBYTES {96 * POOL_FACTOR}")
    conf = "\n".join(line for line in conf.splitlines() if "ASSERT_HANDLER" not in line)
    conf += "\n" + "".join(f"#undef CONFIG_LV_USE_{k}\n#define CONFIG_LV_USE_{k} 1\n"
                           for k in ("XML", "OBSERVER", "OBJ_NAME", "GRID", "CANVAS", "CHECKBOX", "SWITCH", "LABEL", "FLEX"))
    header = home / "conf94.h"
    header.write_text(conf + "\n")
    flags = []
    for flag in harness.lv_flags(harness.SCALE_REFERENCE):
        if flag.startswith("-DLUMILANG_") or "lvhook" in flag or "ASSERT" in flag:
            continue
        if "lv_target_config" in flag:
            flag = f"-include{header}"
        elif flag.startswith("-I") and (flag[2:].rstrip("/") == str(harness.LVGL) or flag[2:].startswith(str(harness.LVGL) + "/")):
            flag = "-I" + str(source) + flag[2 + len(str(harness.LVGL)):]
        elif flag == "-I" + str(Path(harness.LVGL).parent):
            flag = f"-I{home}"
        flags.append(flag)
    return lvgl94_library(home, source, flags, header), flags, source


CLIMATE = HERE / "climate"   # the room-climate screen: its own arm, the same driver
CLIMATE_ARMS = {"climate96": ("climate.c",), "climatexml": ("climate_xml.c",)}


def arm_sources(arm):
    """The files of one LVGL arm beside the driver, and what it is compiled with."""
    if arm in CLIMATE_ARMS:
        names = ("arm_climate.c", "climate_shared.c", "climate_values.c", *CLIMATE_ARMS[arm])
        return [CLIMATE / name for name in names], [f"-DCLIMATE_XML={int(arm == 'climatexml')}", f"-I{SCREENS}", f"-I{CLIMATE}"]
    screens = [] if "xml" in arm else [SCREENS / ("screens_own.c" if arm in OWN else "screens.c")]
    return [SCREENS / "arm_three.c", *screens], [f"-DTHREE_XML={int('xml' in arm)}", f"-DTHREE_XML_OWN={int(arm == 'xmlown94')}"]


def build_host(out, arms):
    """cmp.<arm>.os for each arm, every one and every LVGL under it at OPT."""
    import build as B
    import harness
    if harness.OPT != OPT:
        raise Fault(f"the harness builds LVGL at {harness.OPT}, the arms at {OPT}: the two sides would not be alike")
    bindir = out / "bin"
    bindir.mkdir(parents=True, exist_ok=True)
    cjson, _ = B.ensure_cjson()
    lib96 = harness.build_lvgl(quiet=True, depth=harness.SCALE_REFERENCE)
    if "lumilang" in arms:
        B.build("lumilang", "os", bindir, cjson, lib96)
    for arm in (a for a in (*C_ARMS, *CLIMATE_ARMS) if a in arms):
        flags, library = harness.lv_flags(harness.SCALE_REFERENCE), lib96
        if arm.endswith("94") or arm == "climatexml":
            library, flags, _ = lvgl94(out)
        own, defines = arm_sources(arm)
        sources = B.COMMON + own + B.RAW_FONTS + ([B.THEME / f"hearth_{face}.c" for face in ("caption_12", "numeral_44")] if arm in CLIMATE_ARMS else [])
        objects = bindir / f"obj.{arm}"
        objects.mkdir(exist_ok=True)
        built = []
        for source in sources:
            target = objects / (source.stem + ".o")
            run([harness.CC, OPT, "-std=gnu17", "-w", *defines, *[f"-I{p}" for p in B.includes(cjson)], *flags,
                 "-c", source, "-o", target])
            built.append(target)
        run([harness.CC, OPT, "-o", bindir / f"cmp.{arm}.os", *built, *B.WRAPS, library, "-lm", "-pthread",
             f"-Wl,-rpath,{Path(library).parent}"])
    os.environ["THREE_XML_DIR"] = str(SCREENS / "xml")
    os.environ["CLIMATE_XML_DIR"] = str(CLIMATE / "xml")
    return bindir


# ---------------------------------------------------------------- known cases

def checked(row, what):
    """Every row passes here: a refused or failed row is no figure."""
    if row.get("error") or row.get("refused"):
        raise Fault(f"{what}: {'refused by the engine' if row.get('refused') else row.get('error')} - not a figure")
    return row


def size_case(binary, tmp):
    """3. The size every figure names: it was once written as 480x480 while the harness drew 480x320."""
    frame = Path(tmp) / "size.fb"
    run([binary, "--screen", "value", "--n", "1", "--op", "build", "--fb", frame])
    if frame.stat().st_size != WIDTH * HEIGHT * 3:
        raise Fault(f"size case: a frame holds {frame.stat().st_size // 3} pixels, not {WIDTH}x{HEIGHT}")


def known_cases(bindir, tmp):
    """The faults this instrument has had, each as a case with a known answer. Run before anything is measured."""
    import suite
    lumilang = bindir / "cmp.lumilang.os"
    # 1. After a teardown the engine once stayed unloaded: later cycles measured a refusing engine.
    done = subprocess.run([str(lumilang), "--screen", "value", "--n", "1", "--op", "cycle", "--cycles", "4"], capture_output=True, text=True)
    heap = suite.at(done.stdout, "RAM")
    up = [r["live"] for r in heap if r.get("tag") == "up"]
    down = [r["live"] for r in heap if r.get("tag") == "down"]
    if done.returncode or suite.at(done.stdout, "REFUSED") or len(up) != 4 or len(set(up)) != 1 or not up[0] > max(down):
        raise Fault(f"cycle case: exit {done.returncode}, heap up {up}, down {down}, refusals {suite.at(done.stdout, 'REFUSED')}: "
                    "the screen is not the same screen after a teardown")
    # 2. A refused row was once recorded as a result: a document the engine must refuse has to stop the run.
    bad = Path(tmp) / "refused.lumi.json"
    bad.write_text('{"v":1,"root":{"t":"no-such-node"}}')
    case = {"id": "refused", "screen": "value", "n": 1, "op": "build", "doc": str(bad)}
    try:
        checked(suite.measure(case, "lumilang", bindir, tmp, no_ir=True), "refused case")
    except Fault:
        pass
    else:
        raise Fault("refusal case: a document with an unknown node was measured as a result")
    size_case(lumilang, tmp)
    faces_case()
    picture_cases(bindir, tmp)
    print("known cases: teardown cycle, refused document, screen size, equal pictures - ok")


LOOKUPS = "the dynamic linker's symbol lookups are in the count"


def without_lookups(case, paths):
    if any("_dl_runtime_resolve" in Path(path).read_text(errors="replace") for path in paths):
        raise Fault(f"{case['id']}: {LOOKUPS} - not a figure")


def lookup_case(bindir, tmp):
    """A build's profile holds no work of the dynamic linker, which no board has; the case must find it when it is there. It needs
    valgrind, so the stages that count instructions run it, not `check`."""
    arm = next(arm for arm in ("c96", "climate96") if (bindir / f"cmp.{arm}.os").exists())
    case = {"id": "lookups", "screen": "value", "n": 1, "op": "build"}
    counted(case, bindir / f"cmp.{arm}.os", tmp, "bench_build")
    now = os.environ.pop("LD_BIND_NOW")
    try:
        counted(case, bindir / f"cmp.{arm}.os", tmp, "bench_build")
    except Fault as fault:
        if LOOKUPS not in str(fault):
            raise
        return
    finally:
        os.environ["LD_BIND_NOW"] = now
    raise Fault("lookup case: a build that looks its symbols up passed as a figure")


def button_case(bindir, tmp):
    """5. The screen of the tap is one picture in every form; while a finger holds a button, LumiLang's grows by 2 px on each side, its
    border with it: 928 pixels, all of them in the grown button."""
    for gesture, rim in (("wait 1", 0), ("down 60 60;hold 2", 928)):
        frames = {}
        for arm in (arm for arm in ("lumilang", *C_ARMS) if (bindir / f"cmp.{arm}.os").exists()):
            frame = Path(tmp) / f"buttons.{arm}.fb"
            run([bindir / f"cmp.{arm}.os", "--screen", "buttons", "--n", "12", "--op", "touch", "--touch", gesture, "--fb", frame])
            frames[arm] = frame.read_bytes()
        mine = frames.pop("lumilang")
        apart = {arm: [at // 3 for at in range(0, len(mine), 3) if mine[at:at + 3] != frame[at:at + 3]] for arm, frame in frames.items()}
        if any(not (6 <= at % WIDTH < 106 and 6 <= at // WIDTH < 66) for pixels in apart.values() for at in pixels):
            raise Fault(f"picture case: the buttons after '{gesture}' differ outside the pressed one")
        apart = {arm: len(pixels) for arm, pixels in apart.items()}
        if len(set(frames.values())) != 1 or set(apart.values()) != {rim}:
            raise Fault(f"picture case: the buttons after '{gesture}' differ from LumiLang's in {apart} pixels, not {rim}, or from each other")


def picture_cases(bindir, tmp):
    """4. The clock, the keypad and the list are one picture in every arm that was built."""
    import suite
    for name in SCREEN:
        screen, count = SCREEN[name]
        hashes = {arm: checked(suite.measure({"id": name, "screen": screen, "n": count, "op": "draw"}, arm, bindir, tmp, no_ir=True),
                               f"{name} {arm}")["fb"]
                  for arm in ("lumilang", *C_ARMS) if (bindir / f"cmp.{arm}.os").exists()}
        if len({value for arm, value in hashes.items() if arm not in OWN or name == "clock"}) != 1:
            raise Fault(f"picture case: {name} differs between arms: {hashes}")
    own_picture_cases(bindir, tmp, hashes)   # the last screen's, the list
    dial_case(bindir, tmp)
    button_case(bindir, tmp)


def dial_case(bindir, tmp):
    """The dial is one picture in every LVGL arm; LumiLang's differs on purpose (lvglcmp's scale41-build)."""
    import suite
    scales, suite.SCALE_SCREENS = suite.SCALE_SCREENS, ()
    try:
        hashes = {arm: checked(suite.measure({"id": "dial", "screen": "scale41", "n": 1, "op": "draw"}, arm, bindir, tmp, no_ir=True),
                               f"dial {arm}")["fb"] for arm in C_ARMS if (bindir / f"cmp.{arm}.os").exists()}
    finally:
        suite.SCALE_SCREENS = scales
    if len(set(hashes.values())) > 1:
        raise Fault(f"picture case: the dial differs between LVGL arms: {hashes}")


def own_picture_cases(bindir, tmp, hashes):
    """LVGL's own widgets: the table is one picture in every arm, the button matrix is the keypad above the bottom margin."""
    lists = {arm: value for arm, value in hashes.items() if arm in OWN}
    if len(set(lists.values())) > 1:
        raise Fault(f"picture case: the list as lv_table differs between arms: {lists}")
    for own in (arm for arm in OWN if (bindir / f"cmp.{arm}.os").exists()):   # the matrix is not cut at the screen's 6 px margin; above that it is the same keypad
        frames = [Path(tmp) / f"keypad.{arm}.fb" for arm in ("lumilang", own)]
        above = [frame.read_bytes()[:WIDTH * (HEIGHT - 6) * 3] for frame in frames]
        if above[0] != above[1]:
            raise Fault(f"picture case: the keypad of {own} differs above the bottom margin")


# ---------------------------------------------------------------- host: instructions

def flush_of(case, binary, tmp, extra=()):
    """(Ir of the measured region, Ir of the harness's own pixel copy in it)."""
    import suite
    profile = f"{tmp}/flush.cg"
    run(["valgrind", "--tool=callgrind", f"--toggle-collect={suite.TOGGLE[case['op']]}", f"--callgrind-out-file={profile}", "--quiet",
         *suite.argv_for(case, binary, tmp), *extra])
    without_lookups(case, [profile])
    total = flush = 0
    for line in run(["callgrind_annotate", "--threshold=100", profile]).splitlines():
        found = re.match(r"^\s*([\d,]+) ", line)
        if found and "PROGRAM TOTALS" in line:
            total = int(found.group(1).replace(",", ""))
        elif found and ":flush_cb " in line:
            flush += int(found.group(1).replace(",", ""))
    if not total or not flush or flush >= total:
        raise Fault(f"{case['id']}: total {total} Ir, pixel copy {flush} Ir - the harness's copy was not found")
    return total, flush


def stage_host(out, figures, tmp):
    import suite
    suite.need_valgrind()
    bindir = build_host(out, ("lumilang", *C_ARMS))
    known_cases(bindir, tmp)
    lookup_case(bindir, tmp)

    def measure(name, op, arm):
        screen, count = SCREEN[name]
        row = checked(suite.measure({"id": f"{name}-{op}", "screen": screen, "n": count, "op": op}, arm, bindir, tmp), f"{name}-{op} {arm}")
        if not row["ir"]:
            raise Fault(f"{name}-{op} {arm}: no instruction count")
        return row
    build = {name: {arm: measure(name, "build", arm)["ir"] for arm in ("lumilang", *C_ARMS)} for name in SCREEN}
    again = measure("clock", "build", "lumilang")["ir"]
    if abs(again - build["clock"]["lumilang"]) > build["clock"]["lumilang"] / 1000:
        raise Fault(f"repeat case: the clock built in {build['clock']['lumilang']} then {again} Ir")
    figures["build"] = dict(build, what=f"instructions to build a screen, not drawn [host, x86-64, callgrind, {WIDTH}x{HEIGHT}, -Os]")
    dials = {s["id"]: s for s in json.loads(suite.SCENARIOS.read_text())["scenarios"]}["scale41-build"]
    mine = checked(suite.measure(dials, "lumilang", bindir, tmp), "scale41-build lumilang")["ir"]
    scales, suite.SCALE_SCREENS = suite.SCALE_SCREENS, ()   # LVGL's arm builds its lv_scale itself and takes no document
    try:
        theirs = {key: checked(suite.measure(dials, arm, bindir, tmp), f"scale41-build {arm}")["ir"]
                  for arm, key in (("c96", "lvgl"), ("c94", "lvgl94"), ("xml94", "xml"))}
    finally:
        suite.SCALE_SCREENS = scales
    figures["dial"] = dict(theirs, lumilang=mine,
                           what="instructions to build a dial of 41 ticks; LVGL is its own lv_scale: C on 9.6 (lvgl), C and XML on 9.4 [host]")
    drawn, copies = {}, {}
    for arm, key in (("lumilang", "lumilang"), ("c96", "lvgl"), ("own96", "own"), ("c94", "lvgl94"), ("own94", "own94"),
                     ("xml94", "xml"), ("xmlown94", "xmlown")):
        screen, count = SCREEN["keypad"]
        total, flush = flush_of({"id": "keypad-redraw", "screen": screen, "n": count, "op": "redraw", "iters": 1}, bindir / f"cmp.{arm}.os", tmp)
        drawn[key], copies[key] = total - flush, flush
    if len(set(copies.values())) != 1:
        raise Fault(f"draw: the sides copied different frames: {copies}")
    frame_flush = copies["lvgl"]   # one whole frame's copy, what a tap's redraws are counted in
    figures["draw"] = dict(drawn, what="instructions to draw the whole keypad again, less the harness's pixel copy; C on LVGL 9.6 (lvgl, own) and "
                                       "9.4 (lvgl94, own94), XML on 9.4 (xml, xmlown); own = lv_buttonmatrix [host]")
    plan = {s["id"]: s for s in json.loads(suite.SCENARIOS.read_text())["scenarios"]}
    bands = ["--bands"]   # drawn in eighths and only where something changed, as on a small board
    change, alone = {}, {}
    for arm, key in (("lumilang", "lumilang"), ("c96", "lvgl"), ("c94", "lvgl94"), ("xml94", "xml")):
        alone[key] = flush_free(plan["clock-change"], bindir / f"cmp.{arm}.os", tmp)[0]
        total, flush = flush_of(dict(plan["clock-change"], op="change", iters=1), bindir / f"cmp.{arm}.os", tmp, bands)
        change[key] = total - flush
    figures["change"] = dict(change, beforeDrawing=alone,
                             what="instructions to change the clock's text and draw what changed, less the pixel copy; beforeDrawing: the "
                                  "text alone, where LVGL has not laid it out yet; LumiLang reads all the screen's values again, LVGL is handed the text; "
                                  "the page's own clock in C on 9.6 (lvgl) and 9.4 (lvgl94), and in XML on 9.4 (xml), its label set from C [host]")
    tap, copied, whole = {}, {}, {}
    for arm, key in (("lumilang", "lumilang"), ("c96", "lvgl"), ("own96", "own"), ("c94", "lvgl94"), ("own94", "own94"),
                     ("xml94", "xml"), ("xmlown94", "xmlown")):
        total, flush = flush_of(plan["buttons-tap"], bindir / f"cmp.{arm}.os", tmp, bands)
        tap[key], copied[key] = total - flush, flush
        total, flush = flush_of(plan["buttons-tap"], bindir / f"cmp.{arm}.os", tmp)
        whole[key] = {"ir": total - flush, "redraws": redraws_of(flush, frame_flush, key)}
    figures["tap"] = dict(tap, flushIr=copied, whole=whole,
                          what="instructions for one tap on a button, drawn in eighths and only where it changed, less the pixel copy; C is "
                               "lv_button with a label on 9.6 (lvgl) and 9.4 (lvgl94), in XML on 9.4 (xml); own, own94, xmlown = lv_buttonmatrix; LumiLang's pressed button grows by 2 px a side; whole: the same with the whole screen drawn each time [host]")


# ---------------------------------------------------------------- host: first picture, growing lists, scrolling, a new screen

def xml_of(rows, tmp):
    """The XML files with a list of `rows` rows: XML names every row, there is no loop in it."""
    home = Path(tmp) / f"xml.{rows}"
    if not home.exists():
        shutil.copytree(SCREENS / "xml", home)
        for path in (home / "list.xml", home / "own" / "list.xml"):
            text = path.read_text()
            first = re.search(r'.*"Item 0".*\n', text).group(0)
            body = "".join(first.replace('"Item 0"', f'"Item {row}"').replace('row="0"', f'row="{row}"') for row in range(rows))
            text = re.sub(r'(.*"Item \d+".*\n)+', lambda _, rows_text=body: rows_text, text, count=1)
            path.write_text(re.sub(r'row_count="\d+"', f'row_count="{rows}"', text))
    return home


def part_of(profile, function):
    """Ir spent in `function` and all it calls, in one callgrind profile."""
    for line in run(["callgrind_annotate", "--inclusive=yes", "--threshold=100", profile]).splitlines():
        if f":{function} " in line or line.rstrip().endswith(f":{function}"):
            return int(re.match(r"^\s*([\d,]+)", line).group(1).replace(",", ""))
    return 0


def counted(case, binary, tmp, toggle, *more, extra=()):
    """One callgrind run over `toggle`: its profile path and what the program printed. A crash or refusal raises Fault."""
    import suite
    profile = Path(tmp) / "counted.cg"
    for old in Path(tmp).glob("counted.cg*"):
        old.unlink()
    text = run(["valgrind", "--tool=callgrind", f"--toggle-collect={toggle}", f"--callgrind-out-file={profile}", "--quiet", *more,
                *suite.argv_for(case, binary, tmp), *extra])
    if "@@REFUSED" in text:
        raise Fault(f"{case['id']}: refused by the engine - not a figure")
    without_lookups(case, Path(tmp).glob("counted.cg*"))
    return profile, text


def first_picture(case, binary, tmp, extra=()):
    """{build, first}: instructions to build a screen, and to build it and draw it the first time, less the harness's pixel copy."""
    import lists
    built = lists.total_ir(counted(dict(case, op="build"), binary, tmp, "bench_build", extra=extra)[0])
    total, flush = flush_of(dict(case, op="draw"), binary, tmp, extra)
    return {"build": built, "first": built + total - flush}


def holds_all(case, binary, tmp):
    """A list that shows fewer rows than it was given is not that list: LumiLang keeps 64 and drops the rest. Its end is where its last row is."""
    import suite
    text = run([*suite.argv_for(dict(case, op="fling", scroll=case["n"] * PITCH, touch_before="down 200 290", touch="hold 1"), binary, tmp)])
    end = json.loads(next(line for line in text.splitlines() if line.startswith("@@FRAME ")).split(" ", 1)[1])["offset"]
    held = round((end + HEIGHT - 6) / PITCH)
    if held != case["n"]:
        raise Fault(f"{case['id']}: the list holds {held} of {case['n']} rows")


def list_picture(case, binary, tmp):
    holds_all(case, binary, tmp)
    return first_picture(case, binary, tmp)


def drag(case, binary, tmp):
    """A steady drag from the middle of the list: instructions a frame, less the pixel copy, the mean and the worst of the frames."""
    import lists
    holds_all(case, binary, tmp)
    rows = case["n"]
    middle = max(0, (rows * PITCH + 6 - HEIGHT) // 2)
    before, moves = lists.gesture(SPEED)[1::2]
    text = counted(dict(case, op="fling", scroll=middle, touch_before=before, touch=moves), binary, tmp, "bench_fling_frame",
                   "--dump-after=bench_fling_frame")[1]
    offsets = [json.loads(line.split(" ", 1)[1])["offset"] for line in text.splitlines() if line.startswith("@@FRAME ")]
    dumps = sorted(Path(tmp).glob("counted.cg.*"), key=lambda path: int(path.suffix[1:]))[:len(offsets)]
    moved = [now - was for was, now in zip(offsets, offsets[1:])]
    if len(dumps) != lists.FRAMES or set(moved) != {SPEED}:
        raise Fault(f"{case['id']}: {len(dumps)} frames, the list moved {moved} px: not a steady drag")
    frames = [lists.total_ir(path) - lists.flush_ir(path) for path in dumps]
    return {"frame": sum(frames) // len(frames), "worst": max(frames)}


ROW_LIMIT = "the list holds 64 of 200 rows"


def or_row_limit(what, measure, *arguments):
    """LumiLang's limit of 64 rows is the result for a longer list, named as such, never a number. Any other fault stops the run."""
    try:
        return measure(*arguments)
    except Fault as fault:
        if not str(fault).endswith(ROW_LIMIT):
            raise
        print(f"{what}: {ROW_LIMIT}")
        return {"failed": ROW_LIMIT}


def stage_rows(out, figures, tmp):
    import lists
    import suite
    suite.need_valgrind()
    suite.TOGGLE["fling"] = "bench_fling_frame"
    arms = ("lumilang", "c96", "own96", "xml94", "xmlown94")
    bindir = build_host(out, (*arms, "c94", "own94"))
    known_cases(bindir, tmp)
    lookup_case(bindir, tmp)

    def case(name, count, arm):
        os.environ["THREE_XML_DIR"] = str(xml_of(count if name == "list" else 50, tmp))
        return {"id": f"{name}{count}", "screen": SCREEN[name][0], "n": count}
    first = {name: {arm: first_picture(case(name, SCREEN[name][1], arm), bindir / f"cmp.{arm}.os", tmp) for arm in arms
                    if (name, arm) not in (("clock", "own96"), ("clock", "xmlown94"))} for name in ("clock", "keypad")}
    dial = {s["id"]: s for s in json.loads(suite.SCENARIOS.read_text())["scenarios"]}["scale41-build"]
    first["dial"] = {"lumilang": first_picture(dial, bindir / "cmp.lumilang.os", tmp)}
    scales, suite.SCALE_SCREENS = suite.SCALE_SCREENS, ()
    try:
        for arm in ("c96", "c94", "xml94"):
            first["dial"][arm] = first_picture(dial, bindir / f"cmp.{arm}.os", tmp)
    finally:
        suite.SCALE_SCREENS = scales
    grown, dragged = {}, {}
    for count in GROWN:
        grown[count] = {arm: or_row_limit(f"list{count} {arm}", list_picture, case("list", count, arm), bindir / f"cmp.{arm}.os", tmp)
                        for arm in (*arms, "c94", "own94")}   # 94: the C on the version XML runs on
        if count > 10:   # ten rows are shorter than the drag
            dragged[count] = {arm: or_row_limit(f"drag{count} {arm}", drag, case("list", count, arm), bindir / f"cmp.{arm}.os", tmp)
                              for arm in arms}
    first["list"] = grown[50]
    figures["first"] = dict(first, what=f"instructions to build a screen, and to build and draw it once, less the pixel copy; {LVGLS} [host, {WIDTH}x{HEIGHT}]")
    figures["grown"] = dict(grown, what=f"the list at 10, 50 and 200 rows: build, and build with the first drawing; {LVGLS} [host]")
    figures["scroll"] = dict(dragged, what=f"instructions a frame of a steady drag, {SPEED} px a frame, from the middle of the list, mean and "
                                           f"worst of {lists.FRAMES} frames, less the pixel copy; {LVGLS} [host]")
    swapped = {}
    for arm in ("lumilang", "xml94", "xmlown94"):
        profile, _ = counted(dict(case("clock", 1, arm), op="swap", swap_to="grid", swap_n=24), bindir / f"cmp.{arm}.os", tmp, "bench_swap")
        swapped[arm] = lists.total_ir(profile) - part_of(profile, "arm_prepare")   # the harness writes the document text in it
    keypad = {arm: first["keypad"][arm]["first"] - first["keypad"][arm]["build"] for arm in swapped}
    figures["swap"] = dict({arm: {"swap": swapped[arm], "first": swapped[arm] + keypad[arm]} for arm in swapped},
                           what="instructions to replace the running clock with a keypad loaded from its text, and with its first drawing; XML on LVGL 9.4 [host]")


def redraws_of(flush, frame_flush, who):
    """Whole frames in a region: the harness draws in full mode, so every flush copies the same number of pixels."""
    frames = flush / frame_flush
    if round(frames) < 1 or abs(frames - round(frames)) > 0.05:
        raise Fault(f"{who}: {flush} Ir of pixel copy is {frames:.2f} frames of {frame_flush} Ir - not a whole number of redraws")
    return round(frames)


def flush_free(case, binary, tmp):
    """Ir of a region that may draw nothing."""
    import suite
    count = suite.instructions(case, binary, tmp)
    if not count:
        raise Fault(f"{case['id']}: no instruction count")
    return count, 0


# ---------------------------------------------------------------- RAM, emulated ESP32-C3

def image_of(project, tree, fragments, log, environment):
    """`project` built in `tree` from the settings `fragments`; returns its flash image."""
    common = f"-B {tree} -D SDKCONFIG={tree}/sdkconfig -D 'SDKCONFIG_DEFAULTS={';'.join(map(str, fragments))}'"
    made_from, stamp = hashlib.sha256("\n".join(path.read_text() for path in fragments).encode()).hexdigest(), tree / "defaults.sha256"
    fresh = not (tree / "sdkconfig").exists() or not stamp.exists() or stamp.read_text() != made_from
    if fresh:   # ESP-IDF keeps what an older sdkconfig says, whatever the defaults say now
        (tree / "sdkconfig").unlink(missing_ok=True)
    first = f"idf.py {common} set-target esp32c3 && " if fresh else ""
    idf(f"cd {project} && {first}idf.py {common} reconfigure build && cd {tree} && python -m esptool --chip esp32c3 merge-bin "
        f"--fill-flash-size 4MB -o flash.bin @flash_args", log, environment)
    stamp.write_text(made_from)
    return tree / "flash.bin"


def chip_build(out, arm, shot, log, document=None):
    """The lvglcmp chip app of one arm that measures `shot` alone; returns its flash image."""
    project, target = CMP / "chip", "esp32c3-4mb"
    own = arm == "own"
    long = arm != "lumilang" and shot.startswith("list")
    tree = out / f"chip.{arm}{'.pool' if long else ''}"
    defaults = [ROOT / "panel" / "sets" / target / "ship" / "sdkconfig", project / "sdkconfig.chip"]
    environment = {"LVGLCMP_ARM": "raw" if own else arm, "LVGLCMP_TIER": "1", "LVGLCMP_ONLY": shot,
                   "LVGLCMP_DOC": str(document) if document and arm == "lumilang" else ""}
    if arm != "lumilang":
        defaults += [project / "sdkconfig.raw0", project / "sdkconfig.raw1", SCREENS / "sdkconfig.label"]
        environment["LVGLCMP_RAW_SRCS"] = ";".join(str(SCREENS / f) for f in ("arm_three.c", "screens_own.c" if own else "screens.c", "chip_stub.c"))
        defaults += ([SCREENS / "sdkconfig.own"] if own else []) + ([SCREENS / "sdkconfig.pool"] if long else [])
    defaults += [project / "sdkconfig.os", project / "sdkconfig.peak"]
    environment["LVGLCMP_PEAK"] = "1"
    return image_of(project, tree, defaults, log, environment)


def emulate(image, serial, end=r"@@DONE|abort\(|Guru|LVGL assert"):
    """The serial output of one QEMU esp32c3 boot, until the program says it is done or has crashed."""
    serial.unlink(missing_ok=True)
    emulator = sorted(Path("/opt/esp/tools/qemu-riscv32").glob("*/qemu/bin/qemu-system-riscv32"))[0]
    process = subprocess.Popen([str(emulator), "-nographic", "-M", "esp32c3", "-icount", "shift=3,sleep=off", "-drive",
                                f"file={image},if=mtd,format=raw", "-serial", f"file:{serial}", "-monitor", "none"],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(600):
            time.sleep(1)
            if serial.exists() and re.search(end, serial.read_text(errors="replace")):
                break
    finally:
        process.kill()
        process.wait()
    return serial.read_text(errors="replace")


def peak_of(text, row, chip, what):
    """The screen's peak, and what starting took above what it then held."""
    found = {tag: json.loads(j) for tag, j in (line.split(" ", 1) for line in text.splitlines() if line.startswith(("@@PEAK {", "@@INIT {")))}
    peak, start = found["@@PEAK"]["peak"], found["@@INIT"]
    if peak < row["heap"] + row["pool"]:
        raise Fault(f"{what}: a peak of {peak} bytes under the {row['heap'] + row['pool']} held")
    return {"peak": peak, "initOver": start["heap_peak"] + start["pool_peak"] - chip["internal_after_init"] - chip["pool_used_after_init"]}


def chip_row(text, shot, what):
    """The row of `shot` and the free internal RAM of the program, from a complete boot."""
    lines = [line.split(" ", 1) for line in text.splitlines() if line.startswith(("@@SCREEN {", "@@CHIP {"))]
    row = next((r for tag, r in ((t, json.loads(j)) for t, j in lines) if tag == "@@SCREEN" and r["name"] == shot and "heap" in r), None)
    if not row or "@@DONE" not in text or "@@REFUSED" in text:
        raise Fault(f"{what}: no complete row:\n{text[-1500:]}")
    chip = next(json.loads(j) for tag, j in lines if tag == "@@CHIP")
    return dict(row, free=chip["internal_free"], poolInit=chip["pool_used_after_init"], **peak_of(text, row, chip, what))


def chip_shot(out, arm, name, shot, log, document=None):
    if arm == "lumilang" and shot == "list200":
        raise Fault(ROW_LIMIT)   # holds_all() finds it on the host, with the same engine
    return chip_row(emulate(chip_build(out, arm, shot, log, document), out / f"qemu.{arm}.{name}.serial"), shot, f"ram {arm} {name}")


RAM94 = {"c94": "c", "own94": "c", "xml94": "xml", "xmlown94": "xmlown"}   # arm: FAIR_ARM of the flash project, built for one screen's RAM
RAM_SHOTS = {"clock": "value", "keypad": "grid24", **{f"list{count}": f"list{count}" for count in GROWN}, "dial": "scale41",
             "buttons": "buttons"}
EMBEDDED = ("dial", "buttons")   # the screens LumiLang's chip arm has no generator for: the host arm's document, embedded


def ram_documents(out, tmp):
    """The LumiLang documents of the dial and the buttons, as the host arm builds them for the instruction rows."""
    import suite
    bindir = build_host(out, ("lumilang",))
    documents = {}
    for name in EMBEDDED:
        case = {"id": name, "screen": RAM_SHOTS[name], "n": 12 if name == "buttons" else 1, "op": "build"}
        documents[name] = out / f"ram.{name}" / "cmp_doc.json"
        documents[name].parent.mkdir(exist_ok=True)
        sys.path[:0] = [str(ROOT / "lumilang")]
        import libdoc
        documents[name].write_bytes(Path(libdoc.resolved_path(suite.generated_document(case, bindir / "cmp.lumilang.os", tmp), tmp)).read_bytes())
    return documents


def ram94_build(out, project, arm, shot, log):
    """The flash project's LVGL 9.4 program with lvglcmp's chip driver in it (the same measurement as the 9.6 arms), for `shot` alone."""
    import lumilangmin
    own, rows = arm.startswith(("own", "xmlown")), int(shot[4:]) if shot.startswith("list") else 50
    xml = out / f"ram.xml.{rows}"
    shutil.rmtree(xml, ignore_errors=True)
    with tempfile.TemporaryDirectory() as tmp:
        shutil.copytree(xml_of(rows, tmp), xml)
    long = shot.startswith("list")
    tree = out / f"ram94.{arm}{'.pool' if long else ''}"
    fragments = [ROOT / f for f in lumilangmin.CHIPS["esp32c3"]["fragments"] + ["lumilang/minimal/sdkconfig.minimal",
                                                                             "lumilang/minimal/sdkconfig.size"]]
    fragments += [FLASH / "sdkconfig.product", project / "sdkconfig.lvgl", project / f"sdkconfig.{'xml' if arm.startswith('xml') else 'c'}",
                  project / "sdkconfig.ram"]
    fragments += [CMP / "chip" / "sdkconfig.peak"] + ([SCREENS / "sdkconfig.own"] if own else []) + ([project / "sdkconfig.ram-long"] if long else [])
    return image_of(project, tree, fragments, log,
                    {"FAIR_ARM": RAM94[arm], "RAM_SHOT": shot, "RAM_OWN": str(int(own)), "RAM_XML_DIR": str(xml), "VERSUS_ROOT": str(ROOT),
                     "FAIR_CLIMATE": ""})


def stage_ram(out, figures, tmp):
    log = out / "ram-build.log"
    if not (ROOT / "panel" / "sets" / "esp32c3-4mb" / "ship" / "sdkconfig").exists():
        idf(f"cd {ROOT} && python3 plugin/plugc.py --target esp32c3-4mb build launcher --name ship", log)
    import lvglcensus
    inside = sum(module["flash"] for module in lvglcensus.measure(ROOT / "panel" / "sets" / "esp32c3-4mb" / "ship" / "build").values())
    figures["inside"] = {"esp32c3": inside, "what": "LVGL in the panel's own firmware, code and read-only data [esp32c3-4mb link]"}
    documents = ram_documents(out, tmp)
    linked = {}
    shots = {**ram_shots96(out, log, documents, linked), **ram_shots94(out, log, linked)}
    ram_pictures(shots)
    figures["ram"] = dict(ram_figures(shots), faces=same_faces(linked, "ram"), what=RAM_WHAT)


RAM_WHAT = ("bytes a screen takes, heap + LVGL pool, each screen the first after start; lumilang, lvgl, own on LVGL 9.6; lvgl94, own94, "
            "xml, xmlown on 9.4; C and XML keys and rows share one style; own = lv_buttonmatrix and lv_table; an XML screen's figure "
            "includes registering its file; engine = free internal RAM with the raw 9.6 program less with LumiLang's, enginePool = what "
            "LumiLang holds in LVGL's pool on top after start; xmlEngine, xmlEnginePool = the same for XML's program against C's, both 9.4 "
            "[QEMU esp32c3]")


def ram_arm_shots(arm):
    """The screens of one arm: an arm of LVGL's own widgets has none for the clock and the dial, which have no part they draw."""
    own = arm.startswith(("own", "xmlown"))
    return [(name, shot) for name, shot in RAM_SHOTS.items() if not (own and name in ("clock", "dial"))]


def ram_shots96(out, log, documents, linked):
    """{(arm, screen): row} of LumiLang and C on 9.6; each program's faces into `linked`."""
    shots = {}
    for arm in ("lumilang", "raw", "own"):
        for name, shot in ram_arm_shots(arm):
            taken = (out, arm, name, shot, log, documents.get(name))
            shots[arm, name] = or_row_limit(f"ram {arm} {name}", chip_shot, *taken) if name == f"list{GROWN[-1]}" else chip_shot(*taken)
            if "failed" not in shots[arm, name]:
                pool = ".pool" if arm != "lumilang" and shot.startswith("list") else ""
                linked[f"{arm} {name}"] = faces(out / f"chip.{arm}{pool}")
    return shots


def ram_shots94(out, log, linked):
    """The same of C and XML on 9.4."""
    shots = {}
    with fair_programs(out) as project:
        for arm in RAM94:
            for name, shot in ram_arm_shots(arm):
                image = ram94_build(out, project, arm, shot, log)
                shots[arm, name] = chip_row(emulate(image, out / f"qemu.{arm}.{name}.serial"), shot, f"ram {arm} {name}")
                linked[f"{arm} {name}"] = faces(image.parent)
    return shots


def ram_pictures(shots):
    """The arms of one comparison drew one picture on the chip."""
    pairs = [("lumilang", "raw", name) for name in ("clock", "keypad", "list10", "list50", "buttons")]
    pairs += [(c, xml, name) for c, xml in (("c94", "xml94"), ("own94", "xmlown94")) for name in RAM_SHOTS if (c, name) in shots]
    for one, other, name in pairs:
        if shots[one, name]["hash"] != shots[other, name]["hash"]:
            raise Fault(f"picture case: {name} differs on the chip between {one} and {other}: {shots[one, name]['hash']} {shots[other, name]['hash']}")


def ram_figures(shots):
    """Held and peak of every screen, and what each side takes once."""
    keys = {"lumilang": "lumilang", "raw": "lvgl", "own": "own", "c94": "lvgl94", "own94": "own94", "xml94": "xml", "xmlown94": "xmlown"}

    def table(figure):
        return {name: {keys[arm]: row if "failed" in row else figure(row) for (arm, shown), row in shots.items() if shown == name}
                for name in RAM_SHOTS}
    ram = table(lambda row: row["heap"] + row["pool"])
    ram["peak"] = table(lambda row: row["peak"])
    for key, pool, side, base in (("engine", "enginePool", "lumilang", "raw"), ("xmlEngine", "xmlEnginePool", "xml94", "c94")):
        mine, theirs = shots[side, "clock"], shots[base, "clock"]
        ram[key] = theirs["free"] - mine["free"]
        ram[pool] = mine["poolInit"] - theirs["poolInit"]
        # at its peak: what is held once, and what starting took above that on the one side less on the other
        ram["peak"][key] = ram[key] + ram[pool] + mine["initOver"] - theirs["initOver"]
    return ram


# ---------------------------------------------------------------- flash, linked images

def census(tree):
    """Code and read-only data of one linked image: LVGL, the engine, fonts, documents and the program's own code."""
    import lumilangcensus
    import lvglcensus
    linked, _ = lvglcensus.map_sections((tree / "panel.map").read_text(errors="replace"))
    program = collections.Counter()
    for where, sections in linked.items():
        member = lvglcensus.member_name(where)
        if "libmain.a(" not in where:
            continue
        key = ("fonts" if member.startswith(("hearth_", "icons_")) else
               "documents" if member.endswith((".json.S.obj", ".xml.S.obj")) else "main")
        program[key] += sum(size for size, flash in sections.values() if flash)
    total = collections.Counter({"lvgl": sum(m["flash"] for m in lvglcensus.measure(tree).values()), "engine": 0, "fonts": 0, **program})
    if any(lumilangcensus.ENGINE_ARCHIVE.search(w) for w in linked):
        for part, size in lumilangcensus.measure(tree, lumilangcensus.LUMILANG, split=True)[0].items():
            total["fonts" if re.match(r"^(hearth|icons)_", part) else "engine"] += size
    total["total"] = sum(total.values())
    return dict(total)


FACE = re.compile(r"^((?:hearth|icons|mono_[a-z])_\w+_\d+|lv_font_(?:montserrat|unscii|dejavu|simsun|source_han)\w*_\d+\w*?)\.c")
GLYPHS = re.compile(r"glyph_bitmap|glyph_dsc|unicode_list|glyph_id_ofs|cmaps|kern")


def faces(tree):
    """{face: bytes of its glyph tables} a linked image holds, from its link map: the same name and bytes is the same size and glyph set."""
    import lvglcensus
    linked, _ = lvglcensus.map_sections((tree / "panel.map").read_text(errors="replace"))
    found = collections.Counter()
    for where, sections in linked.items():
        face = FACE.match(lvglcensus.member_name(where))
        if face and any(size for size, flash in sections.values() if flash):
            found[face.group(1)] += sum(size for name, (size, flash) in sections.items() if flash and GLYPHS.search(name))
    return dict(found)


def same_faces(sets, what):
    """Every arm of a comparison links the same faces with the same glyphs; returns them."""
    first = next(iter(sets))
    apart = {arm: sorted(set(found.items()) ^ set(sets[first].items())) for arm, found in sets.items() if found != sets[first]}
    if apart or not sets[first]:
        raise Fault(f"fonts case: {what}: the arms link different fonts than {first} {sorted(sets[first])}: {apart}")
    return sets[first]


def faces_case():
    """6. LumiLang's programs once carried a face the others did not: a difference must stop the run."""
    same_faces({"a": {"hearth_title_22": 1}, "b": {"hearth_title_22": 1}}, "faces case")
    for other in ({"hearth_title_22": 1, "hearth_caption_12": 1}, {"hearth_title_22": 2}, {}):
        try:
            same_faces({"a": {"hearth_title_22": 1}, "b": other}, "faces case")
        except Fault:
            continue
        raise Fault(f"faces case: {other} passed as the same fonts")


def statics(tree):
    """Static RAM (.data + .bss) of one linked image: LVGL, the engine and the program, without LVGL's pool and the band buffer, which all have alike."""
    import lumilangcensus
    import lvglcensus
    linked, _ = lvglcensus.map_sections((tree / "panel.map").read_text(errors="replace"))
    ours = [sections for where, sections in linked.items()
            if "libmain.a(" in where or "lvgl" in where or lumilangcensus.ENGINE_ARCHIVE.search(where)]
    return sum(size for sections in ours for name, (size, flash) in sections.items()
               if not flash and re.match(r"\.s?(data|bss)|COMMON", name) and not re.search(r"\.(work_mem_int|s_band)\b", name))


PARTS = ("LUMILANG_MINIMAL=1 LUMILANG_SHAPES=1 LUMILANG_LINES=1 LUMILANG_SCENE3D=0 LUMILANG_ROUTES=0 LUMILANG_FLOWS=0 "
         "LUMILANG_PATHS=0 LUMILANG_SHAPE_TEXT=1 LUMILANG_CONTROLS=1 LUMILANG_SLIDER=0 LUMILANG_BAR=0 LUMILANG_TOGGLE=0 "
         "LUMILANG_ARC=1 LUMILANG_SCROLL=1 LUMILANG_LISTS=1 LUMILANG_MATH=1 LUMILANG_FACE_TITLE_22=1 LUMILANG_FACE_LABEL_14=1 "
         "LUMILANG_FACE_BODY_17=1")


CLIMATE_PARTS = (" LUMILANG_FACE_NUMERAL_44=1 LUMILANG_FACE_MONTSERRAT_14=0 LUMILANG_FILL_KEYS=1 LUMILANG_COMPONENTS=1 LUMILANG_EASE=1 "
                 "LUMILANG_DRAG=1 LUMILANG_DRAG_FLING=0 LUMILANG_DRAG_SPRING=0 LUMILANG_DRAG_THRESHOLD=0 LUMILANG_DRAG_EASE=0")


def fair_project():
    """lumilang/fairmin: the engine's own minimal program with the four documents and a main of ours. Inside the tree, removed after."""
    source, fair = ROOT / "lumilang" / "minimal", ROOT / "lumilang" / "fairmin"
    if fair.exists():
        raise Fault(f"{fair} exists already: remove it first")
    shutil.copytree(source, fair, ignore=shutil.ignore_patterns("build.*"))
    (fair / "main" / "minimal_main.c").unlink()
    for source_file in (FLASH / "lumilang" / "fair_main.c", FLASH / "fair_common.h"):
        shutil.copy(source_file, fair / "main")
    cmake = fair / "main" / "CMakeLists.txt"
    embed = " ".join(f"{FLASH}/docs/{n}.{kind}.json" for n in ("value", "keypad", "list", "dial") for kind in ("lumi", "state"))
    more = " ".join(f"{CLIMATE}/climate.{kind}.json" for kind in ("lumi", "state"))
    text = cmake.read_text()
    wanted = ('"minimal_main.c"', 'EMBED_TXTFILES "../minimal.lumi.json" "../minimal.state.json"')
    if not all(w in text for w in wanted):
        raise Fault(f"{cmake}: the minimal program changed; adapt fair_project()")
    text = text.replace(wanted[0], '"fair_main.c"').replace(wanted[1], f"EMBED_TXTFILES {embed} ${{climate}}")
    cmake.write_text(f"""if("$ENV{{FAIR_CLIMATE}}")
    set(climate {more})
endif()
{text}
target_compile_definitions(${{COMPONENT_LIB}} PRIVATE FAIR_CLIMATE=0$ENV{{FAIR_CLIMATE}})
if(NOT "$ENV{{FAIR_PEAK}}" STREQUAL "")   # the room screen's RAM run (ram_peak.h), not the flash one
    target_compile_definitions(${{COMPONENT_LIB}} PRIVATE FAIR_PEAK=1)
    target_include_directories(${{COMPONENT_LIB}} PRIVATE {CMP})
    target_link_libraries(${{COMPONENT_LIB}} INTERFACE "-Wl,--wrap=lv_malloc_core" "-Wl,--wrap=lv_realloc_core")
endif()
""")
    return fair


@contextlib.contextmanager
def fair_programs(out):
    """The two flash projects of the page, a copy each, removed after."""
    import lumilangmin
    import lvglcensus
    lvglcensus.MODULES[:0] = [(r"libs/expat/", "xml-expat", None), (r"others/xml/parsers/lv_xml_(\w+)_parser", "xml-parser-{name}", None),
                              (r"others/xml/(lv_xml\w*)\.c", "xml-engine:{name}", None),
                              (r"others/observer|core/lv_observer", "observer", None)]
    os.environ["VERSUS_ROOT"] = str(ROOT)
    fair = fair_project()
    try:
        lumilangmin.PROJECT = fair
        xml = out / "xml94"
        shutil.copytree(FLASH / "xml94", xml, dirs_exist_ok=True)
        for header in (FLASH / "fair_common.h", SCREENS / "ground.h"):
            shutil.copy(header, xml / "main")
        yield xml
    finally:
        shutil.rmtree(fair)


def fair_images(out, xml, chip, climate=False, peak=False):
    """{arm: build tree} of the four screens as a program, LumiLang, LVGL 9.4 with XML and in C; `climate`: with the room-climate screen too."""
    import lumilangmin
    os.environ["FAIR_CLIMATE"] = "1" if climate else ""
    os.environ["FAIR_PEAK"] = "1" if peak else ""
    tail = (".climate" if climate else "") + (".peak" if peak else "")
    parts = {"LUMILANG_PARTS": PARTS + CLIMATE_PARTS, "PANEL_FILL": "1"} if climate else {"LUMILANG_PARTS": PARTS}   # 1: the panel's own on an esp32c3
    watched = [str(CMP / "chip" / "sdkconfig.peak")] if peak else []
    lumilangmin.ARMS["fair"] = [*lumilangmin.ARMS["size"], str(FLASH / "sdkconfig.product"), *watched]
    trees = {"lumilang": lumilangmin.build(chip, "fair", parts=parts, name=f"{chip}.fair{tail}")}
    for arm, key in (("xml", "xml94"), ("c", "c94"), *([] if climate else [("xmlown", "xmlown94")])):
        fragments = [str(ROOT / f) for f in lumilangmin.CHIPS[chip]["fragments"]
                     + ["lumilang/minimal/sdkconfig.minimal", "lumilang/minimal/sdkconfig.size"]]
        fragments += [*watched, str(FLASH / "sdkconfig.product"), str(xml / "sdkconfig.lvgl")] + ([str(xml / "sdkconfig.climate")] if climate else [])
        fragments += [str(xml / "sdkconfig.xml"), str(SCREENS / "sdkconfig.own")] if arm == "xmlown" else [str(xml / f"sdkconfig.{arm}")]
        tree = trees[key] = xml / f"build.{chip}.{arm}{tail}"
        shutil.rmtree(tree, ignore_errors=True)
        common = f"-B {tree} -D SDKCONFIG={tree}/sdkconfig -D 'SDKCONFIG_DEFAULTS={';'.join(fragments)}'"
        idf(f"cd {xml} && idf.py {common} set-target {chip} && idf.py {common} build", out / f"flash.{chip}.{arm}{tail}.log", {"FAIR_ARM": arm})
    return trees


def started(out, tree, name):
    """What a flash program prints on an emulated ESP32-C3."""
    image = out / f"{name}.bin"
    idf(f"cd {tree} && python -m esptool --chip esp32c3 merge-bin --pad-to-size 4MB -o {image} @flash_args", out / "started.log")
    text = emulate(image, out / f"qemu.{name}.serial", r'"done":1|abort\(|Guru|LVGL assert')
    if '"done":1' not in text:
        raise Fault(f"{name}: the program did not run to its end:\n{text[-800:]}")
    return text


def stage_flash(out, figures, tmp):
    flash = {}
    with fair_programs(out) as xml:
        for chip in ("esp32c3", "esp32s3"):
            trees = fair_images(out, xml, chip)
            if chip == "esp32c3":   # no other stage starts this program
                text = started(out, trees["xmlown94"], "xmlown94")
                if text.count('"loaded":0') != 4 or "refused" in text:
                    raise Fault(f"flash xmlown94: a screen did not load:\n{text[-800:]}")
            rows = {key: census(tree) for key, tree in trees.items()}
            flash.setdefault("faces", {})[chip] = same_faces({key: faces(tree) for key, tree in trees.items()}, f"flash {chip}")
            image = (trees["c94"] / "panel.bin").read_bytes()
            flash.setdefault("firmware", {})[chip] = {"bytes": len(image), "deflated": deflated(image)}
            flash[chip] = {arm: row["total"] for arm, row in rows.items()}
            flash.setdefault("parts", {})[chip] = rows
    c3 = flash["parts"]["esp32c3"]
    flash["moreFonts"] = c3["lumilang"]["fonts"] - c3["c94"]["fonts"]
    flash["firmwareWhat"] = "the C program as a firmware file with ESP-IDF, no network code: what a changed C screen has to send"
    flash["what"] = ("code and read-only data of the linked image: LVGL, engine, fonts, documents and the program, without ESP-IDF; "
                     "four screens (clock, keypad, list, dial); LumiLang and LVGL 9.4 (XML, C, and XML with lv_buttonmatrix and lv_table), -Os [chip link]")
    figures["flash"] = flash


# ---------------------------------------------------------------- the room-climate screen

def ring(half_degrees):
    """The middle of the dial's band at a target, in half degrees: 270 degrees of ring from 16 to 26."""
    angle = math.radians(135 + 27 * (half_degrees / 2 - 16))
    return round(102 + 86 * math.cos(angle)), round(104 + 86 * math.sin(angle))


CLIMATE_FRAMES = 30


def climate_case(name, tmp):
    """One scenario of README.md "The room-climate screen": drawn in bands, only what changed, as the board does."""
    base = {"id": f"climate-{name}", "screen": "value", "n": 1}
    if name in ("build", "draw"):
        return dict(base, op=name)
    if name == "value":
        return dict(base, op="steps", iters=CLIMATE_FRAMES)
    if name == "smoke":
        return dict(base, op="fling", scroll=0, touch=f"wait {CLIMATE_FRAMES}")
    turns = [44 + step if step <= 7 else 58 - step for step in range(15)] * 2   # 22 up to 25.5 and back, twice: half a degree a frame
    path = [ring(half) for half in turns]
    return dict(base, op="fling", scroll=0, touch_before="down %d %d;hold 2" % ring(43), touch=";".join(f"move {x} {y} 1" for x, y in path))


def climate_frames(case, arm, binary, files, tmp):
    """Every frame of a running screen a region of its own: the mean of all, the worst, and how many of them drew something."""
    import lists
    toggle = "bench_step" if case["op"] == "steps" else "bench_fling_frame"
    text = counted(case, binary, tmp, toggle, f"--dump-after={toggle}", extra=files)[1]
    rows = [json.loads(line.split(" ", 1)[1]) for line in text.splitlines() if line.startswith("@@FRAME ")]
    dumps = sorted(Path(tmp).glob("counted.cg.*"), key=lambda path: int(path.suffix[1:]))[:len(rows)]
    if len(rows) != CLIMATE_FRAMES or len(dumps) != CLIMATE_FRAMES:
        raise Fault(f"{case['id']} {arm}: {len(rows)} frames, {len(dumps)} profiles")
    frames = [lists.total_ir(path) - lists.flush_ir(path) for path in dumps]
    return {"frame": sum(frames) // len(frames), "worst": max(frames), "drawn": sum(row["flushes"] > 0 for row in rows)}


CLIMATE_WARM = 260   # tenths of a degree, over every target the dial reaches: the chimney does not smoke


def climate_states(tmp, tenths):
    """The document's state with this measured temperature, and with one a tenth higher."""
    state = json.loads((CLIMATE / "climate.state.json").read_text())
    paths = [Path(tmp) / name for name in (f"climate.{tenths}", f"climate.{tenths + 1}")]
    for path, now in zip(paths, (tenths / 10, (tenths + 1) / 10)):
        path.write_text(json.dumps(dict(state, now=now), separators=(",", ":"), ensure_ascii=False))
    return paths


def climate_alive(arm, frames):
    """Refuses a control whose picture is that of the same gesture on an empty spot, or that of another control."""
    controls = [name for name in frames if name != "none" and "idle" not in name]
    dead = [name for name in controls if frames[name] == frames["idle turn" if name in ("warmer", "colder") else "idle tap"]]
    if frames["other idle tap"] != frames["idle tap"]:
        raise Fault(f"climate {arm}: two taps on empty spots differ, so a control that does nothing would pass")
    if dead or len({frames[name] for name in controls}) != len(controls):
        raise Fault(f"climate {arm}: a control does nothing or the same as another: {dead}")


def climate_controls(arm, binary, files, tmp):
    """Every control through the pointer; returns the picture after each. A control must change more than the same gesture on an
    empty spot, which moves the smoke on by as many frames; a second empty spot must not, or the check would see nothing."""
    tap = "down {} {};hold 2;up"
    empty = "down 340 60;" + ";".join(f"move {340 + 2 * step} 60 1" for step in range(1, 9)) + ";hold 2;up"   # climate_turn's frames, on the curve
    gestures = {"none": "wait 1", "idle tap": tap.format(340, 60), "other idle tap": tap.format(240, 24), "idle turn": empty,
                "warmer": climate_turn(43, 48), "colder": climate_turn(43, 38), **{
        name: tap.format(x, y) for name, x, y in (("kitchen", 310, 168), ("bath", 444, 168), ("bedroom", 310, 234), ("study", 444, 234),
                                                  ("eco", 310, 286), ("night", 374, 286), ("away", 438, 286))}}
    frames = {}
    for name, gesture in gestures.items():
        frame = Path(tmp) / f"control.{arm}.{name}.fb"
        text = run([binary, "--screen", "value", "--op", "touch", "--touch", gesture, "--fb", frame, *files])
        if "@@REFUSED" in text:
            raise Fault(f"climate {name} {arm}: refused")
        frames[name] = frame.read_bytes()
    climate_alive(arm, frames)
    return frames


def climate_turn(start, end):
    points = [ring(start + (end - start) * step / 8) for step in range(9)]
    return "down %d %d;" % points[0] + ";".join(f"move {x} {y} 1" for x, y in points[1:]) + ";hold 2;up"


def far_pixels(one, other):
    """Pixels of two frames more than 24 of 255 apart in a channel."""
    return sum(any(abs(one[at + channel] - other[at + channel]) > 24 for channel in range(3)) for at in range(0, len(one), 3))


def stage_climate(out, figures, tmp):
    import suite
    suite.need_valgrind()
    suite.TOGGLE["fling"] = "bench_fling_frame"
    bindir = build_host(out, ("lumilang", *CLIMATE_ARMS))
    lookup_case(bindir, tmp)
    sys.path[:0] = [str(ROOT / "lumilang")]
    import libdoc
    states = {name: climate_states(tmp, tenths) for name, tenths in (("cold", 208), ("warm", CLIMATE_WARM))}
    document = libdoc.resolved_path(CLIMATE / "climate.lumi.json", tmp)
    warm, files = ({"lumilang": ["--doc", str(document), "--state-file", str(states[name][0]), "--state2-file", str(states[name][1])],
                    "climate96": [], "climatexml": []} for name in ("warm", "cold"))
    binary = {arm: bindir / f"cmp.{arm}.os" for arm in files}
    pictures = {arm: climate_controls(arm, binary[arm], files[arm], tmp) for arm in files}
    if pictures["climate96"] != pictures["climatexml"]:
        raise Fault("climate: the C and the XML version draw different pictures")
    host = {}
    for arm in files:
        built = first_picture(climate_case("build", tmp), binary[arm], tmp, extra=[*files[arm], "--bands"])
        host[arm] = dict(built, smoke=climate_frames(climate_case("smoke", tmp), arm, binary[arm], [*files[arm], "--bands"], tmp))
        os.environ["CLIMATE_NOW"] = str(CLIMATE_WARM)   # the smoke has its own row and would be most of the difference in these
        still = climate_frames(climate_case("smoke", tmp), arm, binary[arm], [*warm[arm], "--bands"], tmp)
        host[arm].update({name: climate_frames(climate_case(name, tmp), arm, binary[arm], [*warm[arm], "--bands"], tmp) for name in ("dial", "value")})
        del os.environ["CLIMATE_NOW"]
        if still["drawn"]:
            raise Fault(f"climate {arm}: {still['drawn']} of {CLIMATE_FRAMES} frames drew something with no smoke and nothing changing")
    differs = far_pixels(pictures["lumilang"]["none"], pictures["climate96"]["none"])
    figures["climate"] = {"host": host, "pixelsApart": differs, "docs": climate_docs(),
                          "what": f"the room-climate screen, {WIDTH}x{HEIGHT}, drawn in eighths, only what changed; build and first picture; the mean and worst of "
                                  f"{CLIMATE_FRAMES} frames, 33 ms apart, with the smoke alone, while the dial turns half a degree a frame, and "
                                  "while the measured temperature changes in each, these two without smoke; less the pixel copy; C on LVGL 9.6, XML on 9.4 [host, Ir]; "
                                  "pixelsApart = pixels of the still picture more than 24 of 255 apart, LumiLang and C"}


def shot_of(text, name):
    """The picture a flash program printed of one screen, as RGB bytes (fair_common.h: rows of RGB565 runs)."""
    frame = bytearray(WIDTH * HEIGHT * 3)
    rows = text.split(f"@@SHOT {name}\n", 1)[1].split("@@FAIR", 1)[0]
    for line in rows.splitlines():
        row, at, *runs = line.split()[1:]
        place = (int(row) * WIDTH + int(at)) * 3
        for run_of in runs:
            colour, long = run_of.split("*")
            value = int(colour, 16)
            pixel = bytes(((value >> 11) * 255 // 31, (value >> 5 & 63) * 255 // 63, (value & 31) * 255 // 31))
            frame[place:place + 3 * int(long)] = pixel * int(long)
            place += 3 * int(long)
    return bytes(frame)


def room_faces(plain, more):
    """The faces of the room screen's programs and of the same without it, alike in every arm of each."""
    return {name: same_faces({arm: faces(tree) for arm, tree in trees.items() if arm in more}, f"climate {name}")
            for name, trees in (("without", plain), ("with", more))}


def room_peaks(out, xml, static):
    """{arm: the room screen's peak RAM}, from programs built to watch it."""
    peaks = {}
    for arm, tree in fair_images(out, xml, "esp32c3", climate=True, peak=True).items():
        found = re.search(r'"screen":"climate","peak":(\d+)', started(out, tree, f"climate.peak.{arm}"))
        if not found:
            raise Fault(f"climate {arm}: no peak")
        peaks[arm] = int(found.group(1)) + static[arm]
    return peaks


def stage_climate_chip(out, figures, tmp):
    with fair_programs(out) as xml:
        plain, more = (fair_images(out, xml, "esp32c3", climate) for climate in (False, True))
        rows = {arm: {"without": census(plain[arm]), "with": census(more[arm])} for arm in more}
        linked = room_faces(plain, more)
        ram, shots = {}, {}
        static = {arm: statics(more[arm]) - statics(plain[arm]) for arm in more}
        peaks = room_peaks(out, xml, static)
        for arm, tree in more.items():
            text = started(out, tree, f"climate.{arm}")
            found = re.search(r'"screen":"climate","ram":(\d+)', text)
            if not found or '"done":1' not in text or "refused" in text or re.search(r'"loaded":[^0]', text):
                raise Fault(f"climate {arm}: the program did not run to its end:\n{text[-800:]}")
            ram[arm] = int(found.group(1)) + static[arm]
            shots[arm] = shot_of(text, "climate")
    apart = {arm: far_pixels(shots["lumilang"], shot) for arm, shot in shots.items()}
    if max(apart.values()) > WIDTH * HEIGHT // 50:   # a part left out of a program draws something else, or nothing
        raise Fault(f"climate: the programs draw different pictures: {apart} pixels")
    figures["climateChip"] = {
        "faces": linked, "pixelsApart": apart, "flash": {arm: row["with"]["total"] - row["without"]["total"] for arm, row in rows.items()}, "parts": rows, "ram": ram, "ramPeak": peaks, "static": static,
        "what": "the room-climate screen, LumiLang and LVGL 9.4 (XML, C): flash = what it adds to the program of the four screens, "
                "code, widgets, fonts and documents [esp32c3 link]; ram = heap + LVGL pool + static RAM it takes as the first screen "
                "after start, with all it registers; static = the static part [QEMU esp32c3]"}


def climate_docs():
    sources = {"lumilang": ["climate.lumi.json"], "xml": ["xml/room.xml", "xml/climate.xml"], "xmlC": ["climate_xml.c", "climate_shared.c"],
               "c": ["climate.c", "climate_shared.c"]}
    return {form: sizes_of([CLIMATE / file for file in files], form) for form, files in sources.items()}


# ---------------------------------------------------------------- document size

def deflated(data):
    packer = zlib.compressobj(9, zlib.DEFLATED, -15)
    return len(packer.compress(data) + packer.flush())


def tight(text, form):
    """A file as it is sent: no line breaks or indents."""
    return json.dumps(json.loads(text), separators=(",", ":"), ensure_ascii=False) if form == "lumilang" else re.sub(r"\s+", " ", text).strip()


def sizes_of(files, form):
    text = "".join(file.read_text() for file in files)
    sent = "".join(tight(file.read_text(), form) for file in files) if form in ("lumilang", "xml", "xmlown") else text
    return {"lines": text.count("\n"), "bytes": len(text.encode()), "deflated": deflated(text.encode()), "sent": deflated(sent.encode())}


def stage_docs(out, figures, tmp):
    sources = {"clock": {"lumilang": ["lumi/value.json"], "xml": ["xml/clock.xml"]},
               "keypad": {"lumilang": ["lumi/grid.json"], "xml": ["xml/keypad.xml"], "xmlown": ["xml/own/keypad.xml"]},
               "list": {"lumilang": ["lumi/list.json"], "xml": ["xml/list.xml"], "xmlown": ["xml/own/list.xml"]}}
    docs = {}
    for name, forms in sources.items():
        docs[name] = {}
        for form, files in forms.items():
            docs[name][form] = sizes_of([SCREENS / f for f in files], form)
    docs["what"] = "the measured source files: lines, bytes and raw deflate bytes as they are; sent = deflated without line breaks and indents"
    figures["docs"] = docs


# ---------------------------------------------------------------- provenance

def first_line(argv):
    try:
        done = subprocess.run(argv, capture_output=True, text=True)
        return None if done.returncode else done.stdout.strip().splitlines()[0]
    except (OSError, IndexError):
        return None


def provenance():
    def commit(where):
        sha = first_line(["git", "-C", str(where), "rev-parse", "HEAD"])
        dirty = first_line(["git", "-C", str(where), "status", "--porcelain", "-uno", "--ignore-submodules=all"])
        return f"{sha}{'+changes' if dirty else ''}"
    version = None
    try:
        import harness
        header = (Path(harness.LVGL_DEP.require()) / "include" / "lvgl" / "lv_version.h").read_text()
        version = ".".join(re.search(rf"LVGL_VERSION_{p}\s+(\d+)", header).group(1) for p in ("MAJOR", "MINOR", "PATCH"))
    except Exception:  # the stages that need LVGL fail on their own
        pass
    idf_path = os.environ.get("IDF_PATH", "")
    return {"date": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%MZ"), "firmware": commit(ROOT),
            "engine": commit(ROOT / "lumilang-engine"), "lvgl": version, "lvglXml": LVGL94_TAG[1:], "opt": OPT,
            "cc": first_line(["gcc", "--version"]), "valgrind": first_line(["valgrind", "--version"]),
            "idf": first_line(["git", "-C", idf_path, "describe", "--tags"]) if idf_path else None,
            "qemu": first_line([str(p) for p in sorted(Path("/opt/esp/tools/qemu-riscv32").glob("*/qemu/bin/qemu-system-riscv32"))[:1]]
                               + ["--version"]),
            "screens": hashlib.sha256(b"".join(p.read_bytes() for p in sorted([*SCREENS.rglob("*"), *FLASH.rglob("*"), *CLIMATE.rglob("*")])
                                               if p.is_file())).hexdigest()[:16]}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("stage", choices=("all", "check", "host", "rows", "ram", "flash", "docs", "climate", "climate-chip"))
    parser.add_argument("--out", type=Path, default=Path("/tmp/versus"))
    options = parser.parse_args()
    out = options.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        if options.stage == "check":
            known_cases(build_host(out, ("lumilang", "c96", "own96")), tmp)
            return
        target = out / "figures.json"
        figures = json.loads(target.read_text()) if target.exists() else {}
        for stage in ("docs", "host", "rows", "ram", "flash", "climate", "climate-chip") if options.stage == "all" else (options.stage,):
            {"host": stage_host, "rows": stage_rows, "ram": stage_ram, "flash": stage_flash, "docs": stage_docs,
             "climate": stage_climate, "climate-chip": stage_climate_chip}[stage](out, figures, tmp)
            figures.setdefault("provenance", {})[stage] = provenance()
            figures["measured"] = figures["provenance"][stage]["date"][:10]
            target.write_text(json.dumps(figures, indent=1) + "\n")
            print(f"{stage}: written to {target}")


if __name__ == "__main__":
    main()
