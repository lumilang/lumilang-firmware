#!/usr/bin/env python3
"""ci_trace - which tracked files each step of a build.yml job reads, measured, and the OS job's table of them. @req CI-9

    python3 tools/ci_trace.py run JOB OUT.jsonl [--skip TEXT]... [--group G]... [--only TEXT]... [--env NAME=VALUE]...   in a lab with the job's toolchain
    python3 tools/ci_trace.py run logic OUT.jsonl --group g_host && python3 tools/ci_trace.py table OUT.jsonl > tools/logic-reads.json
    python3 tools/ci_trace.py run os-e2e-web OUT.jsonl && python3 tools/ci_trace.py run os-e2e OUT.jsonl
    python3 tools/ci_trace.py table OUT.jsonl > tools/os-e2e-reads.json
    python3 tools/ci_trace.py run android OUT.jsonl --only NAME... && python3 tools/ci_trace.py table OUT.jsonl > tools/android-reads.json
    python3 tools/ci_trace.py audit OUT.jsonl READS.json          exit 1 and list each file a step read that its entry lacks
    python3 tools/ci_trace.py selftest

`run` runs each `run:` step of JOB in order, a `parallel:` block's one at a time. Before each, every
tracked file's mtime is set to now, so builds and bytecode caches read their sources again, and its
atime to the epoch, so the filesystem (relatime) records the next read; after it, the files read are a
line of OUT. A step whose output another reads (the wasm module, the harness objects) is measured in
the order build.yml runs it. `table` turns the lines into each step's reads as path patterns: a file at
depth one or two as itself, a deeper one as its two-level directory; a step that failed, and the steps
that build what others share, take every step's reads; the browser-simulator chain shares one set.
`wasm_path` is what only the browser-simulator shard reads, which starts it on a pull request (CI-37):
the files its steps read and no host-renderer step does, each as the shallowest directory holding no
file a host step read, else as itself. A trace without both jobs has none, and the shard always runs.
"""
import json
import os
import re
import stat
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import ci_workflow

ROOT = Path(__file__).resolve().parent.parent
# Steps that build or install what later steps share: they run whenever any step of the job does.
SHARED = ("gperf, so the generated word table is actually checked", "cppcheck and clang-tidy", "Node dependencies",
          "The harness can run here", "lumilang render_harness builds", "The tier-2 render the parallel steps share is built",
          "The tier-2 renders and OS images the parallel steps share are built")
# @req CI-54 @req CI-55 - a trace sees the engine's files under lumilang/, a pull request's diff only its pin: these steps read the pin
# too, and it starts their job (ci_changes.web_reach), so an engine over a frozen ceiling is refused on the pull request that moves it.
ENGINE_PIN = "lumilang-engine"
PIN_GATES = ("The renderer's RAM stays under its frozen ceiling", "The renderer's instructions stay under their frozen ceiling")
# The logic job's ungated steps that write what its gated steps read; they run on every pull request.
LOGIC_SETUP = ("The derived firmware headers are written", "Node dependencies",
               "The host tests compile through ccache when the runner has the volume (CI-12)")
# (consumer, producer): the consumer runs the producer's output, so tools/ci_shard.py pins both to one part and both run together.
LOGIC_PAIRS = ()
# Caches a step writes and the next reads again for nothing it depends on.
SKIP_DIRECTORIES = (".git", "__pycache__", ".pytest_cache", ".ruff_cache", ".mypy_cache")
# The wasm module, assembled into the browser simulator, and the steps that load it.
CHAIN = ("The renderer, built and rendered where a pointer is four bytes", "What a document costs the renderer, held to its baseline",
         "The renderer's RAM stays under its frozen ceiling", "The renderer's instructions stay under their frozen ceiling",
         "What each document pattern costs, against its baseline (the scheduled run)",
         "The browser simulator is assembled from the built module", "The same renderer, through the browser's WASI host",
         "One instance, held against the cold boot", "The 2x renderer, twice the layout and none of a panel's figures",
         "Resumed frames - a real drag, and minutes of them with no trap", "Taps, drags and scrolls through the renderer",
         "Every example drag reaches both ends on every board",
         "The tree dump's internal judgements, only where they belong", "The virtual panel, and its bundle")


