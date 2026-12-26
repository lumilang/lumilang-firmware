#!/usr/bin/env python3
"""The figures of the LumiLang-against-LVGL comparison page, measured by one command.

    python3 panel/test/lvglcmp/versus/versus.py all   [--out DIR]   # in a lab: every stage, writes DIR/figures.json
    python3 panel/test/lvglcmp/versus/versus.py check [--out DIR]   # the instrument against known cases, no valgrind or ESP-IDF
    ... host | ram | flash | docs                                   # one stage, merged into DIR/figures.json

What is compared, what each figure means and what went wrong before: README.md beside this file.
"""
import argparse
import collections
import datetime
import hashlib
import json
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
sys.path[:0] = [str(CMP), str(ROOT / "plugin" / "host"), str(ROOT / "tools")]

SCREEN = {"clock": ("value", 1), "keypad": ("grid", 24), "list": ("list", 50)}
C_ARMS = ("c96", "c94", "xml94")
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

def lvgl94(out):
    """LVGL 9.4.0 (the last version whose XML loader is in the MIT library), configured as the 9.6 reference and built alike."""
    import harness
    home = out / "lv94"
    source = home / "lvgl"
    if not (source / "src").exists():
        run(["git", "clone", "-q", "--depth", "1", "--branch", LVGL94_TAG, "https://github.com/lvgl/lvgl", source])
    conf = Path(harness.ref_lv_config(harness.SCALE_REFERENCE)).read_text()
    conf = conf.replace("#define CONFIG_LV_MEM_SIZE_KILOBYTES 0", "#define CONFIG_LV_MEM_SIZE_KILOBYTES 96")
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
    library = home / "liblvgl94.so"
    if not library.exists():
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
    return library, flags, source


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
    for arm in ("lumilang", "stock"):
        if arm in arms:
            B.build(arm, "os", bindir, cjson, lib96)
    for arm in (a for a in C_ARMS if a in arms):
        xml = arm == "xml94"
        flags, library = harness.lv_flags(harness.SCALE_REFERENCE), lib96
        if arm != "c96":
            library, flags, _ = lvgl94(out)
        sources = B.COMMON + [SCREENS / "arm_three.c"] + ([] if xml else [SCREENS / "screens.c"]) + B.RAW_FONTS
        objects = bindir / f"obj.{arm}"
        objects.mkdir(exist_ok=True)
        built = []
        for source in sources:
            target = objects / (source.stem + ".o")
            run([harness.CC, OPT, "-std=gnu17", "-w", f"-DTHREE_XML={int(xml)}", *[f"-I{p}" for p in B.includes(cjson)], *flags,
                 "-c", source, "-o", target])
            built.append(target)
        run([harness.CC, OPT, "-o", bindir / f"cmp.{arm}.os", *built, *B.WRAPS, library, "-lm", "-pthread",
             f"-Wl,-rpath,{Path(library).parent}"])
    os.environ["THREE_XML_DIR"] = str(SCREENS / "xml")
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
    # 4. Pictures: the clock and the keypad are one picture in every arm that was built.
    for name in ("clock", "keypad"):
        screen, count = SCREEN[name]
        hashes = {arm: checked(suite.measure({"id": name, "screen": screen, "n": count, "op": "draw"}, arm, bindir, tmp, no_ir=True),
                               f"{name} {arm}")["fb"]
                  for arm in ("lumilang", *C_ARMS) if (bindir / f"cmp.{arm}.os").exists()}
        if len(set(hashes.values())) != 1:
            raise Fault(f"picture case: {name} differs between arms: {hashes}")
    print("known cases: teardown cycle, refused document, screen size, equal pictures - ok")


# ---------------------------------------------------------------- host: instructions

