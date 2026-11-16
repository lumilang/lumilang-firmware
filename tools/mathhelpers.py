#!/usr/bin/env python3
"""mathhelpers - the libgcc int64, double and float helpers LumiLang's engine calls, held to tools/math-helpers.json.

LumiLang's maths is integer or fixed point (FMT-30): a 64-bit integer multiply, divide or shift, a double, or a soft
float compiles to a libgcc helper call (`__muldi3`, `__divdf3`, `__addsf3`, ...). This reads each built image's
lumilang.c object (the amalgamation, every .inc) with the image's own objdump, finds every call to such a helper and
the function that makes it (its part from DWARF), and fails on

- any 64-bit integer helper (`__*di3`) in lumilang.c, staged or not, and one in any other object of LumiLang's component
  (liblumilang.a's members, read with `nm -u`) that the image's `int64_objects` does not name, or names and no longer needs;
- a helper call in a function the list does not stage, or a helper the function's entry does not name;
- a function of a part the list `owns` calling any helper outside that part's documented `exceptions`;
- a staged entry no image needs any more (the list only shrinks: remove it);
- a `cold` function (FMT-30: work at most about once a second or per user action) that lacks its one-line marker
  (`cold` and `@req FMT-30` just above it), or that a direct call chain reaches from a `hot` function (per frame, patch,
  touch or value read). A cold function may call single-float helpers; a double or int64 helper never passes on it.
  Calls through a function pointer or from another object are not followed: the marker states the rate, a reviewer
  checks it.

The staged entries are today's uses, each dated and pointing at its row in issue #3964, removed as they go.

    python3 tools/mathhelpers.py check --built FILE    each target in FILE (CI's built-images), as CI runs it
    python3 tools/mathhelpers.py int64 --built FILE    the int64 rules alone, a step of their own: green while the list drifts
    python3 tools/mathhelpers.py measure BUILD_DIR     one image's calls as JSON
    python3 tools/mathhelpers.py selftest              break it, and confirm each break is caught

@req FMT-30
"""
import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from imagebudget import Refused  # noqa: E402
from lvglcensus import tool_of  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
LIST = ROOT / "tools" / "math-helpers.json"
GRAPHS = {}   # build directory -> calls_between(), filled by measure()
HELPER = re.compile(r"^__(?:(?:mul|div|udiv|mod|umod|ashl|lshr|ashr)di3|\w+[sd]f[23]|float\w+|fix\w+|extendsfdf2|truncdfsf2)$")
SECTION = re.compile(r"^RELOCATION RECORDS FOR \[([^\]]+)\]:$")
CODE_SECTION = re.compile(r"^\.(?:text|literal)\.(.+)$")
CALL = re.compile(r"R_\w+\s+(__\w+?)(?:\+0x[0-9a-f]+)?$")
CALLEE = re.compile(r"R_\w+\s+(?:\.text\.)?([A-Za-z_][\w.]*?)(?:[+-]0x[0-9a-f]+)?$")
CLONE = re.compile(r"(?:\.(?:part|isra|constprop|lto_priv)\.\d+|\.cold)+$")


def kind_of(helper):
    """int64, double or float: what a helper computes in."""
    if re.search(r"di3$", helper):
        return "int64"
    return "double" if "df" in helper else "float"   # __fixsfsi and __floatunsisf are float, __extendsfdf2 double


def lumilang_object(build_directory):
    """The lumilang.c object an image linked."""
    found = sorted(Path(build_directory).rglob("lumilang.c.obj"))
    if not found:
        raise Refused(f"{build_directory} holds no lumilang.c.obj: not an image this tool can read")
    return found[0]


def by_function(relocations):
    """(function, line) for each relocation line of `objdump -r` text; function is None in a section naming none."""
    function = None
    for line in relocations.splitlines():
        head = SECTION.match(line)
        if head:
            code = CODE_SECTION.match(head.group(1))
            function = CLONE.sub("", code.group(1)) if code else None
        else:
            yield function, line


