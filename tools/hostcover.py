#!/usr/bin/env python3
"""hostcover - the LumiLang engine functions no host run ever enters, in C3 bytes, against a baseline that may only shrink.

    hostcover.py run [--only corpus|tests|scenarios]   build with gcov, run the corpus, CI's host tests and the scenarios
    hostcover.py report [--top N]                      never-run functions per pass and in all, by engine part
    hostcover.py check                                 the same, held to tools/hostcover-baseline.txt
    hostcover.py record                                lower the baseline to what is never run now (never raises it)
    hostcover.py selftest                              break the comparison, and confirm each break is caught

Slow (about 30 minutes warm, a gcov -O0 build of the host tier), so a tool for a hand or a scheduled run, never the pre-push
hook or the pull-request gate. `run` rebuilds plugin/host/build and lumilang/render_harness/build with -O0 --coverage, keeps
objects and scratch under $HOSTCOVER_DIR (default: the temp directory) and the counter files in /dev/shm when it has 40 MB
free at the start ($HOSTCOVER_GCDA names another place; writes over a network disk cost seconds per process). It needs
network once, for the cJSON the panel pins and the npm packages.

Pass `corpus` renders every tracked document outside research/ at two sizes and two themes, and presses it; pass `tests` runs
the host commands build.yml names under lumilang/, panel/test, plugin/, private-devtools/debug and the scenarios in plugin/host/scenarios;
pass `scenarios` runs the files in SCENARIOS.

A function is never run when its name is defined in engine source (lumilang/engine, .inc parts included) and no pass entered it.
Bytes are the C3 chip build's, by function name, from tools/hostcover-sizes.csv; a name with no size was inlined away on the
chip and counts 0. A chip function with no host definition is under a compile switch the host leaves out: listed apart, never
counted as never run.

@req CI-47
"""
import argparse
import concurrent.futures
import csv
import functools
import gzip
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "tools" / "hostcover-baseline.txt"
SIZES = ROOT / "tools" / "hostcover-sizes.csv"
WORKFLOW = ROOT / ".github" / "workflows" / "build.yml"
PASSES = ("corpus", "tests", "scenarios")
SCENARIOS = ("lumilang/test_patch_steps.py", "lumilang/test_drag_path.py", "lumilang/test_keyboard_keys.py", "lumilang/test_focus_keys.py")
HOST_FOLDERS = ("lumilang/", "panel/test/", "plugin/host/", "plugin/test/", "private-devtools/debug/")
SKIP_COMMAND = ("build.py", "ci_", "lumilang/uicheck.py", "check_boards.py", "--update", "lvglcmp", "test_drag_boards")
COUNTER_MEMORY_BYTES = 40 << 20
COMMAND_SECONDS = 900
RENDER_SECONDS = 120
SIZES_AT = "esp32c3-4mb build of main ea092cc, liblumilang.a code by function name"


def where():
    return Path(os.environ.get("HOSTCOVER_DIR", Path(tempfile.gettempdir()) / "hostcover"))


def counter_root():
    """Where gcda files go: memory when it had room at the start of the run (a write over a network disk costs seconds per
    process), else the work disk. Chosen once per run and kept in a file, so a later report finds what an earlier pass wrote."""
    choice = where() / "gcda-root"
    if "HOSTCOVER_GCDA" in os.environ:
        return Path(os.environ["HOSTCOVER_GCDA"])
    if not choice.exists():
        memory = Path("/dev/shm")
        room = memory.is_dir() and os.statvfs(memory).f_bavail * os.statvfs(memory).f_frsize >= COUNTER_MEMORY_BYTES
        choice.parent.mkdir(parents=True, exist_ok=True)
        choice.write_text(str(memory / "hostcover-gcda" if room else where() / "gcda"))
    return Path(choice.read_text())


def environment(label):
    """The child environment: gcov -O0 for every host compile but LVGL's, gcda kept apart per pass."""
    work = where()
    work.mkdir(parents=True, exist_ok=True)
    wrapper = work / "covcc"
    wrapper.write_text('#!/bin/bash\nfor a in "$@"; do case "$a" in *lvgl*/src/*.c) exec cc "$@";; esac; done\n'
                       'exec cc "$@" --coverage -O0\n')
    wrapper.chmod(0o755)
    return prepare(dict(os.environ, HOSTCC=str(wrapper), HOST_OPT="-O0", HOST_JOBS=os.environ.get("HOST_JOBS", "2"),
                LUMILANG_CC_CACHE=str(work / "objects"), GCOV_PREFIX=str(counter_root() / label)))


