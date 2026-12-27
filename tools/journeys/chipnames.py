#!/usr/bin/env python3
"""chipnames - every chip ESP-IDF names is a chip this tree can be, and a chip the panel can name.

A hand-written conditional in `panel_setup_announce()` named four chips (until HW-275) and said `"unknown"` for anything else, so every
ESP32-P4, C6, C2 and H2 announced `chip: "unknown"` from 2026-10-18 and the flashing page refused to install on one. No
test saw it for two months, because the host shim's copy of `esp_chip_model_t` named the same four: the stand-in could
not be a P4 either. Both halves are one gap - a list of chips written by hand and never read back against the vendor's -
and this closes it for every chip Espressif adds next.

    chipnames.py check                every copy and name table here against chip-models.json
    chipnames.py announced            the built panel (build_panelserve.sh) run as each chip: the name it says is that chip's
    chipnames.py pinned               chip-models.json against the pinned ESP-IDF's header; needs an ESP-IDF
    chipnames.py record               rewrite chip-models.json from the pinned header, after an ESP-IDF bump
    chipnames.py list                 the models, and what each place here says about them
    chipnames.py selftest             each finding `check` claims, proved able to fail, offline

CHIP_POSIX_LINUX is left out everywhere: no board reports it, and a panel that announced it would be lying about
silicon. Exit 0 all named, 1 a name missing, 2 the question could not be asked - ESP-IDF absent is not "fine".
@req WEB-111
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HEADER_UNDER_IDF = "components/esp_hw_support/include/esp_chip_info.h"
# The pinned header's models, committed so the check runs where there is no ESP-IDF (CI's logic job, a
# tinylab). `pinned`, in the job that has one, is what keeps it the pinned header's.
MODELS_FILE = Path(__file__).resolve().parent / "chip-models.json"
NOT_A_BOARD = "CHIP_POSIX_LINUX"

# Where a chip's name or model has to be known, and how that place spells it.
# `models`: the models the place knows. `how`: what to do when one is missing, in the words of the person who must fix it.
ENUM_DECLARATION = re.compile(r"typedef\s+enum\s*\{(.*?)\}\s*esp_chip_model_t\s*;", re.S)
MODEL_ENTRY = re.compile(r"(CHIP_[A-Z0-9_]+)\s*=\s*(\d+)")
MODEL_TOKEN = re.compile(r"\bCHIP_[A-Z0-9_]+")
ANNOUNCE = re.compile(r"void\s+panel_setup_announce\s*\([^)]*\)\s*\{(.*?)\n\}", re.S)
TARGET_SCHEME = re.compile(r"CHIP_ESP32([A-Z][0-9]{0,2})?")   # what bfp_chip_key_json can name: a letter and at most two digits
CHIP_NAME_TABLE = re.compile(r"CHIPS\[\]\s*=\s*\{(.*?)\n\};", re.S)


def idf_header(given=None):
    """The pinned ESP-IDF's own esp_chip_info.h. Absent is a failure to ask, never a pass."""
    if given:
        return Path(given)
    for root in [os.environ.get("IDF_PATH"), "/opt/esp/idf"]:
        if root and (Path(root) / HEADER_UNDER_IDF).exists():
            return Path(root) / HEADER_UNDER_IDF
    return None


def models_of_enum(text, where):
    """{name: value} of the one `esp_chip_model_t` an ESP-IDF-shaped header declares, or of chip-models.json's own list,
    CHIP_POSIX_LINUX left out of both."""
    if where.endswith(".json"):
        return {name: value for name, value in json.loads(text)["models"].items() if name != NOT_A_BOARD}
    found = ENUM_DECLARATION.search(text)
    if not found:
        raise LookupError(f"{where} declares no esp_chip_model_t")
    models = {entry.group(1): int(entry.group(2)) for entry in MODEL_ENTRY.finditer(found.group(1))}
    models.pop(NOT_A_BOARD, None)
    return models


def another_checkout(where, root):
    """A nested git worktree or submodule: its own copy of this check answers for it, and reading it twice would
    report one header as two places behind."""
    return any((root / relative / ".git").exists() for relative in list(where.relative_to(root).parents)[:-1])