def calls_in(relocations):
    """{function: {helper: sites}} from `objdump -r` text. Each function is its own section (-ffunction-sections), an
    Xtensa function's literal pool too (`.literal.<name>`), so a relocation's section names its function: reading the
    relocations takes 0.2 s where disassembling the object took 164 (esp32c3, 2026-11-07)."""
    calls = {}
    for function, line in by_function(relocations):
        call = CALL.search(line)
        if call and HELPER.match(call.group(1)):
            if not function:
                raise Refused(f"a call to {call.group(1)} sits in a section that names no function: build with -ffunction-sections")
            helpers = calls.setdefault(function, {})
            helpers[call.group(1)] = helpers.get(call.group(1), 0) + 1
    return calls


def calls_between(relocations):
    """{function: {callee}}: the direct calls and references between this object's functions, from the same relocations."""
    graph = {}
    for function, line in by_function(relocations):
        callee = CALLEE.search(line)
        if function and callee and not callee.group(1).startswith("__"):
            graph.setdefault(function, set()).add(CLONE.sub("", callee.group(1)))
    return graph


def cold_problems(listed, graph, source):
    """A cold entry without its marker in `source` (the parts' text), or reached by a direct call from a hot function."""
    out, hot = [], [re.compile(pattern) for pattern in listed.get("hot", [])]
    for function in sorted(listed.get("cold", {})):
        head = re.search(r"((?:.*\n){0,3})[^\n]*\b%s\(" % re.escape(function), source)
        if not head or "@req FMT-30" not in head.group(1) or "cold" not in head.group(1):
            out.append(f"{function} is listed cold but has no `cold ... @req FMT-30` line just above it: name its path and rate")
        seen, todo = set(), [name for name in graph if any(pattern.search(name) for pattern in hot) and name != function]
        while todo:
            name = todo.pop()
            if name in seen:
                continue
            seen.add(name)
            todo += graph.get(name, ())
            if function in graph.get(name, ()):
                out.append(f"{function} is listed cold and {name}, reached from a hot function, calls it")
                break
    return out


def parts_of(nm_text):
    """{function: part file name} from `nm -l` text."""
    parts = {}
    for line in nm_text.splitlines():
        fields = line.split()
        if len(fields) >= 4 and fields[1] in "tT" and ":" in fields[-1]:
            parts[CLONE.sub("", fields[2])] = Path(fields[-1].rsplit(":", 1)[0]).name
    return parts


def measure(build_directory):
    """{function: {"part": file, "helpers": {helper: sites}}} of one image."""
    obj = lumilang_object(build_directory)
    objdump, nm = tool_of(build_directory, "CMAKE_OBJDUMP"), tool_of(build_directory, "CMAKE_NM")
    shown = subprocess.run([objdump, "-r", str(obj)], capture_output=True, text=True)
    GRAPHS[str(build_directory)] = calls_between(shown.stdout)
    named = subprocess.run([nm, "-l", "--defined-only", str(obj)], capture_output=True, text=True)
    if shown.returncode or named.returncode:
        raise Refused(f"{objdump} or {nm} failed on {obj}: {(shown.stderr + named.stderr).strip()[:300]}")
    parts = parts_of(named.stdout)
    return {function: {"part": parts.get(function, "lumilang.c"), "helpers": helpers}
            for function, helpers in calls_in(shown.stdout).items()}


def lumilang_int64(target, measured):
    """Each int64 helper call in lumilang.c: FMT-30 allows none, staged or not."""
    return [f"{target}: {function} ({found['part']}) calls {helper} x{sites}: FMT-30 allows no int64 helper, staged or not; "
            "write it in 32-bit words (lumilang_math.h's fixed_* forms)"
            for function, found in sorted(measured.items()) for helper, sites in sorted(found["helpers"].items()) if kind_of(helper) == "int64"]