def prepare(env):
    """What CI's host tier sets up first: the lumilangcheck packages (npm) and the cJSON the panel pins."""
    if not (ROOT / "node_modules" / ".bin" / "lumilangcheck").exists():
        subprocess.run([str(ROOT / "tools" / "npm_ci.sh")], cwd=ROOT, env=env, check=True)
    if "CJSON_DIR" not in env:
        pin = re.search(r"releases/tag/v([0-9.]+)\"", (ROOT / "plugin" / "plugins" / "samsung-proto" / "deps" / "cjson.json").read_text()).group(1)
        env["CJSON_DIR"] = str(where() / "cjson")
        if not (where() / "cjson").exists():
            subprocess.run(["git", "clone", "-q", "--depth", "1", "-b", f"v{pin}", "https://github.com/DaveGamble/cJSON.git",
                            env["CJSON_DIR"]], check=True)
    return env


def corpus_documents():
    names = subprocess.run(["git", "ls-files", "*.lumi.json"], cwd=ROOT, capture_output=True, text=True, check=True).stdout.split()
    return [name for name in names if not name.startswith("research/")]


def pressable(document):
    """Up to six ids a document gives a handler or an interactive type, for the press passes."""
    try:
        tree = json.loads((ROOT / document).read_text())
    except (OSError, ValueError):
        return []
    found = []
    kinds = {"button", "switch", "slider", "toggle", "checkbox", "dropdown", "textarea", "list", "tabs", "knob", "bar", "arc"}

    def walk(node):
        if isinstance(node, dict):
            if isinstance(node.get("id"), str) and ("on" in node or node.get("type") in kinds):
                found.append(node["id"])
            for value in node.values():
                walk(value)
        elif isinstance(node, list):
            for value in node:
                walk(value)
    walk(tree)
    return list(dict.fromkeys(found))[:6]


def render_jobs(binary):
    """Every document at 480x480 and 320x240 in two themes, then pressed 100 ms and held 700 ms."""
    jobs = []
    for document in corpus_documents():
        state = ROOT / document.replace(".lumi.json", ".state.json")
        base = [binary, "--doc", document, "--size", "", "--dpi", "150", "--shape", "rect", "--band", "51"]
        if state.is_file():
            base += ["--state", str(state)]
        for size in ("480x480", "320x240"):
            sized = base.copy()
            sized[sized.index("--size") + 1] = size
            for theme in ("hearth-light", "hearth-dark"):
                jobs.append([*sized, "--theme", theme])
            ids = pressable(document)
            for release in (100, 700) if ids else ():
                jobs.append([*sized, "--theme", "hearth-light", "--press", ",".join(ids), "--release", str(release)])
    return jobs


def render_one(command, env):
    """The exit status of one render whose picture and dump are thrown away."""
    with tempfile.TemporaryDirectory() as scratch:
        try:
            return subprocess.run([*command, "--out", f"{scratch}/a.png", "--dump", f"{scratch}/a.json"], cwd=ROOT, env=env,
                                  capture_output=True, timeout=RENDER_SECONDS).returncode
        except subprocess.TimeoutExpired:
            return 124


def run_corpus(jobs_count):
    env = environment("corpus")
    subprocess.run([sys.executable, "lumilang/render_harness/build.py"], cwd=ROOT, env=env, check=True)
    binary = str(ROOT / "lumilang" / "render_harness" / "build" / "render_harness")
    jobs = render_jobs(binary)
    with concurrent.futures.ThreadPoolExecutor(jobs_count) as pool:
        statuses = list(pool.map(lambda command: render_one(command, env), jobs))
    print(f"corpus: {len(jobs)} renders, {sum(1 for status in statuses if status)} exited non-zero")


def compiled_commands(lines):
    """The `cc` lines of a `cd DIR` block that compile engine sources, each with the `./test` that runs it, outputs in scratch."""
    commands, directory, built = [], None, set()
    for line in lines:
        stripped = re.sub(r"\s+#.*$", "", line.strip())
        if stripped.startswith(("- name:", "run:")):
            directory = None
        elif stripped.startswith("cd "):
            directory = stripped[3:]
        elif directory and stripped.startswith("cc ") and "lumilang" in stripped and "$" not in stripped:
            out = re.search(r"-o (\S+)", stripped).group(1)
            built.add(out)
            commands.append(f"cd {directory} && " + stripped.replace(f"-o {out}", f"-o {where() / out}").replace("cc ", '"$HOSTCC" ', 1))
        elif directory and stripped.startswith("./test_") and stripped.split()[0][2:] in built:
            commands.append(f"cd {directory} && {where() / stripped[2:]}")
    return commands