def steps(job, groups=()):
    """The job's named `run:` steps; with `groups`, only those a `g_<group>` output gates and the set-up steps that feed them."""
    for step in ci_workflow.steps(job):
        if "run" in step and step.get("name") and (not groups or step["name"] in LOGIC_SETUP
                                                   or any(f"outputs.{group} " in str(step.get("if", "")) for group in groups)):
            yield step


def tracked():
    listed = subprocess.run(["git", "ls-files", "-z"], capture_output=True, text=True, check=True, cwd=ROOT).stdout
    return [path for path in listed.split("\0") if path and os.path.isfile(ROOT / path) and not os.path.islink(ROOT / path)]


def directories(files):
    """Every directory holding a tracked file, the top level as "" ."""
    return sorted({path.rsplit("/", depth)[0] for path in files for depth in range(1, path.count("/") + 1)} | {""})


def generated_files(files, since):
    """Untracked files under the tree that changed status at or after `since` (ctime: npm stamps mtimes in the past)."""
    known, out = set(files), []
    for top, names, leaves in os.walk(ROOT):
        names[:] = [name for name in names if name not in SKIP_DIRECTORIES]
        for leaf in leaves:
            path = os.path.relpath(os.path.join(top, leaf), ROOT)
            try:
                status = os.lstat(ROOT / path)
                if path not in known and status.st_ctime >= since and stat.S_ISREG(status.st_mode):   # a link's atime never resets
                    out.append(path)
            except OSError:
                pass
    return out


def expand(text, environment):
    text = re.sub(r"\$\{\{\s*env\.(\w+)\s*\}\}", lambda match: environment.get(match.group(1), ""), text)
    return re.sub(r"\$\{\{[^}]*\}\}", "", text)


def index_path():
    found = subprocess.run(["git", "rev-parse", "--git-path", "index"], capture_output=True, text=True, check=True, cwd=ROOT).stdout.strip()
    return Path(found) if os.path.isabs(found) else ROOT / found


def read_since_reset(path):
    """True when `path` (relative to the tree, "" for its top) was read since its atime was set to 1."""
    try:
        return os.lstat(ROOT / path if path else ROOT).st_atime > 100
    except OSError:
        return False


def reset_times(files, folders, made, index):
    """Every tracked file newer than any build output, and its atime, each folder's, each output's and the index's at 1."""
    now = time.time()
    for path in files:
        os.utime(ROOT / path, (1, now))
    for folder in folders:
        os.utime(ROOT / folder if folder else ROOT, (1, now))
    for path in list(made):
        try:
            os.utime(ROOT / path, (1, os.lstat(ROOT / path).st_mtime))
        except OSError:
            made.pop(path)
    if folders and index.exists():
        os.utime(index, (1, index.stat().st_mtime))


def trace_step(step, environment, files, folders=(), made=None):
    """One step's line: the tracked files it read, and with `folders` the directories it listed, whether it read git's index,
    and which earlier steps' untracked outputs (`made`: path -> step) it read."""
    made = made if made is not None else {}
    index = index_path()
    reset_times(files, folders, made, index)
    time.sleep(0.05)
    started = time.time()
    local = {**environment, **{key: expand(str(value), environment) for key, value in (step.get("env") or {}).items()}}
    result = subprocess.run(["bash", "-e", "-c", expand(step["run"], environment)], env=local, cwd=ROOT, capture_output=True, text=True)
    line = {"step": step["name"], "rc": result.returncode, "secs": round(time.time() - started, 1),
            "reads": [path for path in files if read_since_reset(path)]}
    if folders:
        uses = {producer for path, producer in made.items() if producer != step["name"] and read_since_reset(path)}
        line.update({"lists": [folder for folder in folders if read_since_reset(folder)],
                     "index": index.exists() and index.stat().st_atime > 100, "uses": sorted(uses)})
        made.update(dict.fromkeys(generated_files(files, started), step["name"]))
    return {**line, "error": result.stderr[-2000:]} if result.returncode else line


