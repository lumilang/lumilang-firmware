#!/usr/bin/env python3
"""ci_kept - what a build tree kept between CI jobs was built from, so a skipped build step never leaves a test on other bytes. @req CI-12

    python3 tools/ci_when.py ... --step JOB/NAME --kept DIR [--kept DIR]... (--check | -- COMMAND)
    python3 tools/ci_kept.py park STATUS PARK   an OS job's park step: record, then move its trees to PARK

A runner's slot keeps its trees for the next job of ANY branch. `--kept` lets a step its diff would skip be skipped only
when the first DIR's record says the step's products were built from this checkout's bytes on every path the step reads,
and no file under any DIR has moved since (another job built into it); a missing, foreign or moved record runs the step,
and says why. Each step given --kept is noted under $RUNNER_TEMP; `park` then records, for each noted step, this checkout's
blobs (`git ls-files -s`) and its DIRs' files - when STATUS is success and the checkout is clean, else it drops the record.
A harness build over a foreign tree is exact: it judges each object by its sources' bytes, not mtimes (display-fleet#3135).
"""
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

RECORD = ".ci-kept"
# What an OS job parks, by its name in the park; the take-back steps in build.yml move the same three back.
PARKED = {"host": "plugin/host/build", "render": "lumilang/render_harness/build", "wasm": "tools/wasmsim/build"}


def slug(step):
    return re.sub(r"[^A-Za-z0-9]+", "-", step).strip("-")[:60] + "-" + hashlib.sha1(step.encode()).hexdigest()[:8]


def record_file(trees, step):
    return Path(trees[0]) / RECORD / f"{slug(step)}.json"


def blobs():
    """{path: "mode blob"} of the index, which a checkout leaves at HEAD; a submodule is its pinned commit."""
    listing = subprocess.run(["git", "ls-files", "-s", "-z"], capture_output=True, text=True, check=True).stdout
    return {path: meta.rsplit(" ", 1)[0] for meta, _, path in (entry.partition("\t") for entry in listing.split("\0") if entry)}


def files(trees):
    """One digest over every file under TREES (path, size, mtime), the records left out; a missing tree is its own word."""
    digest = hashlib.blake2b(digest_size=16)
    for top in trees:
        digest.update(f"\0{top}\0".encode())
        if not Path(top).is_dir():
            digest.update(b"absent")
            continue
        for root, directories, names in os.walk(top):
            directories[:] = sorted(directory for directory in directories if directory != RECORD)
            for name in sorted(names):
                path = os.path.join(root, name)
                try:
                    info = os.lstat(path)
                except OSError:
                    continue
                digest.update(f"{os.path.relpath(path, top)}\0{info.st_size}\0{info.st_mtime_ns}\n".encode())
    return digest.hexdigest()


def mismatch(step, trees, reads):
    """Why TREES do not hold what `step` builds from this checkout, or "" when they do; `reads(path)` says what it reads."""
    absent = [tree for tree in trees if not Path(tree).is_dir()]
    if absent:
        return f"{' '.join(absent)} is not on this runner (a fresh workspace keeps no tree)"
    try:
        record = json.loads(record_file(trees, step).read_text())
    except (OSError, ValueError):
        return f"{trees[0]} holds no record of a build of this step"
    if record.get("files") != files(trees):
        return f"a file under {' '.join(trees)} changed since its record (another job built into it)"
    now, then = blobs(), record.get("blobs") or {}
    other = sorted(path for path in set(now) | set(then) if now.get(path) != then.get(path) and reads(path))
    if other:
        return f"{trees[0]} was built from other bytes of {len(other)} path(s) this step reads ({', '.join(other[:3])})"
    return ""


def notes():
    scratch = os.environ.get("RUNNER_TEMP")
    return Path(scratch) / "ci-kept" if scratch else None


def note(step, trees):
    """Remember that this job ran or vouched for `step`'s TREES, for `park`; outside a CI job there is nothing to park."""
    where = notes()
    if where:
        where.mkdir(parents=True, exist_ok=True)
        (where / f"{slug(step)}.json").write_text(json.dumps({"step": step, "trees": trees}))


def park(status, destination):
    """Record each noted step's TREES as built from this checkout, or drop the record when the job failed or the checkout
    moved; then move the OS trees into `destination`, whatever the recording did."""
    try:
        record(status)
    except Exception as error:   # noqa: BLE001 - a record left as it was is still true until its tree's files move
        print(f"::warning::ci_kept: the kept trees' records were not written ({error}), so their next job builds them")
    shutil.rmtree(destination, ignore_errors=True)
    Path(destination).mkdir(parents=True)
    for name, tree in PARKED.items():
        if Path(tree).is_dir():
            shutil.move(tree, Path(destination) / name)
    return 0


def record(status):
    where = notes()
    clean = subprocess.run(["git", "diff", "--quiet"]).returncode == 0
    for path in sorted(where.glob("*.json")) if where and where.is_dir() else []:
        noted = json.loads(path.read_text())
        step, trees = noted["step"], noted["trees"]
        target = record_file(trees, step)
        if status == "success" and clean and Path(trees[0]).is_dir():
            target.parent.mkdir(exist_ok=True)
            target.write_text(json.dumps({"step": step, "blobs": blobs(), "files": files(trees)}))
            print(f"ci_kept: {trees[0]} records this checkout for {step}")
        else:
            target.unlink(missing_ok=True)
            why = f"the job ended {status}" if status != "success" else "an uncommitted edit" if not clean else "no tree"
            print(f"ci_kept: {trees[0]} keeps no record for {step} ({why})")


if __name__ == "__main__":
    if len(sys.argv) != 4 or sys.argv[1] != "park":
        print(__doc__)
        sys.exit(2)
    sys.exit(park(sys.argv[2], sys.argv[3]))