def python_commands(lines):
    """The python3 lines under HOST_FOLDERS: no shell variable, a chain split into its commands."""
    commands = []
    for line in lines:
        stripped = re.sub(r"\s+#.*$", "", line.strip())
        if not stripped.startswith(("python3 ", "HOST_SANITIZE=1 python3 ")) or "$" in stripped or stripped.endswith("\\"):
            continue
        for part in re.split(r"\s*&&\s*", stripped.rstrip("&| ")):
            try:
                script = next((word for word in shlex.split(part) if word.endswith(".py")), "")
            except ValueError:
                continue
            if script.startswith(HOST_FOLDERS) and not any(skip in part for skip in SKIP_COMMAND) and part not in commands:
                commands.append(part)
    return commands


def workflow_commands():
    """The host test commands build.yml runs, and one `os` run for each scenario file it names."""
    text = WORKFLOW.read_text()
    scenarios = sorted(set(re.findall(r"plugin/host/scenarios/([\w-]+)\.yml", text)))
    return (compiled_commands(text.splitlines()) + python_commands(text.splitlines())
            + [f"python3 plugin/host/harness.py os --scenario plugin/host/scenarios/{name}.yml --out {where() / 'os' / name}"
               for name in scenarios])


def run_commands(label, commands, hide):
    env = environment(label)
    failed = []
    for command in commands:
        try:
            status = subprocess.run(["bash", "-c", command] if command.startswith("cd ") else shlex.split(f"env {command}"), cwd=ROOT, env=env, timeout=COMMAND_SECONDS,
                                    stdout=subprocess.DEVNULL if hide else None, stderr=subprocess.STDOUT if hide else None).returncode
        except subprocess.TimeoutExpired:
            status = 124
        print(f"  exit {status:3} {command}", flush=True)
        if status:
            failed.append(command)
    print(f"{label}: {len(commands)} commands, {len(failed)} exited non-zero; gcda {sum(file.stat().st_size for file in (counter_root() / label).rglob('*.gcda')) >> 10} KiB")


def run(only):
    os.nice(10)
    if only is None:
        shutil.rmtree(counter_root(), ignore_errors=True)
        (where() / "gcda-root").unlink(missing_ok=True)
    jobs_count = int(os.environ.get("HOSTCOVER_JOBS", "3"))
    if only in (None, "corpus"):
        run_corpus(jobs_count)
    if only in (None, "tests"):
        subprocess.run([sys.executable, "lumilang/render_harness/build.py", "--sanitize"], cwd=ROOT, env=environment("tests"), check=True)
        run_commands("tests", [command for command in workflow_commands() if not any(name in command for name in SCENARIOS)], True)
    if only in (None, "scenarios"):
        run_commands("scenarios", [f"python3 {name}" for name in SCENARIOS if (ROOT / name).exists()], False)


def engine_functions(counters):
    """(name, source file, executions) for every engine function one gcda file knows."""
    label_folder = counters.relative_to(counter_root()).parts[0]
    original = Path("/") / counters.relative_to(counter_root() / label_folder)
    rows = []
    with tempfile.TemporaryDirectory() as stage:
        (Path(stage) / "x.gcda").symlink_to(counters)
        (Path(stage) / "x.gcno").symlink_to(original.with_suffix(".gcno"))
        subprocess.run(["gcov", "--json-format", "-o", stage, f"{stage}/x.gcda"], cwd=stage, capture_output=True)
        for report in Path(stage).glob("*.gcov.json.gz"):
            for source in json.load(gzip.open(report))["files"]:
                if "lumilang/engine/" in source["file"]:
                    rows += [(entry["name"], Path(source["file"]).name, entry["execution_count"]) for entry in source["functions"]]
    return rows


@functools.cache
def counts(label):
    """Executions by function name for one pass, and the part (source file) each name is defined in."""
    total, part = defaultdict(int), {}
    files = sorted((counter_root() / label).rglob("*.gcda"))
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for rows in pool.map(engine_functions, files):
            for name, source, executions in rows:
                total[name] += executions
                part.setdefault(name, source)
    return total, part


def sizes():
    with open(SIZES, newline="") as handle:
        return {row["function"]: int(row["bytes"]) for row in csv.DictReader(handle)}