def job_environment(flow, job, settings):
    """A runner's environment for `job`: the workflow's plain env, the job's, the GitHub files, and the NAME=VALUE `settings`."""
    head = subprocess.run(["git", "rev-parse", "HEAD"], capture_output=True, text=True, check=True, cwd=ROOT).stdout.strip()
    temporary = tempfile.mkdtemp(prefix="ci-trace-")
    return {**os.environ, **{key: str(value) for key, value in (flow.get("env") or {}).items() if "${{" not in str(value)},
            **{key: str(value) for key, value in (job.get("env") or {}).items()},
            "GITHUB_SHA": head, "GITHUB_WORKSPACE": str(ROOT), "CI_BASE_SHA": head, "CI_PR_BASE": "",
            "RUNNER_TEMP": temporary, "GITHUB_ENV": temporary + "/env", "GITHUB_OUTPUT": temporary + "/output",
            "GITHUB_STEP_SUMMARY": temporary + "/summary", **dict(setting.split("=", 1) for setting in settings)}


def chosen(name, skip, only, groups=()):
    """A step `only` names (a text its name holds), or with `groups` a set-up step that feeds them; never one `skip` names."""
    return not any(text in name for text in skip) and (not only or any(text in name for text in only) or bool(groups) and name in LOGIC_SETUP)


def trace_job(job_name, out_path, skip, groups=(), only=(), settings=()):
    """Traces JOB's `run:` steps; `only` keeps the steps whose name holds one of its texts, `settings` are NAME=VALUE pairs a matrix
    leg sets, and what a step appends to $GITHUB_ENV reaches the steps after it. For the logic job (`groups` given) it also records
    directory listings, the index and untracked outputs, with no CI_BASE_SHA so a step's own inner gate runs what it gates."""
    flow = ci_workflow.load(ROOT)
    job = flow["jobs"][job_name]
    environment = {**job_environment(flow, job, settings), "CI_SHARD": "", **({"CI_BASE_SHA": ""} if groups else {})}
    files = tracked()
    folders = directories(files) if groups else ()
    made = {}
    with open(out_path, "a") as out:
        for step in (step for step in steps(job, groups) if chosen(step["name"], skip, only, groups)):
            line = {"job": job_name, **trace_step(step, environment, files, folders, made)}
            if os.path.exists(environment["GITHUB_ENV"]):
                environment.update(entry.split("=", 1) for entry in Path(environment["GITHUB_ENV"]).read_text().splitlines() if "=" in entry)
            out.write(json.dumps(line) + "\n")
            out.flush()
            print("%3d %6.1fs %4d reads  %s" % (line["rc"], line["secs"], len(line["reads"]), line["step"]), flush=True)
    return 0


def own_patterns(line):
    """One traced step's own patterns: its files, `DIR/+` per listed directory, or `*` when it read the index or failed."""
    if line.get("index") or line["rc"]:
        return {"*"}
    return set(line["reads"]) | {f"{folder}/+" if folder else "+" for folder in line.get("lists", ())}


