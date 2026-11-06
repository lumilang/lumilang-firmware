#!/usr/bin/env python3
"""
Two branches that add to the same register or baseline merge clean, and each is shown able to fail.

Scratch git repositories, the real `.gitattributes`: `.github/ci-checks.yml` takes two new checks
because it is in step order (it conflicts when both are put_first, the old habit), and the copy
baseline takes two fingerprints by union (and conflicts without the attribute). The memory
baseline's figures need no attribute: a change records only what it grew, so two changes raising different
figures merge, two raising one figure conflict, and a full record, which also moves the provenance line,
conflicts with any other. `python3 tools/test_baseline_merge.py`, under a second.

@req CI-40
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
CHECKS = ".github/ci-checks.yml"
COPY_BASELINE = "tools/copy-baseline.txt"
ENTRY_START = re.compile(r"(?m)^(?=  - step: )")


def git_in(repository, *args):
    run = subprocess.run(["git", "-C", str(repository), *args], capture_output=True, text=True)
    return run.returncode, run.stdout + run.stderr


def merge_two(attributes, base, first_side, second_side):
    """Files {path: text} of branch a merged with branch b, and whether git stopped on a conflict."""
    with tempfile.TemporaryDirectory() as scratch:
        repository = Path(scratch)
        git_in(repository, "init", "-q", "-b", "main")
        git_in(repository, "config", "user.name", "t")
        git_in(repository, "config", "user.email", "t@example.com")
        (repository / ".gitattributes").write_text(attributes)

        def commit(files, message):
            for path, text in files.items():
                (repository / path).parent.mkdir(parents=True, exist_ok=True)
                (repository / path).write_text(text)
            git_in(repository, "add", "-A")
            git_in(repository, "commit", "-q", "-m", message)

        commit(base, "base")
        for name, files in (("a", first_side), ("b", second_side)):
            git_in(repository, "checkout", "-q", "-b", name, "main")
            commit(files, name)
        git_in(repository, "checkout", "-q", "a")
        code, _ = git_in(repository, "merge", "-q", "--no-edit", "b")
        merged = {path: (repository / path).read_text() for path in base}
        return merged, code != 0


def register_text(head, entries):
    return head + "\nchecks:\n" + "".join(entries)


def step_of(entry):
    return yaml.safe_load(entry)[0]["step"]


def check_entry_order():
    text = (ROOT / CHECKS).read_text()
    names = [check["step"] for check in yaml.safe_load(text)["checks"]]
    assert names == sorted(names), f"{CHECKS} is not in step order"
    head, _, body = text.partition("\nchecks:\n")
    entries = [chunk for chunk in ENTRY_START.split(body) if chunk]
    first, second = entries[len(entries) // 4], entries[3 * len(entries) // 4]
    kept = [entry for entry in entries if entry not in (first, second)]
    base = register_text(head, kept)

    def in_order(entry):
        return register_text(head, sorted(kept + [entry], key=step_of))

    def put_first(entry):
        return register_text(head, [entry] + kept)

    merged, conflict = merge_two("", {CHECKS: base}, {CHECKS: in_order(first)}, {CHECKS: in_order(second)})
    assert not conflict and merged[CHECKS] == text, "two checks added in step order did not merge to the register"
    _, conflict = merge_two("", {CHECKS: base}, {CHECKS: put_first(first)}, {CHECKS: put_first(second)})
    assert conflict, "two checks put_first did not conflict, so the order proves nothing"
    print("ok    two checks added in step order merge clean; both prepended conflict (able to fail)")


def check_copy_baseline():
    attributes = (ROOT / ".gitattributes").read_text()
    lines = (ROOT / COPY_BASELINE).read_text().splitlines()
    assert lines == sorted(lines) and all(re.fullmatch(r"[0-9a-f]+\t\d+", line) for line in lines), \
        f"{COPY_BASELINE} is not sorted hash<TAB>count lines"

    def with_line(hash_prefix):
        return {COPY_BASELINE: "\n".join(sorted(lines + [f"{hash_prefix}\t2"])) + "\n"}

    base = {COPY_BASELINE: "\n".join(lines) + "\n"}
    merged, conflict = merge_two(attributes, base, with_line("aaaa"), with_line("aaab"))
    held = merged[COPY_BASELINE].splitlines()
    assert not conflict and {"aaaa\t2", "aaab\t2"} <= set(held) and held == sorted(held), "two fingerprints did not both stay"
    _, conflict = merge_two("", base, with_line("aaaa"), with_line("aaab"))
    assert conflict, "without the attribute two fingerprints in one gap merged, so the attribute proves nothing"
    print("ok    two fingerprints added to the copy baseline both stay; without the attribute they conflict")


def written(document):
    """A baseline in the layout its recorders write."""
    return json.dumps(document, indent=1, sort_keys=True) + "\n"


def check_ratchet_records():
    """The memory baseline as `memhistory` records it: a raise per pull request, the scheduled run's saving."""
    import memhistory
    path = "benchmarks/memory-baseline.json"
    base = json.loads((ROOT / path).read_text())
    keys = sorted(base["figures"])
    near, far, last = keys[3], keys[len(keys) // 2], keys[-4]

    def recorded(key, value, kinds):
        return {path: written(memhistory.baseline_with(base, {**base["figures"], key: value}, kinds))}

    def grown(key):
        return recorded(key, base["figures"][key] * 2 + 100, memhistory.RAISES)

    def changed(files):
        return {key for key, value in json.loads(files[path])["figures"].items() if base["figures"][key] != value}

    start = {path: written(base)}
    merged, conflict = merge_two("", start, grown(near), grown(far))
    assert not conflict and changed(merged) == {near, far}, "two changes raising different figures did not both stay"
    saving = recorded(last, base["figures"][last] // 2, memhistory.SAVINGS)
    merged, conflict = merge_two("", start, grown(near), saving)
    assert not conflict and changed(merged) == {near, last}, "a raise and the scheduled run's saving did not both stay"
    _, conflict = merge_two("", start, grown(near), recorded(near, base["figures"][near] * 3, memhistory.RAISES))
    assert conflict, "two changes raising one figure merged, so a figure could be recorded past the other's growth"

    def full(key, commit):
        figures = {**base["figures"], key: base["figures"][key] * 2 + 100}
        return {path: written({"measured_at": commit, "tolerance": base["tolerance"], "figures": figures})}
    _, conflict = merge_two("", start, full(near, "1" * 40), full(far, "2" * 40))
    assert conflict, "two full records of different figures merged, so the provenance line proves nothing"
    print("ok    two changes raising different figures merge clean, one figure conflicts, a full record conflicts (able to fail)")


def main():
    check_entry_order()
    check_copy_baseline()
    check_ratchet_records()
    return 0


if __name__ == "__main__":
    sys.exit(main())