def judge(target, measured, listed):
    """(failures, used) of one target's calls against the list; used: the staged (function, helper) pairs met."""
    failures, used = lumilang_int64(target, measured), set()
    owned, exceptions = set(listed["owns"]), listed["exceptions"]
    staged = listed["staged"].get(target, {})
    for function, found in sorted(measured.items()):
        part = found["part"]
        for helper, sites in sorted(found["helpers"].items()):
            kind = kind_of(helper)
            if kind == "int64":
                continue
            if kind in exceptions.get(part, {}).get("kinds", []) or (kind == "float" and function in listed.get("cold", {})):
                continue
            if part in owned:
                failures.append(f"{target}: {function} ({part}) calls {helper} x{sites}: {part} is owned by FMT-30 and "
                                f"allows {exceptions.get(part, {}).get('kinds') or 'no helper'}; use integer or fixed point")
            elif helper in staged.get(function, {}).get("helpers", []):
                used.add((function, helper))
            else:
                failures.append(f"{target}: {function} ({part}) calls {helper} x{sites}, which tools/math-helpers.json does "
                                "not stage: use integer or fixed point, or measure it and list it as an FMT-30 exception")
    return failures, used


def stale(listed, used_by_target):
    """Staged pairs no measured image calls: the list only shrinks."""
    out = []
    for target, functions in sorted(listed["staged"].items()):
        if target not in used_by_target:
            continue
        for function, entry in sorted(functions.items()):
            for helper in entry["helpers"]:
                if (function, helper) not in used_by_target[target]:
                    out.append(f"{target}: {function} no longer calls {helper}: remove it from tools/math-helpers.json")
    return out


def int64_references(nm_text):
    """(object, helper) for each `__*di3` an `nm -A -u` text names undefined."""
    out = []
    for line in nm_text.splitlines():
        fields = line.split()
        if len(fields) >= 3 and fields[-2] == "U" and re.fullmatch(r"__\w+di3", fields[-1]):
            out.append((fields[0].rstrip(":"), fields[-1]))
    return out


def component_int64(build_directory):
    """(object, helper) for each int64 helper an object of LumiLang's component other than lumilang.c references."""
    lumilang = lumilang_object(build_directory)
    component = next(parent for parent in lumilang.parents if parent.name.endswith(".dir"))
    others = [str(path) for path in sorted(component.rglob("*.obj")) if path != lumilang]
    if not others:
        return []
    shown = subprocess.run([tool_of(build_directory, "CMAKE_NM"), "-A", "-u", *others], capture_output=True, text=True)
    if shown.returncode:
        raise Refused(f"nm failed on LumiLang's objects in {component}: {shown.stderr.strip()[:300]}")
    return [(Path(name).name, helper) for name, helper in int64_references(shown.stdout)]


def int64_problems(target, listed, references):
    """An (object, helper) of one image's `references` its `int64_objects` entry does not name, and a named pair it no
    longer references (the list only shrinks)."""
    named = {(name, helper) for name, entry in listed.get("int64_objects", {}).get(target, {}).items() for helper in entry["helpers"]}
    return ([f"{target}: {name} references {helper}: FMT-30 allows no int64 helper in LumiLang; write it in 32-bit words"
             for name, helper in sorted(set(references) - named)]
            + [f"{target}: {name} no longer references {helper}: remove it from int64_objects" for name, helper in sorted(named - set(references))])


def built_targets(built_file):
    """(target, build directory) for each image CI built."""
    lines = Path(built_file).read_text().split()
    if not lines:
        raise Refused(f"{built_file} names no image: the build step did not run (CI-14)")
    return [(target, ROOT / "panel" / "sets" / target / "ship" / "build") for target in dict.fromkeys(lines)]


def command_check(arguments):
    listed = json.loads(LIST.read_text())
    failures, used_by_target = [], {}
    for target, build in built_targets(arguments.built):
        target_failures, used = judge(target, measure(build), listed)
        target_failures += int64_problems(target, listed, component_int64(build))
        source = "\n".join(path.read_text() for path in sorted((ROOT / "lumilang" / "engine").glob("*.[ich]*")))
        target_failures += [f"{target}: {problem}" for problem in cold_problems(listed, GRAPHS.get(str(build), {}), source)]
        failures += target_failures
        used_by_target[target] = used
    failures += stale(listed, used_by_target)
    return reported(failures, len(used_by_target), "")


