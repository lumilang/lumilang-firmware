#!/usr/bin/env python3
"""lumilangobjects - the LumiLang code each chip compiles, held to a baseline that only rises with a named reason. @req CI-23 @req CI-53

No pull request starts this census since #5444: one that changes what the firmware compiles of lumilang/ builds its images
(tools/ci_changes.py narrow_lumilang), and #5443 retires the rest. It was the census of one that built no image: `plugc.py` with PLUGC_LUMILANG_OBJECTS=1 configures a set and compiles the `lumilang` component's own objects
with that chip's compiler and flags, and their section sizes are measured here. The exact census
(lumilangcensus.py, after the linker has dropped what no image calls) runs on the push after the merge. The size report
(tools/sizereport.py) also reads these figures: main's come from each image's own build tree (tools/sizefigures.py), and a
pull request that built no image is judged on its objects against them, as the LumiLang plus LVGL flash change (CI-53).

    lumilangobjects.py measure BUILD_DIR [--chip NAME]  {object: {flash, code, ram}} of the LumiLang objects, as JSON on stdout
    lumilangobjects.py check MEASURED.json... [--pull N | --body FILE]
                                                      hold the figures to benchmarks/lumilang-objects.json
    lumilangobjects.py record --why "ID: reason" MEASURED.json...    write the figures into the baseline (a raise needs the reason)
    lumilangobjects.py selftest

Flash is every allocated section but .bss and .noinit (code, literals, read-only data, the initialised copy of .data); code is
the executable ones (.text*, .literal*, .iram*: lvglcensus.is_code), the figure the size report judges a pull request on (CI-53); RAM is
.data, .bss and .noinit. A figure past its baseline by more than 256 B fails unless the pull request body has a `Budget:`
line naming a register id requirements.yml holds, as imagebudget's does; one under it only warns. A chip with no baseline yet
is reported and fails nothing (record it).
"""
import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lvglcensus import is_code  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "benchmarks" / "lumilang-objects.json"
TOLERANCE = 256
OBJECTS = Path("esp-idf") / "lumilang" / "CMakeFiles" / "__idf_lumilang.dir"
RAM_SECTION = re.compile(r"^\.(?:s?data|s?bss|noinit|dram\d*)\b")
UNINITIALISED = re.compile(r"^(?:\.s?bss|\.noinit|COMMON)\b")
NOT_ALLOCATED = re.compile(r"^(?:\.debug|\.comment|\.note|\.riscv|\.xtensa\.info|\.xt\.|\.rela|\.rel\.|\.symtab|\.strtab|\.shstrtab|\.group|\.eh_frame|\.gnu|\.ARM|Total)")
REGISTER_ID = re.compile(r"\b[A-Z]{2,5}-\d+\b")


def size_tool(build_directory):
    """The binutils `size` that goes with the C compiler this build directory compiled lumilang.c with."""
    commands = json.loads((build_directory / "compile_commands.json").read_text())
    compiler = next((entry["command"].split()[0] for entry in commands if entry["file"].endswith("/lumilang/engine/lumilang.c")), None)
    if not compiler:
        sys.exit(f"lumilangobjects: lumilang/engine/lumilang.c is not in {build_directory}/compile_commands.json")
    return re.sub(r"gcc(?:\.exe)?$", "size", compiler)


def parse_sizes(text):
    """{object: {flash, code, ram}} of `size -A *.obj`: a header line `path/object.obj  :` then `section size addr` lines."""
    out, member = {}, None
    for line in text.splitlines():
        header = re.match(r"^(\S+\.(?:o|obj))\s*:\s*$", line)
        if header:
            member = header.group(1).rsplit("/", 1)[-1]
            out[member] = {"flash": 0, "code": 0, "ram": 0}
            continue
        fields = line.split()
        if member is None or len(fields) != 3 or not fields[1].isdigit():
            continue
        name, size = fields[0], int(fields[1])
        if NOT_ALLOCATED.match(name):
            continue
        if not UNINITIALISED.match(name):
            out[member]["flash"] += size
            out[member]["code"] += size if is_code(name) else 0
        if RAM_SECTION.match(name):
            out[member]["ram"] += size
    return out


