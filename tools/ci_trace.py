#!/usr/bin/env python3
"""ci_trace - which tracked files each step of a build.yml job reads, measured, and the OS job's table of them. @req CI-9

    python3 tools/ci_trace.py run JOB OUT.jsonl [--skip TEXT]... [--only TEXT]... [--env NAME=VALUE]...   in a lab with the job's toolchain
    python3 tools/ci_trace.py run os-e2e-web OUT.jsonl && python3 tools/ci_trace.py run os-e2e OUT.jsonl
    python3 tools/ci_trace.py table OUT.jsonl > tools/os-e2e-reads.json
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
# The wasm module, assembled into the browser simulator, and the steps that load it.
CHAIN = ("The renderer, built and rendered where a pointer is four bytes", "What a document costs the renderer, held to its baseline",
         "The renderer's RAM stays under its frozen ceiling", "The renderer's instructions stay under their frozen ceiling",
         "What each document pattern costs, against its baseline (the scheduled run)",
         "The browser simulator is assembled from the built module", "The same renderer, through the browser's WASI host",
         "One instance, held against the cold boot", "The 2x renderer, twice the layout and none of a panel's figures",
         "Resumed frames - a real drag, and minutes of them with no trap", "Taps, drags and scrolls through the renderer",
         "Every example drag reaches both ends on every board",
         "The tree dump's internal judgements, only where they belong", "The virtual panel, and its bundle")


def steps(job):
    for step in ci_workflow.steps(job):
        if "run" in step and step.get("name"):
            yield step


def tracked():
    listed = subprocess.run(["git", "ls-files", "-z"], capture_output=True, text=True, check=True, cwd=ROOT).stdout
    return [path for path in listed.split("\0") if path and os.path.isfile(ROOT / path) and not os.path.islink(ROOT / path)]


def expand(text, environment):
    text = re.sub(r"\$\{\{\s*env\.(\w+)\s*\}\}", lambda match: environment.get(match.group(1), ""), text)
    return re.sub(r"\$\{\{[^}]*\}\}", "", text)


def trace_step(step, environment, files):
    now = time.time()
    for path in files:
        os.utime(ROOT / path, (1, now))
    started = time.time()
    local = {**environment, **{key: expand(str(value), environment) for key, value in (step.get("env") or {}).items()}}
    result = subprocess.run(["bash", "-e", "-c", expand(step["run"], environment)], env=local, cwd=ROOT, capture_output=True, text=True)
    reads = [path for path in files if os.stat(ROOT / path).st_atime > 100]
    line = {"step": step["name"], "rc": result.returncode, "secs": round(time.time() - started, 1), "reads": reads}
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


def chosen(name, skip, only):
    return not any(text in name for text in skip) and (not only or any(text in name for text in only))


def trace_job(job_name, out_path, skip, only=(), settings=()):
    """Traces JOB's `run:` steps; `only`, when given, keeps the steps whose name holds one of its texts, and `settings` are
    NAME=VALUE pairs a matrix leg sets. What a step appends to $GITHUB_ENV reaches the steps after it, as on a runner."""
    flow = ci_workflow.load(ROOT)
    job = flow["jobs"][job_name]
    environment = job_environment(flow, job, settings)
    files = tracked()
    with open(out_path, "a") as out:
        for step in (step for step in steps(job) if chosen(step["name"], skip, only)):
            line = {"job": job_name, **trace_step(step, environment, files)}
            if os.path.exists(environment["GITHUB_ENV"]):
                environment.update(entry.split("=", 1) for entry in Path(environment["GITHUB_ENV"]).read_text().splitlines() if "=" in entry)
            out.write(json.dumps(line) + "\n")
            out.flush()
            print("%3d %6.1fs %4d reads  %s" % (line["rc"], line["secs"], len(line["reads"]), line["step"]), flush=True)
    return 0


def pattern(path):
    parts = path.split("/")
    return path if len(parts) <= 2 else "/".join(parts[:2]) + "/"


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
    """True when a table entry (a file, or a two-level directory ending in /) names `path`."""
    return any(path == pattern or (pattern.endswith("/") and path.startswith(pattern)) for pattern in patterns)


def misses(lines, committed):
    """[(step, path)]: a file a step read in this trace that the committed table does not name for it, i.e. a diff touching
    only that file would not run the step. A step the table lacks is one miss with path None; a failed step is no evidence."""
    steps = committed["steps"]
    out = []
    for line in (line for line in lines if not line["rc"]):
        if line["step"] not in steps:
            out.append((line["step"], None))
            continue
        out += [(line["step"], path) for path in line["reads"] if not covers(steps[line["step"]], path)]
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
    for label, ok in checks:
        print(("ok   " if ok else "FAIL ") + label)
    print("ci_trace selftest: " + ("ok" if all(ok for _, ok in checks) else "failed"))
    return 0 if all(ok for _, ok in checks) else 1


def read_lines(path):
    return [json.loads(text) for text in Path(path).read_text().splitlines() if text.strip()]


def run_table(argv):
    out = {"how": "python3 tools/ci_trace.py run os-e2e-web and os-e2e, then table", "steps": table(read_lines(argv[1]))}
    wasm = wasm_path(read_lines(argv[1]))
    print(json.dumps(out if wasm is None else {**out, "wasm_path": wasm}, indent=1))
    return 0


def main(argv):
    command = argv[:1]
    if command == ["selftest"]:
        return selftest()
    if command == ["run"] and len(argv) >= 3:
        given = {name: [value for flag, value in zip(argv, argv[1:]) if flag == name] for name in ("--skip", "--only", "--env")}
        return trace_job(argv[1], argv[2], given["--skip"], given["--only"], given["--env"])
    if command == ["audit"] and len(argv) == 3:
        return audit(read_lines(argv[1]), json.loads(Path(argv[2]).read_text()))
    if command == ["table"] and len(argv) == 2:
        return run_table(argv)
    print(__doc__)
    return 0 if command in (["--help"], ["-h"]) else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