def enum_copies(root):
    """Every file in this tree that declares its own `esp_chip_model_t`: each is a copy that can drift."""
    copies = []
    for where in sorted(root.rglob("esp_chip_info.h")):
        if ".git" in where.parts or "managed_components" in where.parts or "build" in where.parts:
            continue
        if another_checkout(where, root):
            continue
        text = where.read_text(errors="replace")
        if ENUM_DECLARATION.search(text):
            copies.append(where)
    return copies


def names_in_region(text, region, where):
    """The CHIP_ tokens a region of `text` names, so a table and a conditional are read the same way."""
    found = region.search(text)
    if not found:
        raise LookupError(where)
    return {name for name in MODEL_TOKEN.findall(found.group(1)) if name != NOT_A_BOARD}


def announced_models(text, wanted):
    """The models the panel can announce: all that fit Espressif's target scheme when the name comes from the build target
    (bfp_chip_key_json, HW-275), else only those a list in `panel_setup_announce` spells out."""
    gone = "panel_setup_announce is gone from panel/main/panel_setup.c"
    listed = names_in_region(text, ANNOUNCE, gone)
    if not listed and "bfp_chip_key_json(PANEL_TARGET," in ANNOUNCE.search(text).group(1):
        return {name for name in wanted if TARGET_SCHEME.fullmatch(name)}
    return listed


def committed_models():
    """The models chip-models.json holds, CHIP_POSIX_LINUX left out as everywhere else."""
    held = json.loads(MODELS_FILE.read_text())["models"]
    return {name: value for name, value in held.items() if name != NOT_A_BOARD}


def findings(root, header):
    """Every place here that knows fewer chips than the pinned header does, in the words of whoever must fix it."""
    wanted = models_of_enum(header.read_text(errors="replace"), str(header))
    if not wanted:
        return [f"{header} names no chip model at all, so this check did not run"], wanted
    said = []
    copies = enum_copies(root)
    if not copies:
        said.append("no file in this tree declares esp_chip_model_t, so nothing was compared")
    for copy in copies:
        here = models_of_enum(copy.read_text(errors="replace"), str(copy))
        missing = sorted(set(wanted) - set(here))
        wrong = sorted(f"{name}={here[name]}, pinned ESP-IDF says {wanted[name]}" for name in set(here) & set(wanted) if here[name] != wanted[name])
        if missing:
            said.append(f"{copy.relative_to(root)} cannot be {', '.join(missing)}: add them from {header}")
        said += [f"{copy.relative_to(root)} has {one}" for one in wrong]

    panel = root / "panel/main/panel_setup.c"
    try:
        missing = sorted(set(wanted) - announced_models(panel.read_text(errors="replace"), wanted))
        if missing:
            said.append("panel/main/panel_setup.c announces \"unknown\" for " + ", ".join(missing)
                        + ": every board on one of those chips is refused by the flashing page")
    except LookupError as gone:
        said.append(str(gone))

    harness = root / "tools/journeys/panel_console_serve.c"
    try:
        named = names_in_region(harness.read_text(errors="replace"), CHIP_NAME_TABLE, "the CHIPS table is gone from tools/journeys/panel_console_serve.c")
        missing = sorted(set(wanted) - named)
        if missing:
            said.append("tools/journeys/panel_console_serve.c cannot stand in for a " + ", ".join(missing)
                        + ": the suite cannot reach the chip it is meant to judge")
    except LookupError as gone:
        said.append(str(gone))
    return said, wanted


def command_pinned(options):
    """chip-models.json is the pinned header's. Run where there is an ESP-IDF; absent is a failure, not a pass."""
    header = idf_header(options.idf_header)
    if header is None:
        print("chipnames: no ESP-IDF to read; set IDF_PATH or pass --idf-header. A check that cannot run is not a pass.")
        return 2
    pinned = models_of_enum(header.read_text(errors="replace"), str(header))
    held = committed_models()
    drifted = sorted(set(pinned) ^ set(held)) + sorted(name for name in set(pinned) & set(held) if pinned[name] != held[name])
    if drifted:
        print(f"chipnames: {MODELS_FILE.name} is not {header}'s: {', '.join(drifted)}. "
              "Run `chipnames.py record`, and name every place that must now name them (chipnames.py check)")
        return 1
    print(f"chipnames: {MODELS_FILE.name} holds every one of {header}'s {len(pinned)} chip models")
    return 0