def measure(build_directory):
    objects = sorted(str(path) for path in (build_directory / OBJECTS).rglob("*.obj"))
    if not objects:
        sys.exit(f"lumilangobjects: no object under {build_directory / OBJECTS} was compiled")
    run = subprocess.run([size_tool(build_directory), "-A", *objects], capture_output=True, text=True, check=True)
    members = parse_sizes(run.stdout)
    members["total"] = {key: sum(sizes[key] for sizes in members.values()) for key in ("flash", "ram")}
    return members


def figures(measured_files):
    """{"chip/member/kind": bytes} of measured files {chip: {member: {flash, ram}}}."""
    out = {}
    for path in measured_files:
        for chip, members in json.loads(Path(path).read_text()).items():
            for member, kinds in members.items():
                out.update({f"{chip}/{member}/{kind}": value for kind, value in kinds.items() if kind != "code"})
    return out


def load_baseline():
    return json.loads(BASELINE.read_text()) if BASELINE.exists() else {}


def compare(measured, baseline):
    """(failures, warnings, rows): a row is (key, held, now, delta). Only chips the baseline holds are judged."""
    chips = {key.split("/")[0] for key in baseline}
    failures, warnings, rows = [], [], []
    for key, now in sorted(measured.items()):
        if key.split("/")[0] not in chips:
            continue
        held = baseline.get(key, [None])[0]
        delta = None if held is None else now - held
        rows.append((key, held, now, delta))
        if held is None or delta > TOLERANCE:
            failures.append(key)
        elif delta < -TOLERANCE:
            warnings.append(key)
    return failures, warnings, rows


def register_ids():
    return set(REGISTER_ID.findall((ROOT / "requirements.yml").read_text()))


def named_budget(body):
    """True when a `Budget:` line in the pull request body names a register id requirements.yml holds."""
    return any(line.startswith("Budget:") and any(found in register_ids() for found in REGISTER_ID.findall(line))
               for line in (body or "").splitlines())


def pull_body(number):
    run = subprocess.run(["gh", "pr", "view", str(number), "--json", "body", "-q", ".body"], capture_output=True, text=True)
    return run.stdout if run.returncode == 0 else ""


def command_measure(args):
    chip = args.chip or Path(args.build_directory).parent.parent.name
    print(json.dumps({chip: measure(Path(args.build_directory))}, indent=1))
    return 0


def report(rows, failures, warnings):
    print("| LumiLang object figure | held | now | delta |\n|---|---|---|---|")
    for key, held, now, delta in rows:
        mark = " FAIL" if key in failures else " (lower)" if key in warnings else ""
        print(f"| {key} | {held if held is not None else 'new'} | {now} | {'' if delta is None else format(delta, '+')}{mark} |")


def command_check(args):
    measured = figures(args.measured)
    baseline = load_baseline()
    if not baseline:
        print("lumilangobjects: no baseline yet (benchmarks/lumilang-objects.json): figures printed, nothing judged")
        report([(key, None, now, None) for key, now in sorted(measured.items())], [], [])
        return 0
    failures, warnings, rows = compare(measured, baseline)
    report(rows, failures, warnings)
    body = Path(args.body).read_text() if args.body else pull_body(args.pull) if args.pull else ""
    if failures and not named_budget(body):
        print(f"FAIL {len(failures)} LumiLang object figure(s) rose past {TOLERANCE} B with no `Budget: <register id> <reason>` line in the pull request body: "
              + ", ".join(failures[:6]))
        return 1
    if failures:
        print(f"lumilangobjects: {len(failures)} figure(s) rose, named by a Budget: line; the push after the merge records them")
    return 0


