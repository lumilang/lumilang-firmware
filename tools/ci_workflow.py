#!/usr/bin/env python3
"""ci_workflow - the one reader of .github/workflows/build.yml; every tool asks it for jobs and steps. @req CI-39

A step layout change (a generated file, step groups) is learned here and nowhere else.
    python3 tools/ci_workflow.py flat [--revision REV]   one JSON line per job header and step, in run order
    python3 tools/ci_workflow.py same REV                exits 1 unless REV's flat list equals this tree's
    python3 tools/ci_workflow.py checkouts               exits 1 on a full-history checkout that clones file contents
    python3 tools/ci_workflow.py selftest
`PyYAML` is imported on use: the IDF image has none, and a caller there must degrade, not crash.
"""
import argparse
import difflib
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WORKFLOW = ".github/workflows/build.yml"


def parse(text):
    """The workflow mapping of a build.yml text; ValueError when it is not one."""
    import yaml
    try:
        doc = yaml.load(text, Loader=getattr(yaml, "CSafeLoader", yaml.SafeLoader))
    except yaml.YAMLError as error:
        raise ValueError(f"{WORKFLOW} does not parse: {error}") from error
    if not isinstance(doc, dict):
        raise ValueError(f"{WORKFLOW} is not a mapping")
    return doc


def load(root=ROOT, revision=None):
    """The parsed workflow of a tree, or of `revision` in the repository at `root`; ValueError if unreadable."""
    if revision is None:
        return parse((Path(root) / WORKFLOW).read_text())
    shown = subprocess.run(["git", "show", f"{revision}:{WORKFLOW}"], capture_output=True, text=True, cwd=root)
    if shown.returncode:
        raise ValueError(f"{revision}:{WORKFLOW} cannot be read: {shown.stderr.strip()}")
    return parse(shown.stdout)


def blocks(job):
    """A job's steps as written: a `parallel:` block is one member of the list."""
    return job.get("steps") or []


def steps(job):
    """A job's steps in run order, each `parallel:` block's members in its place."""
    return [member for top in blocks(job) for member in top.get("parallel", [top])]


def step_key(step):
    """The name of a step, else its action, else the first line of its script."""
    return step.get("name") or step.get("uses") or str(step.get("run", "")).strip().split("\n")[0]


def flat(doc):
    """[(job id, step index or None, mapping)]: every job header (no steps), then its steps, in order."""
    out = []
    for job_id, job in (doc.get("jobs") or {}).items():
        out.append((job_id, None, {key: value for key, value in job.items() if key != "steps"}))
        out += [(job_id, index, step) for index, step in enumerate(steps(job))]
    return out


def lines(doc):
    """flat(doc) as sorted-key JSON lines: what two layouts must agree on."""
    return [json.dumps({"job": job_id, "step": index, **item}, sort_keys=True) for job_id, index, item in flat(doc)]


def full_clones(label, doc):
    """Each actions/checkout with `fetch-depth: 0` and no `filter`: a cold pod clones every blob of 1,000+ branches (~210 s)."""
    return [f"{label}{job_id}/{step_key(step)}: `fetch-depth: 0` without `filter: blob:none` clones every file of the history"
            for job_id, index, step in flat(doc) if index is not None
            and str(step.get("uses", "")).startswith("actions/checkout@")
            and str((step.get("with") or {}).get("fetch-depth", "")) == "0" and not (step.get("with") or {}).get("filter")]


def checkouts(root=ROOT):
    """full_clones over every workflow under .github/workflows/."""
    return [finding for path in sorted(Path(root, WORKFLOW).parent.glob("*.y*ml"))
            for finding in full_clones(f"{path.name}: ", parse(path.read_text()))]


def selftest():
    sample = parse("jobs:\n  a:\n    name: A\n    steps:\n      - {name: s, run: x}\n      - parallel:\n          - {name: p, run: y, if: z}\n")
    failures = []
    if [(job_id, index, item.get("name")) for job_id, index, item in flat(sample)] != [("a", None, "A"), ("a", 0, "s"), ("a", 1, "p")]:
        failures.append("flat lists the header, then steps with a parallel block's members in place")
    if lines(sample)[2] == lines(parse("jobs:\n  a:\n    steps:\n      - {name: s, run: x}\n      - {name: p, run: y}\n"))[2]:
        failures.append("a dropped `if:` changes the flat list")
    clones = parse("jobs:\n  a:\n    steps:\n      - {uses: actions/checkout@v4, with: {fetch-depth: 0}}\n"
                   "      - {uses: actions/checkout@v4, with: {fetch-depth: 0, filter: blob:none}}\n"
                   "      - {uses: actions/checkout@v4, with: {fetch-depth: '0'}}\n      - {uses: actions/checkout@v4}\n")
    if len(full_clones("", clones)) != 2:
        failures.append("full_clones names the two depth-0 checkouts without a filter, and only them")
    for bad in ("- a\n", "a: [\n"):
        try:
            parse(bad)
            failures.append(f"{bad!r} is refused")
        except ValueError:
            pass
    print("ci_workflow selftest:", "ok" if not failures else "; ".join(failures))
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    flat_parser = sub.add_parser("flat", help="print the flat list of this tree, or of --revision")
    flat_parser.add_argument("--revision")
    same_parser = sub.add_parser("same", help="exit 1 unless REV's flat list equals this tree's")
    same_parser.add_argument("revision")
    sub.add_parser("selftest")
    sub.add_parser("checkouts", help="exit 1 on a checkout with fetch-depth: 0 and no filter")
    args = parser.parse_args()
    if args.command == "selftest":
        return selftest()
    if args.command == "checkouts":
        found = checkouts()
        print("\n".join(found) or "ci_workflow checkouts: every full-history checkout skips file contents")
        return 1 if found else 0
    if args.command == "flat":
        print("\n".join(lines(load(ROOT, args.revision))))
        return 0
    before, after = lines(load(ROOT, args.revision)), lines(load(ROOT))
    delta = [line[0] for line in difflib.unified_diff(before, after, lineterm="", n=0) if line[0] in "+-" and line[:3] not in ("+++", "---")]
    print(f"{len(before)} entries at {args.revision}, {len(after)} here, {delta.count('+')} added or changed, {delta.count('-')} removed or changed")
    return 0 if before == after else 1


if __name__ == "__main__":
    sys.exit(main())