def flush_of(case, binary, tmp):
    """(Ir of the measured region, Ir of the harness's own pixel copy in it)."""
    import suite
    profile = f"{tmp}/flush.cg"
    run(["valgrind", "--tool=callgrind", f"--toggle-collect={suite.TOGGLE[case['op']]}", f"--callgrind-out-file={profile}", "--quiet",
         *suite.argv_for(case, binary, tmp)])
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
    bindir = build_host(out, ("lumilang", "stock", *C_ARMS))
    known_cases(bindir, tmp)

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
        theirs = checked(suite.measure(dials, "stock", bindir, tmp), "scale41-build stock")["ir"]
    finally:
        suite.SCALE_SCREENS = scales
    figures["dial"] = dict(lumilang=mine, lvgl=theirs,
                           what="instructions to build a dial of 41 ticks; LVGL is its own lv_scale on 9.6 [host]")
    drawn, copies = {}, {}
    for arm, key in (("lumilang", "lumilang"), ("c96", "lvgl")):
        screen, count = SCREEN["keypad"]
        total, flush = flush_of({"id": "keypad-draw", "screen": screen, "n": count, "op": "draw"}, bindir / f"cmp.{arm}.os", tmp)
        drawn[key], copies[key] = total - flush, flush
    if copies["lumilang"] != copies["lvgl"]:
        raise Fault(f"draw: the two sides copied different frames: {copies}")
    frame_flush = copies["lvgl"]   # one whole frame's copy, what a tap's redraws are counted in
    figures["draw"] = dict(drawn, what="instructions to draw the keypad once, less the harness's pixel copy; C on LVGL 9.6 [host]")
    plan = {s["id"]: s for s in json.loads(suite.SCENARIOS.read_text())["scenarios"]}
    change = {key: flush_free(plan["clock-change"], bindir / f"cmp.{arm}.os", tmp) for arm, key in (("lumilang", "lumilang"), ("stock", "lvgl"))}
    figures["change"] = dict({k: v[0] for k, v in change.items()},
                             what="instructions to set the clock's text, before drawing; LVGL is the harness's own C clock on 9.6 [host]")
    tap = {key: flush_of(plan["buttons-tap"], bindir / f"cmp.{arm}.os", tmp) for arm, key in (("lumilang", "lumilang"), ("stock", "lvgl"))}
    figures["tap"] = dict({k: total - flush for k, (total, flush) in tap.items()},
                          redraws={k: redraws_of(flush, frame_flush, k) for k, (total, flush) in tap.items()},
                          flushIr={k: flush for k, (total, flush) in tap.items()}, framePixels=WIDTH * HEIGHT,
                          what="instructions for one tap on a button (LVGL's own buttons on 9.6), less the pixel copy [host]")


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

def chip_build(out, arm, shot, log):
    """The lvglcmp chip app of one arm that measures `shot` alone; returns its flash image."""
    project, target = CMP / "chip", "esp32c3-4mb"
    tree = out / f"chip.{arm}"
    defaults = [ROOT / "panel" / "sets" / target / "ship" / "sdkconfig", project / "sdkconfig.chip"]
    environment = {"LVGLCMP_ARM": arm, "LVGLCMP_TIER": "1", "LVGLCMP_ONLY": shot}
    if arm == "raw":
        defaults += [project / "sdkconfig.raw0", project / "sdkconfig.raw1"]
        environment["LVGLCMP_RAW_SRCS"] = ";".join(str(SCREENS / f) for f in ("arm_three.c", "screens.c", "chip_stub.c"))
    defaults.append(project / "sdkconfig.os")
    common = f"-B {tree} -D SDKCONFIG={tree}/sdkconfig -D 'SDKCONFIG_DEFAULTS={';'.join(map(str, defaults))}'"
    first = "" if (tree / "sdkconfig").exists() else f"idf.py {common} set-target esp32c3 && "
    idf(f"cd {project} && {first}idf.py {common} reconfigure build && cd {tree} && python -m esptool --chip esp32c3 merge-bin "
        f"--fill-flash-size 4MB -o flash.bin @flash_args", log, environment)
    return tree / "flash.bin"


