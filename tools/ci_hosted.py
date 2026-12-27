#!/usr/bin/env python3
"""ci_hosted: every workflow job runs on a GitHub-hosted runner; the repository is public (CI-28).

    python3 ci_hosted.py check [ROOT]   exit 1, naming each `runs-on:` with a self-hosted label or `-latest`, or an image its gate does not choose
    python3 ci_hosted.py selftest       a self-hosted label and a moving image fire; a fixed hosted one does not

`-latest` moves the compiler and the C library under every host test, so the image is named by its release, the one labs run.

A job may pick its image by whether it does real work: `container: ${{ (CONDITION) && '<image>' || '' }}`, or the same as `image:` under it.
Its gate step then holds `run=${{ CONDITION }}`, the same text, so a leg that builds never runs without its tools (CI-15).
"""

from pathlib import Path
import re
import sys


def offences(text: str) -> list[int]:
    lines = text.splitlines()
    bad = []
    for i, line in enumerate(lines):
        if not re.match(r"\s*runs-on:", line):
            continue
        value = line
        for nxt in lines[i + 1 :]:
            if not re.match(r"\s+- ", nxt):
                break
            value += nxt
        if "self-hosted" in value or "-latest" in value:
            bad.append(i + 1)
    return bad


ROUTE = re.compile(r"\s*(?:container|image): \$\{\{ \((?P<condition>.*)\) && '")


def wrong_pool(text: str) -> list[int]:
    """Lines of a `runs-on:` that picks its pool by a condition the job's gate step does not set `run` from."""
    lines = text.splitlines()
    bad = []
    for index, line in enumerate(lines):
        route = ROUTE.match(line)
        if not route:
            continue
        job = []
        for following in lines[index + 1 :]:
            if re.match(r"  \S", following):
                break
            job.append(following.strip())
        if "run=${{ " + route["condition"] + " }}" not in job:
            bad.append(index + 1)
    return bad


def check(root: Path) -> int:
    files = sorted((root / ".github/workflows").glob("*.y*ml"))
    if not files:
        print("ci_hosted: no workflows found", file=sys.stderr)
        return 1
    found = [f"{f}:{n}: runs-on names a self-hosted runner or an image that moves (CI-28)" for f in files for n in offences(f.read_text())]
    found += [f"{workflow}:{line_number}: container picks its image by a condition the job's gate step does not set `run` from (CI-15)"
              for workflow in files for line_number in wrong_pool(workflow.read_text())]
    print("\n".join(found))
    return 1 if found else 0


def selftest() -> int:
    jobs = "jobs:\n  a:\n    {}\n    steps: []\n"
    cases = [
        ("runs-on: ubuntu-24.04", 0),
        ("runs-on: ubuntu-latest", 1),
        ("runs-on:\n      - ubuntu-24.04", 0),
        ("runs-on: [self-hosted, ha]", 1),
        ("runs-on:\n      - self-hosted\n      - ha", 1),
        ("runs-on: ${{ x && fromJSON('[\"self-hosted\"]') }}", 1),
    ]
    bad = [c for c, want in cases if len(offences(jobs.format(c))) != want]
    routed = "container: ${{{{ (a != 'false' && (b || c)) && 'idf' || '' }}}}\n    steps:\n      - run: |\n          run=${{{{ {} }}}}\n  next:\n    run=${{{{ a != 'false' }}}}"
    for condition, want in [("a != 'false' && (b || c)", 0), ("a != 'false'", 1), ("a != 'false' && (b || d)", 1)]:
        for shape in (routed, "container:\n      " + routed.replace("container:", "image:", 1)):
            if len(wrong_pool("jobs:\n  a:\n    " + shape.format(condition))) != want:
                bad.append(condition)
    print("\n".join(f"ci_hosted selftest: wrong on {c!r}" for c in bad) or "ci_hosted selftest: ok")
    return 1 if bad else 0


def main(argv: list[str]) -> int:
    if argv[1:2] == ["selftest"]:
        return selftest()
    if argv[1:2] == ["check"]:
        return check(Path(argv[2]) if len(argv) > 2 else Path())
    print(__doc__)
    return 0 if argv[1:2] in (["--help"], ["-h"]) else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