def command_check(options):
    said, wanted = findings(ROOT, MODELS_FILE)
    source = MODELS_FILE
    for one in said:
        print("chipnames: " + one)
    print(f"chipnames: {len(wanted)} chip models from {source}, "
          + ("every one named everywhere" if not said else f"{len(said)} place(s) behind it"))
    return 1 if said else 0


def command_announced(_options):
    """The firmware itself, run as each chip the harness can be: what it announces, not what its source looks like."""
    panel = ROOT / "tools/journeys/build/panelserve"
    if not panel.exists():
        print("chipnames: no panelserve; run tools/journeys/build_panelserve.sh. A check that cannot run is not a pass.")
        return 2
    table = CHIP_NAME_TABLE.search((ROOT / "tools/journeys/panel_console_serve.c").read_text())
    chips, wrong = re.findall(r'\{"(ESP32[^"]*)"', table.group(1) if table else ""), []
    for chip in chips:
        said = first_announce(panel, chip)
        if said != chip:
            wrong.append(f'{chip} announces "{said}"' if said else f"{chip} announces no chip")
    print(f"chipnames: the panel run as {len(chips)} chips; " + ("; ".join(wrong) if wrong else "each named itself"))
    return 1 if wrong or not chips else 0


def first_announce(panel, chip):
    """The chip in the first `panel` line of the firmware run as `chip`; None when that line has no such key."""
    with subprocess.Popen([str(panel), "--chip", chip], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL) as running:
        stopping = threading.Timer(10, running.kill)
        stopping.start()
        try:
            for line in running.stdout:
                if b'"t":"panel"' in line:
                    return json.loads(line[line.index(b"{"):]).get("chip")
            raise SystemExit(f"chipnames: the panel run as {chip} said nothing in 10 s, so this check did not run")
        finally:
            stopping.cancel()
            running.kill()


def command_record(options):
    header = idf_header(options.idf_header)
    if header is None:
        print("chipnames: no ESP-IDF to read; `record` needs the pinned header. Set IDF_PATH.")
        return 2
    models = models_of_enum(header.read_text(errors="replace"), str(header))
    models[NOT_A_BOARD] = 999
    MODELS_FILE.write_text(json.dumps({
        "why": "The chip models the pinned ESP-IDF names, so this check runs where there is no ESP-IDF. "
               "`chipnames.py pinned`, in a job that has one, keeps this file the header's.",
        "from": str(header),
        "models": models}, indent=2) + "\n")
    print(f"chipnames: {len(models)} models recorded in {MODELS_FILE.name} from {header}")
    return 0


def command_list(options):
    header = idf_header(options.idf_header) or MODELS_FILE
    wanted = models_of_enum(header.read_text(errors="replace"), str(header))
    panel = announced_models((ROOT / "panel/main/panel_setup.c").read_text(errors="replace"), wanted)
    harness = names_in_region((ROOT / "tools/journeys/panel_console_serve.c").read_text(errors="replace"), CHIP_NAME_TABLE, "no table")
    copies = enum_copies(ROOT)
    print(f"{'model':<18} {'value':>5}  panel  harness  " + "  ".join(str(one.relative_to(ROOT)) for one in copies))
    for name, value in sorted(wanted.items(), key=lambda pair: pair[1]):
        here = ["yes" if name in models_of_enum(one.read_text(errors="replace"), str(one)) else "NO" for one in copies]
        print(f"{name:<18} {value:>5}  {'yes' if name in panel else 'NO':<6} {'yes' if name in harness else 'NO':<8} " + "  ".join(here))
    return 0


# ---- proving it can fail ---------------------------------------------------------------------------

PINNED = """typedef enum {
    CHIP_ESP32 = 1,
    CHIP_ESP32P4 = 18,
    CHIP_POSIX_LINUX = 999,
} esp_chip_model_t;
"""
SHIM_BOTH = "typedef enum {\n    CHIP_ESP32 = 1,\n    CHIP_ESP32P4 = 18,\n} esp_chip_model_t;\n"
ANNOUNCE_BOTH = ('void panel_setup_announce(const panel_config_t *config)\n{\n'
                 '    const char *model = chip.model == CHIP_ESP32 ? "ESP32"\n'
                 '                      : chip.model == CHIP_ESP32P4 ? "ESP32-P4" : "unknown";\n}\n')