def logic_table(lines, pairs=LOGIC_PAIRS):
    """{step: [patterns]} for the logic job, from own_patterns. A step that read what a LOGIC_SETUP step wrote also reads
    what that step read; a LOGIC_PAIRS pair shares its reads both ways. Another step's output read in the trace is
    incidental: CI runs the parts apart and a parallel block's members side by side, so no step may need it."""
    own = {line["step"]: own_patterns(line) for line in lines}
    joined = {step: set(reads) for step, reads in own.items()}
    for line in lines:
        for producer in set(line.get("uses", ())) & set(LOGIC_SETUP) & set(own):
            joined[line["step"]] |= own[producer]
    for consumer, producer in pairs:
        if consumer in joined and producer in joined:
            joined[consumer] = joined[producer] = joined[consumer] | joined[producer]
    return {step: ["*"] if "*" in reads else sorted(reads) for step, reads in sorted(joined.items())}


def pattern(path):
    parts = path.split("/")
    return path if len(parts) <= 2 else "/".join(parts[:2]) + "/"


def android_pattern(path):
    """A file three levels deep or less as itself, a deeper one as its three-level directory (a component, a shim tree)."""
    parts = path.split("/")
    return path if len(parts) <= 3 else "/".join(parts[:3]) + "/"


def android_table(lines):
    """{step: [patterns]} for the Android job's unit-test steps, each traced alone; a failed step reads everything."""
    return {line["step"]: ["*"] if line["rc"] else sorted({android_pattern(path) for path in line["reads"]}) for line in lines}


def table(lines):
    """{step: [patterns]} from `run`'s lines, the shared steps, failures and the chain widened as the docstring says."""
    own = {line["step"]: {pattern(path) for path in line["reads"]} for line in lines}
    every = set().union(*own.values()) if own else set()
    chain = set().union(*(own.get(step, set()) for step in CHAIN))
    out = {}
    for line in lines:
        step = line["step"]
        wide = step in SHARED or line["rc"] != 0
        out[step] = sorted(every if wide else chain if step in CHAIN else own[step])
    for step in CHAIN:
        out.setdefault(step, sorted(chain))
    return dict(sorted(out.items()))


def wasm_path(lines):
    """The patterns only the browser-simulator shard reads, or None when the lines do not hold both jobs."""
    def reads(job, shared):
        return {path for line in lines if line.get("job") == job and (shared or line["step"] not in SHARED)
                for path in line["reads"]}
    web, host = reads("os-e2e-web", False), reads("os-e2e", True)
    if not web or not host:
        return None
    host_directories = {path.rsplit("/", depth)[0] + "/" for path in host for depth in range(1, path.count("/") + 1)}
    out = set()
    for path in web - host:
        parts = path.split("/")
        prefixes = ["/".join(parts[:depth]) + "/" for depth in range(1, len(parts))]
        out.add(next((prefix for prefix in prefixes if prefix not in host_directories), path))
    return sorted(out)


def covers(patterns, path):
    """True when a table entry (a file, a directory ending in /, a listing DIR/+, or `*`) names `path`."""
    return any(path == pattern or pattern == "*" or (pattern.endswith("/") and path.startswith(pattern)) for pattern in patterns)


def misses(lines, committed):
    """[(step, path)]: a file a step read in this trace that the committed table does not name for it, i.e. a diff touching
    only that file would not run the step. A step the table lacks is one miss with path None; a failed step is no evidence."""
    steps = committed["steps"]
    out = []
    for line in (line for line in lines if not line["rc"]):
        if line["step"] not in steps:
            out.append((line["step"], None))
            continue
        held = steps[line["step"]]
        out += [(line["step"], path) for path in line["reads"] if not covers(held, path)]
        out += [(line["step"], f"{folder}/+" if folder else "+") for folder in line.get("lists", ())
                if not covers(held, f"{folder}/+" if folder else "+")]
        out += [(line["step"], "*") for _ in [1] if line.get("index") and "*" not in held]
    return out


def audit(lines, committed):
    """The map audit (run by main's scheduled run, which selects nothing): exit 1 listing every miss, 0 when the table covers them."""
    found = misses(lines, committed)
    for step, path in found:
        print(f"MISS  {step}: " + ("not in the committed table" if path is None else f"read {path}, which its entry does not name"))
    print(f"ci_trace audit: {len(lines)} steps traced, {len(found)} misses")
    return 1 if found else 0