def command_int64(arguments):
    listed = json.loads(LIST.read_text())
    failures, images = [], built_targets(arguments.built)
    for target, build in images:
        failures += lumilang_int64(target, measure(build)) + int64_problems(target, listed, component_int64(build))
    return reported(failures, len(images), " int64")


def reported(failures, images, rules):
    for line in failures:
        print("FAIL", line)
    print(f"mathhelpers{rules}: {images} image(s), {len(failures)} problem(s)")
    return 1 if failures else 0


def command_measure(arguments):
    print(json.dumps(measure(arguments.build), indent=1, sort_keys=True))
    return 0


def selftest_judging(listed):
    """The judge and stale cases: one message per case that went wrong."""
    clean = {"value_evaluate": {"part": "lumilang_value.inc", "helpers": {"__addsf3": 2}},
             "mm_to_px": {"part": "lumilang_display.inc", "helpers": {"__divdf3": 1}}}
    cases = [
        ("a clean image passes", clean, False),
        ("a new helper in a staged function fails",
         {**clean, "mm_to_px": {"part": "lumilang_display.inc", "helpers": {"__divdf3": 1, "__muldf3": 1}}}, True),
        ("a helper in an unstaged function fails", {**clean, "at_pos": {"part": "lumilang_build.inc", "helpers": {"__adddf3": 1}}}, True),
        ("a double in an owned part fails",
         {**clean, "value_evaluate": {"part": "lumilang_value.inc", "helpers": {"__adddf3": 1}}}, True),
        ("an int64 divide in an owned part fails",
         {**clean, "value_number": {"part": "lumilang_value.inc", "helpers": {"__divdi3": 1}}}, True),
    ]
    out = []
    kinds = {helper: kind_of(helper) for helper in ("__fixsfsi", "__fixunssfsi", "__floatunsisf", "__fixdfsi", "__extendsfdf2", "__muldi3")}
    if kinds != {"__fixsfsi": "float", "__fixunssfsi": "float", "__floatunsisf": "float", "__fixdfsi": "double",
                 "__extendsfdf2": "double", "__muldi3": "int64"}:
        out.append(f"a helper's kind is misread: {kinds}")
    for what, measured, should_fail in cases:
        failures, used = judge("c3", measured, listed)
        failures += stale(listed, {"c3": used})
        if bool(failures) != should_fail:
            out.append(f"{what} {failures}")
    staged_int64 = {**listed, "staged": {"c3": {"hit_test": {"helpers": ["__divdi3"]}}}}
    if not judge("c3", {"hit_test": {"part": "lumilang_hit_math.h", "helpers": {"__divdi3": 1}}}, staged_int64)[0]:
        out.append("a staged int64 helper passes")
    used = judge("c3", {"value_evaluate": clean["value_evaluate"]}, listed)[1]
    if not stale(listed, {"c3": used}):
        out.append("a staged entry no image needs is not reported")
    return out


def refused(read):
    """True when read() refuses."""
    try:
        read()
    except Refused:
        return True
    return False


