#!/usr/bin/env python3
"""ci_trace - which tracked files each step of a build.yml job reads, measured, and the OS job's table of them. @req CI-9

    python3 tools/ci_trace.py run JOB OUT.jsonl [--skip TEXT]...   in a lab with the job's toolchain
    python3 tools/ci_trace.py table OUT.jsonl > tools/os-e2e-reads.json
    python3 tools/ci_trace.py selftest

`run` runs each `run:` step of JOB in order, a `parallel:` block's one at a time. Before each, every
tracked file's mtime is set to now, so builds and bytecode caches read their sources again, and its
atime to the epoch, so the filesystem (relatime) records the next read; after it, the files read are a
line of OUT. A step whose output another reads (the wasm module, the harness objects) is measured in
the order build.yml runs it. `table` turns the lines into each step's reads as path patterns: a file at
depth one or two as itself, a deeper one as its two-level directory; a step that failed, and the steps
that build what others share, take every step's reads; the browser-simulator chain shares one set.
"""
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
# Steps that build or install what later steps share: they run whenever any step of the job does.
SHARED = ("gperf, so the generated word table is actually checked", "cppcheck and clang-tidy", "Node dependencies",
          "The harness can run here", "lumilang render_harness builds", "The tier-2 render the parallel steps share is built")
# The wasm module, assembled into the browser simulator, and the steps that load it.
CHAIN = ("The renderer, built and rendered where a pointer is four bytes", "What a document costs the renderer, held to its baseline",
         "What each document pattern costs, against its baseline (the scheduled run)",
         "The browser simulator is assembled from the built module", "The same renderer, through the browser's WASI host",
         "One instance, held against the cold boot", "The 2x renderer, twice the layout and none of a panel's figures",
         "Resumed frames - a real drag, and minutes of them with no trap", "Taps, drags and scrolls through the renderer",
         "The tree dump's internal judgements, only where they belong", "Touch surfaces, against the hit model",
         "The virtual panel, and its bundle")


def steps(job):
    for top in job.get("steps", []):
        for step in top.get("parallel", [top]):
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
    result = subprocess.run(["bash", "-e", "-c", expand(step["run"], environment)], environment=local, cwd=ROOT, capture_output=True, text=True)
    reads = [path for path in files if os.stat(ROOT / path).st_atime > 100]
    return {"step": step["name"], "rc": result.returncode, "secs": round(time.time() - started, 1), "reads": reads}


def trace_job(job_name, out_path, skip):
    job = yaml.safe_load((ROOT / ".github/workflows/build.yml").read_text())["jobs"][job_name]
    head = subprocess.run(["git", "rev-parse", "HEAD"], capture_output=True, text=True, check=True, cwd=ROOT).stdout.strip()
    environment = {**os.environ, **{key: str(value) for key, value in (job.get("env") or {}).items()},
           "GITHUB_SHA": head, "GITHUB_WORKSPACE": str(ROOT), "CI_BASE_SHA": head, "CI_PR_BASE": "",
           "RUNNER_TEMP": tempfile.mkdtemp(prefix="ci-trace-")}
    files = tracked()
    with open(out_path, "a") as out:
        for step in steps(job):
            if any(text in step["name"] for text in skip):
                continue
            line = trace_step(step, environment, files)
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


def selftest():
    lines = [{"step": "a", "rc": 0, "reads": ["lumilang/engine/lumilang.c", "lumilang/test_a.py"]},
             {"step": "b", "rc": 1, "reads": ["tools/x.py"]},
             {"step": SHARED[0], "rc": 0, "reads": []},
             {"step": CHAIN[0], "rc": 0, "reads": ["tools/wasmsim/wasmsim.py"]}]
    got = table(lines)
    checks = [("a deep file is its two-level directory, a shallow one itself", got["a"] == ["lumilang/engine/", "lumilang/test_a.py"]),
              ("a failed step takes every step's reads", "lumilang/engine/" in got["b"] and "tools/x.py" in got["b"]),
              ("a shared step takes every step's reads", "tools/wasmsim/" in got[SHARED[0]]),
              ("a chain step untraced still gets the chain's reads", got[CHAIN[-1]] == ["tools/wasmsim/"])]
    for label, ok in checks:
        print(("ok   " if ok else "FAIL ") + label)
    print("ci_trace selftest: " + ("ok" if all(ok for _, ok in checks) else "failed"))
    return 0 if all(ok for _, ok in checks) else 1


def main(argv):
    if argv[:1] == ["selftest"]:
        return selftest()
    if argv[:1] == ["run"] and len(argv) >= 3:
        skip = [value for flag, value in zip(argv, argv[1:]) if flag == "--skip"]
        return trace_job(argv[1], argv[2], skip)
    if argv[:1] == ["table"] and len(argv) == 2:
        lines = [json.loads(text) for text in Path(argv[1]).read_text().splitlines() if text.strip()]
        print(json.dumps({"how": "python3 tools/ci_trace.py run os-e2e, then table", "steps": table(lines)}, indent=1))
        return 0
    print(__doc__)
    return 0 if argv[:1] in (["--help"], ["-h"]) else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