def selftest():
    lines = [{"step": "a", "rc": 0, "reads": ["lumilang/engine/lumilang.c", "lumilang/test_a.py"]},
             {"step": "b", "rc": 1, "reads": ["tools/x.py"]},
             {"step": SHARED[0], "rc": 0, "reads": []},
             {"step": CHAIN[0], "rc": 0, "reads": ["tools/wasmsim/wasmsim.py"]}]
    got = table(lines)
    both_jobs = [{"job": "os-e2e-web", "step": CHAIN[0], "rc": 0,
               "reads": ["lumilang/engine/lumilang.c", "tools/wasmsim/wasmsim.py", "tools/websim/sim.js", "tools/websim/test_drag.js"]},
              {"job": "os-e2e-web", "step": SHARED[0], "rc": 0, "reads": ["lumilang/render_harness/build.py"]},
              {"job": "os-e2e", "step": "host", "rc": 0, "reads": ["lumilang/engine/lumilang.c", "tools/websim/sim.js"]}]
    wasm = wasm_path(both_jobs)
    checks = [("wasm_path: a file both jobs read is left out", "lumilang/engine/lumilang.c" not in wasm),
              ("wasm_path: a directory no host step reads is a prefix", "tools/wasmsim/" in wasm),
              ("wasm_path: in a directory a host step reads, a file is itself", wasm == ["tools/wasmsim/", "tools/websim/test_drag.js"]),
              ("wasm_path: a shared build step of the web shard adds nothing", "lumilang/render_harness/" not in wasm),
              ("wasm_path: lines without both jobs give none", wasm_path(lines) is None and wasm_path(both_jobs[:2]) is None),
              ("a deep file is its two-level directory, a shallow one itself", got["a"] == ["lumilang/engine/", "lumilang/test_a.py"]),
              ("a failed step takes every step's reads", "lumilang/engine/" in got["b"] and "tools/x.py" in got["b"]),
              ("a shared step takes every step's reads", "tools/wasmsim/" in got[SHARED[0]]),
              ("a chain step untraced still gets the chain's reads", got[CHAIN[-1]] == ["tools/wasmsim/"])]
    held = {"steps": {"a": ["lumilang/engine/", "lumilang/test_a.py"], "c": ["tools/x.py"]}}
    traced = [{"step": "a", "rc": 0, "reads": ["lumilang/engine/lumilang.c", "lumilang/test_a.py"]},
              {"step": "c", "rc": 0, "reads": ["tools/x.py", "tools/y.py"]},
              {"step": "new", "rc": 0, "reads": []}, {"step": "bad", "rc": 1, "reads": ["z"]}]
    checks += [("audit: a read inside an entry is no miss", misses(traced[:1], held) == []),
               ("audit: a read outside the entry is a miss, named with its path", misses(traced[1:2], held) == [("c", "tools/y.py")]),
               ("audit: a traced step the table lacks is a miss", misses(traced[2:3], held) == [("new", None)]),
               ("audit: a failed step is no evidence", misses(traced[3:], held) == []),
               ("audit: the dropped file of an entry is caught (mutant)", misses(traced[:1], {"steps": {"a": ["lumilang/test_a.py"]}}) == [("a", "lumilang/engine/lumilang.c")])]
    consumer, producer = "a consumer", "its producer"   # LOGIC_PAIRS may be empty; the join is shown on a pair of its own
    logic = [{"step": consumer, "rc": 0, "reads": ["boards/a.yml"], "lists": ["boards"], "index": False, "uses": [producer, "v"]},
             {"step": producer, "rc": 0, "reads": ["tools/gen.py"], "lists": [], "index": False, "uses": []},
             {"step": LOGIC_SETUP[0], "rc": 0, "reads": ["tools/h.py"], "lists": [], "index": False, "uses": []},
             {"step": "z", "rc": 0, "reads": ["tools/z.py"], "lists": [], "index": False, "uses": [LOGIC_SETUP[0]]},
             {"step": "w", "rc": 0, "reads": [], "lists": [], "index": True, "uses": []}]
    logic.append({"step": "v", "rc": 0, "reads": ["tools/v.py"], "lists": [], "index": False, "uses": []})
    joined = logic_table(logic, ((consumer, producer),))
    checks += [("logic: a file is itself and a listed directory is DIR/+", {"boards/a.yml", "boards/+"} <= set(joined[consumer])),
               ("logic: a pair's consumer reads its producer's reads", "tools/gen.py" in joined[consumer]),
               ("logic: a pair's producer runs whenever its consumer would", "boards/+" in joined[producer]),
               ("logic: another step's output read in passing joins nothing", "tools/v.py" not in joined[consumer]
                and "boards/a.yml" not in joined["v"]),
               ("logic: a set-up producer is not widened by its consumers", "tools/z.py" not in joined[LOGIC_SETUP[0]]
                and "tools/h.py" in joined["z"]),
               ("logic: a step that read git's index reads every path", joined["w"] == ["*"]),
               ("audit: a listing the entry lacks is a miss", misses(logic[:1], {"steps": {consumer: ["boards/a.yml"]}}) == [(consumer, "boards/+")]),
               ("audit: an index read without * is a miss", misses(logic[4:5], {"steps": {"w": ["tools/"]}}) == [("w", "*")])]
    android = android_table([{"step": "u", "rc": 0, "reads": ["plugin/host/harness.py", "plugin/host/shim/freertos/task.h", "tools/x.py"]},
                             {"step": "f", "rc": 1, "reads": ["android/test/t.py"]}])
    checks += [("android: three levels deep is the file, deeper its three-level directory, a failed step everything",
                android == {"u": ["plugin/host/harness.py", "plugin/host/shim/", "tools/x.py"], "f": ["*"]})]
    for label, ok in checks:
        print(("ok   " if ok else "FAIL ") + label)
    print("ci_trace selftest: " + ("ok" if all(ok for _, ok in checks) else "failed"))
    return 0 if all(ok for _, ok in checks) else 1