def selftest_relocations():
    """Reading `objdump -r` text: one message per case that went wrong."""
    riscv = "RELOCATION RECORDS FOR [.text.mm_to_px]:\nOFFSET   TYPE              VALUE\n00000010 R_RISCV_CALL_PLT  __divdf3\n"
    xtensa = ("RELOCATION RECORDS FOR [.literal.at_pos.isra.0]:\n00000004 R_XTENSA_32       __adddf3\n"
              "RELOCATION RECORDS FOR [.debug_info]:\n00000008 R_XTENSA_32       .debug_str+0x0000001c\n")
    nameless = "RELOCATION RECORDS FOR [.text]:\n00000010 R_RISCV_CALL_PLT  __muldf3\n"
    direct = "RELOCATION RECORDS FOR [.text.patch_text]:\n00000010 R_RISCV_CALL_PLT  lux_of\n"
    named = {"int64_objects": {"c3": {"luminode.c.obj": {"helpers": ["__lshrdi3"]}}}}
    undefined = ("a/luminode.c.obj:         U __lshrdi3\na/luminode.c.obj:         U memcpy\na/luminode.c.obj:         U __divsf3\n"
                 "liblumilang.a:lumilazy.c.obj:         U __udivdi3\n")
    checks = [
        (calls_in(riscv) != {"mm_to_px": {"__divdf3": 1}}, "a RISC-V call relocation is not read"),
        (calls_in(xtensa) != {"at_pos": {"__adddf3": 1}}, "an Xtensa literal relocation or a clone name is not read"),
        (not refused(lambda: calls_in(nameless)), "a call in a section that names no function is attributed anyway"),
        (calls_between(direct) != {"patch_text": {"lux_of"}}, "a direct call between two functions is not read"),
        (int64_references(undefined) != [("a/luminode.c.obj", "__lshrdi3"), ("liblumilang.a:lumilazy.c.obj", "__udivdi3")],
         "an int64 helper another object of LumiLang references is not read"),
        (int64_problems("c3", named, [("luminode.c.obj", "__lshrdi3")]) or not int64_problems("s3", named, [("luminode.c.obj", "__lshrdi3")]),
         "an int64 helper of another object is judged against another image's int64_objects"),
        (not int64_problems("c3", named, []), "a stale int64_objects entry is not reported"),
        (len(lumilang_int64("c3", {"at_pos": {"part": "lumilang_build.inc", "helpers": {"__divdi3": 1, "__adddf3": 1}}})) != 1,
         "the int64 step does not take exactly the int64 helper of lumilang.c"),
    ]
    return [what for failed, what in checks if failed]


def selftest_cold(listed):
    """The cold entry type: one message per case that went wrong."""
    cold = {**listed, "cold": {"lux_of": {"rate": "once a second"}}, "hot": ["^patch_"]}
    marked = "/* cold: the light sensor's 1 s timer @req FMT-30 */\nstatic float lux_of(int raw)\n"
    sampled = {"lux_of": {"part": "lumilang_global.inc", "helpers": {"__mulsf3": 1}}}
    doubled = {"lux_of": {"part": "lumilang_global.inc", "helpers": {"__muldf3": 1}}}
    checks = [
        (judge("c3", sampled, cold)[0] or cold_problems(cold, {}, marked), "a marked cold function's float is refused"),
        (not judge("c3", doubled, cold)[0], "a double passes on a cold entry alone"),
        (not cold_problems(cold, {}, "static float lux_of(int raw)\n"), "a cold entry without its marker passes"),
        (not cold_problems(cold, {"patch_text": {"step"}, "step": {"lux_of"}}, marked), "a cold function a patch reaches passes"),
    ]
    return [what for failed, what in checks if failed]


def command_selftest(_arguments):
    listed = {"owns": ["lumilang_value.inc"], "exceptions": {"lumilang_value.inc": {"kinds": ["float"]}},
              "staged": {"c3": {"mm_to_px": {"helpers": ["__divdf3"]}}}}
    problems = selftest_judging(listed) + selftest_relocations() + selftest_cold(listed)
    for problem in problems:
        print("selftest FAIL:", problem)
    print("mathhelpers selftest:", "ok" if not problems else f"{len(problems)} failure(s)")
    return 1 if problems else 0

def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    check = commands.add_parser("check")
    check.add_argument("--built", required=True)
    check.add_argument("--base")
    check.add_argument("--pull")
    commands.add_parser("int64").add_argument("--built", required=True)
    measure_command = commands.add_parser("measure")
    measure_command.add_argument("build")
    commands.add_parser("selftest")
    arguments = parser.parse_args(argv)
    try:
        return {"check": command_check, "int64": command_int64, "measure": command_measure, "selftest": command_selftest}[arguments.command](arguments)
    except Refused as refusal:
        print(f"mathhelpers: {refusal}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