def analyse(labels):
    """The never-run names with bytes, the names under a compile switch, and the sizeless names, for these passes."""
    run_count, part = defaultdict(int), {}
    for label in labels:
        total, parts = counts(label)
        for name, executions in total.items():
            run_count[name] += executions
        part.update({name: source for name, source in parts.items() if name not in part})
    chip = sizes()
    never = {name: chip.get(name, 0) for name, executions in run_count.items() if executions == 0}
    return {"never": never, "part": part, "switch": {name: size for name, size in chip.items() if name not in part},
            "sizeless": sorted(name for name in never if name not in chip), "known": len(run_count)}


def summary(label, result):
    never = result["never"]
    sized = sum(1 for size in never.values() if size)
    print(f"{label:22} never run {sum(never.values()):>7} B in {len(never):>4} functions "
          f"({len(never) - sized} with no chip size); {len(result['switch'])} chip functions have no host definition "
          f"({sum(result['switch'].values())} B)")


def by_part(result):
    parts = defaultdict(lambda: [0, 0])
    for name, size in result["never"].items():
        entry = parts[result["part"].get(name, "?")]
        entry[0] += size
        entry[1] += 1
    return sorted(parts.items(), key=lambda item: -item[1][0])


def report(top):
    pools = {"corpus": ["corpus"], "tests": ["tests"], "corpus+tests": ["corpus", "tests"], "all": list(PASSES)}
    results = {label: analyse(labels) for label, labels in pools.items()}
    for label, result in results.items():
        summary(label, result)
    final = results["all"]
    print("\nnever run, all passes, by engine part (bytes, functions):")
    for source, (size, number) in by_part(final):
        print(f"  {source:28} {size:>7} {number:>4}")
    print(f"\nlargest {top} never-run functions, all passes:")
    for name, size in sorted(final["never"].items(), key=lambda item: -item[1])[:top]:
        print(f"  {size:>6}  {name}  ({final['part'].get(name)})")
    print("\nunder a compile switch the host leaves out (no host definition), largest:")
    for name, size in sorted(final["switch"].items(), key=lambda item: -item[1])[:top]:
        print(f"  {size:>6}  {name}")
    return final


def read_baseline():
    if not BASELINE.exists():
        return {}
    rows = (line.split("#")[0].split() for line in BASELINE.read_text().splitlines())
    return {row[0]: int(row[1]) for row in rows if len(row) >= 2}


def compare(never, baseline):
    """The failures: a never-run function the baseline lacks, and a baseline entry now run or gone."""
    return ([f"never run and not in the baseline: {name} ({never[name]} B)" for name in sorted(never) if name not in baseline]
            + [f"in the baseline but run or gone, lower it with `record`: {name}" for name in sorted(baseline) if name not in never])


def check():
    final = report(0)
    failures = compare(final["never"], read_baseline())
    for failure in failures:
        print(f"FAIL  {failure}")
    print(f"hostcover: {len(failures)} failures against {len(read_baseline())} baselined functions")
    return int(bool(failures))


def record():
    final = analyse(PASSES)
    kept = {name: size for name, size in final["never"].items() if name in read_baseline() or not BASELINE.exists()}
    BASELINE.write_text(f"# Engine functions no host run enters, with C3 bytes ({SIZES_AT}). May only shrink: `hostcover.py record`.\n"
                        + "".join(f"{name} {size}  # {final['part'].get(name)}\n" for name, size in sorted(kept.items())))
    print(f"baseline: {len(kept)} functions, {sum(kept.values())} B")


def selftest():
    baseline = {"a": 1, "b": 2}
    cases = (({"a": 1, "b": 2}, 0, "an unchanged set passes"), ({"a": 1, "b": 2, "c": 3}, 1, "a new never-run function fails"),
             ({"a": 1}, 1, "a function that gained coverage asks for a lower baseline"), ({"a": 1, "z": 9}, 2, "both at once"))
    bad = 0
    for never, want, what in cases:
        got = len(compare(never, baseline))
        print(f"  {'ok  ' if got == want else 'FAIL'}  {what}")
        bad += got != want
    return int(bool(bad))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("command", choices=("run", "report", "check", "record", "selftest"))
    parser.add_argument("--only", choices=PASSES)
    parser.add_argument("--top", type=int, default=30)
    args = parser.parse_args()
    if args.command == "run":
        run(args.only)
    elif args.command == "report":
        report(args.top)
    elif args.command == "check":
        sys.exit(check())
    elif args.command == "record":
        record()
    else:
        sys.exit(selftest())


if __name__ == "__main__":
    main()