def read_lines(path):
    return [json.loads(text) for text in Path(path).read_text().splitlines() if text.strip()]


def run_table(argv):
    lines = read_lines(argv[1])
    if lines and all(line.get("job") == "logic" for line in lines):
        print(json.dumps({"how": "python3 tools/ci_trace.py run logic OUT.jsonl --group g_host, then table", "steps": logic_table(lines)}, indent=1))
        return 0
    if lines and all(line.get("job") == "android" for line in lines):
        print(json.dumps({"how": "python3 tools/ci_trace.py run android OUT.jsonl --only NAME (each step named here), then table",
                          "steps": android_table(lines)}, indent=1))
        return 0
    out = {"how": "python3 tools/ci_trace.py run os-e2e-web and os-e2e, then table", "steps": table(read_lines(argv[1]))}
    wasm = wasm_path(read_lines(argv[1]))
    print(json.dumps(out if wasm is None else {**out, "wasm_path": wasm}, indent=1))
    return 0


def main(argv):
    command = argv[:1]
    if command == ["selftest"]:
        return selftest()
    if command == ["run"] and len(argv) >= 3:
        given = {name: [value for flag, value in zip(argv, argv[1:]) if flag == name] for name in ("--skip", "--group", "--only", "--env")}
        return trace_job(argv[1], argv[2], given["--skip"], given["--group"], given["--only"], given["--env"])
    if command == ["audit"] and len(argv) == 3:
        return audit(read_lines(argv[1]), json.loads(Path(argv[2]).read_text()))
    if command == ["table"] and len(argv) == 2:
        return run_table(argv)
    print(__doc__)
    return 0 if command in (["--help"], ["-h"]) else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