ANNOUNCE_TARGET = 'void panel_setup_announce(const panel_config_t *config)\n{\n    emit(bfp_chip_key_json(PANEL_TARGET, out, size));\n}\n'
TABLE_BOTH = 'static const struct { const char *name; int model; } CHIPS[] = {\n    {"ESP32", CHIP_ESP32}, {"ESP32-P4", CHIP_ESP32P4},\n};\n'


def a_tree(where, shim, announce, table):
    """A tree shaped like this one, with the three places `check` reads written as asked."""
    (where / "plugin/host/shim").mkdir(parents=True, exist_ok=True)
    (where / "panel/main").mkdir(parents=True, exist_ok=True)
    (where / "tools/journeys/panel_console_serve.c").parent.mkdir(parents=True, exist_ok=True)
    (where / "plugin/host/shim/esp_chip_info.h").write_text(shim)
    (where / "panel/main/panel_setup.c").write_text(announce)
    (where / "tools/journeys/panel_console_serve.c").write_text(table)
    (where / "pinned.h").write_text(PINNED)
    return where / "pinned.h"


def command_selftest(_options):
    """Each finding, planted and then removed, so a check nobody has seen fail is never trusted."""
    cases = [
        ("a copy of the enum that cannot be a P4", SHIM_BOTH.replace("    CHIP_ESP32P4 = 18,\n", ""), ANNOUNCE_BOTH, TABLE_BOTH),
        ("a copy of the enum with the wrong value", SHIM_BOTH.replace("= 18", "= 17"), ANNOUNCE_BOTH, TABLE_BOTH),
        ("an announce that says unknown for a P4", SHIM_BOTH, ANNOUNCE_BOTH.replace(': chip.model == CHIP_ESP32P4 ? "ESP32-P4" ', ""), TABLE_BOTH),
        ("an announce that names no chip at all", SHIM_BOTH, ANNOUNCE_TARGET.replace("bfp_chip_key_json(PANEL_TARGET, out, size)", '""'), TABLE_BOTH),
        ("a harness that cannot be a P4", SHIM_BOTH, ANNOUNCE_BOTH, TABLE_BOTH.replace(' {"ESP32-P4", CHIP_ESP32P4},', "")),
        ("no copy of the enum at all", "/* nothing here */\n", ANNOUNCE_BOTH, TABLE_BOTH),
    ]
    failures = []
    with tempfile.TemporaryDirectory() as work:
        clean = a_tree(Path(work) / "clean", SHIM_BOTH, ANNOUNCE_BOTH, TABLE_BOTH)
        said, _ = findings(Path(work) / "clean", clean)
        if said:
            failures.append("a tree that names every chip was still reported: " + "; ".join(said))
            print("chipnames selftest: FAIL  a tree with nothing wrong")
        else:
            print("chipnames selftest: ok    a tree with nothing wrong is quiet")
        by_target = a_tree(Path(work) / "target", SHIM_BOTH, ANNOUNCE_TARGET, TABLE_BOTH)
        if findings(Path(work) / "target", by_target)[0]:
            failures.append("a panel that names its chip from its target was reported")
        for index, (what, shim, announce, table) in enumerate(cases):
            broken = Path(work) / f"broken{index}"
            header = a_tree(broken, shim, announce, table)
            said, _ = findings(broken, header)
            print(f"chipnames selftest: {'ok   ' if said else 'FAIL '} {what}" + (f" -> {said[0]}" if said else " -> nothing said"))
            if not said:
                failures.append(what)
    print(f"chipnames selftest: {len(cases) + 1 - len(failures)} of {len(cases) + 1} as claimed")
    return 1 if failures else 0


def main(argv):
    parser = argparse.ArgumentParser(prog="chipnames", description=__doc__.strip().split("\n")[0],
                                     formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    verbs = parser.add_subparsers(dest="verb", required=True)
    for name, handler in (("check", command_check), ("announced", command_announced), ("pinned", command_pinned), ("record", command_record),
                          ("list", command_list), ("selftest", command_selftest)):
        verb = verbs.add_parser(name)
        verb.set_defaults(handler=handler, idf_header=None)
        if name in ("pinned", "record", "list"):
            verb.add_argument("--idf-header", help="read this header instead of the pinned ESP-IDF's")
    options = parser.parse_args(argv[1:])
    return options.handler(options)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