def emulate(image, serial):
    """The serial output of one QEMU esp32c3 boot, until the program says it is done or has crashed."""
    serial.unlink(missing_ok=True)
    emulator = sorted(Path("/opt/esp/tools/qemu-riscv32").glob("*/qemu/bin/qemu-system-riscv32"))[0]
    process = subprocess.Popen([str(emulator), "-nographic", "-M", "esp32c3", "-icount", "shift=3,sleep=off", "-drive",
                                f"file={image},if=mtd,format=raw", "-serial", f"file:{serial}", "-monitor", "none"],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(600):
            time.sleep(1)
            if serial.exists() and re.search(r"@@DONE|abort\(|Guru|LVGL assert", serial.read_text(errors="replace")):
                break
    finally:
        process.kill()
        process.wait()
    return serial.read_text(errors="replace")


def chip_row(text, shot, what):
    """The row of `shot` and the free internal RAM of the program, from a complete boot."""
    lines = [line.split(" ", 1) for line in text.splitlines() if line.startswith(("@@SCREEN {", "@@CHIP {"))]
    row = next((r for tag, r in ((t, json.loads(j)) for t, j in lines) if tag == "@@SCREEN" and r["name"] == shot and "heap" in r), None)
    if not row or "@@DONE" not in text or "@@REFUSED" in text:
        raise Fault(f"{what}: no complete row:\n{text[-1500:]}")
    return dict(row, free=next(json.loads(j)["internal_free"] for tag, j in lines if tag == "@@CHIP"))


def stage_ram(out, figures, tmp):
    log = out / "ram-build.log"
    if not (ROOT / "panel" / "sets" / "esp32c3-4mb" / "ship" / "sdkconfig").exists():
        idf(f"cd {ROOT} && python3 plugin/plugc.py --target esp32c3-4mb build launcher --name ship", log)
    shots = {}
    for arm in ("lumilang", "raw"):
        for name, shot in (("clock", "value"), ("keypad", "grid24")):
            text = emulate(chip_build(out, arm, shot, log), out / f"qemu.{arm}.{name}.serial")
            shots[arm, name] = chip_row(text, shot, f"ram {arm} {name}")
    for name in ("clock", "keypad"):
        if shots["lumilang", name]["hash"] != shots["raw", name]["hash"]:
            raise Fault(f"picture case: {name} differs on the chip: {shots['lumilang', name]['hash']} {shots['raw', name]['hash']}")
    ram = {name: {"lumilang": shots["lumilang", name]["heap"] + shots["lumilang", name]["pool"],
                  "lvgl": shots["raw", name]["heap"] + shots["raw", name]["pool"]} for name in ("clock", "keypad")}
    ram["engine"] = shots["raw", "clock"]["free"] - shots["lumilang", "clock"]["free"]
    ram["what"] = ("bytes a screen takes, heap + LVGL pool, each screen the first after start, both on LVGL 9.6, C keys share one style; "
                   "engine = free internal RAM with the raw program less with LumiLang [QEMU esp32c3]")
    figures["ram"] = ram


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


PARTS = ("LUMILANG_MINIMAL=1 LUMILANG_SHAPES=1 LUMILANG_LINES=1 LUMILANG_SCENE3D=0 LUMILANG_ROUTES=0 LUMILANG_FLOWS=0 "
         "LUMILANG_PATHS=0 LUMILANG_SHAPE_TEXT=1 LUMILANG_CONTROLS=1 LUMILANG_SLIDER=0 LUMILANG_BAR=0 LUMILANG_TOGGLE=0 "
         "LUMILANG_ARC=1 LUMILANG_SCROLL=1 LUMILANG_LISTS=1 LUMILANG_MATH=1 LUMILANG_FACE_TITLE_22=1 LUMILANG_FACE_LABEL_14=1 "
         "LUMILANG_FACE_BODY_17=1")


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
    text = cmake.read_text()
    wanted = ('"minimal_main.c"', 'EMBED_TXTFILES "../minimal.lumi.json" "../minimal.state.json"')
    if not all(w in text for w in wanted):
        raise Fault(f"{cmake}: the minimal program changed; adapt fair_project()")
    cmake.write_text(text.replace(wanted[0], '"fair_main.c"').replace(wanted[1], f"EMBED_TXTFILES {embed}"))
    return fair


def stage_flash(out, figures, tmp):
    import lumilangmin
    import lvglcensus
    lvglcensus.MODULES[:0] = [(r"libs/expat/", "xml-expat", None), (r"others/xml/parsers/lv_xml_(\w+)_parser", "xml-parser-{name}", None),
                              (r"others/xml/(lv_xml\w*)\.c", "xml-engine:{name}", None),
                              (r"others/observer|core/lv_observer", "observer", None)]
    os.environ["VERSUS_ROOT"] = str(ROOT)
    fair = fair_project()
    flash = {}
    try:
        lumilangmin.PROJECT = fair
        xml = out / "xml94"
        shutil.copytree(FLASH / "xml94", xml, dirs_exist_ok=True)
        for header in (FLASH / "fair_common.h", SCREENS / "ground.h"):
            shutil.copy(header, xml / "main")
        for chip in ("esp32c3", "esp32s3"):
            rows = {"lumilang": census(lumilangmin.build(chip, "size", parts={"LUMILANG_PARTS": PARTS}, name=f"{chip}.fair"))}
            for arm, key in (("xml", "xml94"), ("c", "c94")):
                fragments = [str(ROOT / f) for f in lumilangmin.CHIPS[chip]["fragments"]
                             + ["lumilang/minimal/sdkconfig.minimal", "lumilang/minimal/sdkconfig.size"]]
                fragments += [str(xml / "sdkconfig.lvgl"), str(xml / f"sdkconfig.{arm}")]
                tree = xml / f"build.{chip}.{arm}"
                shutil.rmtree(tree, ignore_errors=True)
                common = f"-B {tree} -D SDKCONFIG={tree}/sdkconfig -D 'SDKCONFIG_DEFAULTS={';'.join(fragments)}'"
                idf(f"cd {xml} && idf.py {common} set-target {chip} && idf.py {common} build", out / f"flash.{chip}.{arm}.log",
                    {"FAIR_ARM": arm})
                rows[key] = census(tree)
            flash[chip] = {arm: row["total"] for arm, row in rows.items()}
            flash.setdefault("parts", {})[chip] = rows
    finally:
        shutil.rmtree(fair)
    c3 = flash["parts"]["esp32c3"]
    flash["moreFonts"] = c3["lumilang"]["fonts"] - c3["c94"]["fonts"]
    flash["what"] = ("code and read-only data of the linked image: LVGL, engine, fonts, documents and the program, without ESP-IDF; "
                     "four screens (clock, keypad, list, dial); LumiLang and LVGL 9.4 (XML, C), -Os [chip link]")
    figures["flash"] = flash


# ---------------------------------------------------------------- document size

def stage_docs(out, figures, tmp):
    sources = {"clock": {"lumilang": ["lumi/value.json"], "xml": ["xml/value.xml"]},
               "keypad": {"lumilang": ["lumi/grid.json"], "xml": ["xml/key.xml", "xml/keypad.xml"]},
               "list": {"lumilang": ["lumi/list.json"], "xml": ["xml/row.xml", "xml/list.xml"]}}
    docs = {}
    for name, forms in sources.items():
        docs[name] = {}
        for form, files in forms.items():
            text = "".join((SCREENS / f).read_text() for f in files)
            packer = zlib.compressobj(9, zlib.DEFLATED, -15)
            docs[name][form] = {"lines": text.count("\n"), "bytes": len(text.encode()),
                                "deflated": len(packer.compress(text.encode()) + packer.flush())}
    docs["what"] = "the measured source files as they are: lines, bytes, raw deflate bytes"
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
            "screens": hashlib.sha256(b"".join(p.read_bytes() for p in sorted([*SCREENS.rglob("*"), *FLASH.rglob("*")])
                                               if p.is_file())).hexdigest()[:16]}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("stage", choices=("all", "check", "host", "ram", "flash", "docs"))
    parser.add_argument("--out", type=Path, default=Path("/tmp/versus"))
    options = parser.parse_args()
    out = options.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        if options.stage == "check":
            known_cases(build_host(out, ("lumilang", "c96")), tmp)
            return
        target = out / "figures.json"
        figures = json.loads(target.read_text()) if target.exists() else {}
        for stage in ("docs", "host", "ram", "flash") if options.stage == "all" else (options.stage,):
            {"host": stage_host, "ram": stage_ram, "flash": stage_flash, "docs": stage_docs}[stage](out, figures, tmp)
            figures.setdefault("provenance", {})[stage] = provenance()
            figures["measured"] = figures["provenance"][stage]["date"][:10]
            target.write_text(json.dumps(figures, indent=1) + "\n")
            print(f"{stage}: written to {target}")


if __name__ == "__main__":
    main()