def command_record(args):
    if not any(found in register_ids() for found in REGISTER_ID.findall(args.why)):
        sys.exit(f"lumilangobjects: --why must name a register id that requirements.yml holds: {args.why!r}")
    held = load_baseline()
    held.update({key: [value, args.why] for key, value in figures(args.measured).items()})
    BASELINE.write_text(json.dumps(dict(sorted(held.items())), indent=1) + "\n")
    return 0


SIZES = """lumilang/build/esp-idf/lumilang/CMakeFiles/__idf_lumilang.dir/lumilang.c.obj  :
section        size   addr
.text         40000      0
.literal       1000      0
.rodata        2000      0
.data           100      0
.bss            300      0
.debug_info   99999      0
Total        143400

luminode.c.obj  :
section   size   addr
.text      500      0
.rodata.str1.1  50  0
"""


def selftest():
    ok = True

    def check(label, good):
        nonlocal ok
        ok &= bool(good)
        print(("ok   " if good else "FAIL ") + label)

    got = parse_sizes(SIZES)
    check("flash is code, literals, rodata and the initialised data; debug is not counted", got["lumilang.c.obj"]["flash"] == 40000 + 1000 + 2000 + 100)
    check(".bss is RAM and not flash; .data is both", got["lumilang.c.obj"]["ram"] == 400 and got["luminode.c.obj"]["ram"] == 0)
    check("a string section is read-only data", got["luminode.c.obj"]["flash"] == 550)
    check("code is the executable sections: text and literal pools, not read-only data, initialised data or strings",
          got["lumilang.c.obj"]["code"] == 41000 and got["luminode.c.obj"]["code"] == 500)
    with tempfile.TemporaryDirectory() as directory:
        Path(directory, "m.json").write_text(json.dumps({"c": {"a.obj": {"flash": 5, "code": 3, "ram": 1}}}))
        check("the baseline holds flash and RAM only: the code is the size report's figure, never a baseline row",
              set(figures([Path(directory, "m.json")])) == {"c/a.obj/flash", "c/a.obj/ram"})
    base = {"c/total/flash": [1000, "CAP-9: x"], "c/total/ram": [100, "CAP-9: x"]}
    check("a rise past the tolerance fails", compare({"c/total/flash": 1000 + TOLERANCE + 1, "c/total/ram": 100}, base)[0] == ["c/total/flash"])
    check("a rise inside the tolerance passes", not compare({"c/total/flash": 1000 + TOLERANCE, "c/total/ram": 100}, base)[0])
    check("a fall past the tolerance only warns", compare({"c/total/flash": 1000 - TOLERANCE - 1, "c/total/ram": 100}, base)[1] == ["c/total/flash"]
          and not compare({"c/total/flash": 1000 - TOLERANCE - 1, "c/total/ram": 100}, base)[0])
    check("a member the baseline lacks fails (new LumiLang code is a raise)", compare({"c/new.o/flash": 10}, base)[0] == ["c/new.o/flash"])
    check("a chip with no baseline is not judged", compare({"d/total/flash": 10**9}, base)[2] == [])
    check("a Budget: line must name a register id", not named_budget("Budget: nothing") and not named_budget("no line"))
    print("lumilangobjects selftest: " + ("ok" if ok else "failed"))
    return 0 if ok else 1


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    one = sub.add_parser("measure")
    one.add_argument("build_directory")
    one.add_argument("--chip")
    two = sub.add_parser("check")
    two.add_argument("measured", nargs="+")
    two.add_argument("--pull", type=int)
    two.add_argument("--body")
    three = sub.add_parser("record")
    three.add_argument("--why", required=True)
    three.add_argument("measured", nargs="+")
    sub.add_parser("selftest")
    args = parser.parse_args(argv)
    return {"measure": command_measure, "check": command_check, "record": command_record, "selftest": lambda _: selftest()}[args.command](args)


if __name__ == "__main__":
    sys.exit(main())
