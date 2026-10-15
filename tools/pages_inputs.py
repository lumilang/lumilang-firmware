#!/usr/bin/env python3
"""pages_inputs - what a push to main did not build, from the run that last published the page. @req CI-9

    python3 tools/pages_inputs.py find SHA        run_id=<the run on main at SHA that uploaded pages-inputs>
    python3 tools/pages_inputs.py fill PREV CUR PREFIX...   move each artifact named PREFIX* that PREV holds and CUR
                                                   lacks into CUR: the artifacts of the jobs this run skipped
    python3 tools/pages_inputs.py selftest

A push is classified against the sha the page last published from (ci_changes.py `published=`), so a
job it skipped reads nothing that changed since that publish, and that publish's artifacts are this
push's. `find` prints nothing when SHA is empty or no run there kept them; `fill` then leaves CUR short
and the pages job's own checks refuse to publish. The virtual panel goes with the panel image it names.
Reads GH_TOKEN and GITHUB_REPOSITORY.
"""
import shutil
import sys
import tempfile
from pathlib import Path

from reqidcheck import CannotAsk, api, slug

NAME = "pages-inputs"
# Published together or not at all: the virtual panel's bundle names the panel image's version.
FOLLOWS = {"virtual-panel": "panel-esp32s3"}


def find(sha, get=api):
    """The newest build.yml run at `sha` that uploaded pages-inputs, or None."""
    if not sha:
        return None
    runs = get(f"/repos/{slug()}/actions/workflows/build.yml/runs?head_sha={sha}&branch=main&per_page=20")["workflow_runs"]
    for run in sorted(runs, key=lambda listed: listed["created_at"], reverse=True):
        kept = get(f"/repos/{slug()}/actions/runs/{run['id']}/artifacts?name={NAME}")["artifacts"]
        if any(not artifact.get("expired") for artifact in kept):
            return run["id"]
    return None


def fill(previous, current, prefixes):
    """[(name, why)] of the artifacts named by `prefixes` moved from `previous` into `current`; an artifact of
    a job that ran, or one no job makes any more, is never taken."""
    previous, current = Path(previous), Path(current)
    current.mkdir(parents=True, exist_ok=True)
    have = {path.name for path in current.iterdir()}
    take = {path.name for path in previous.iterdir() if path.is_dir() and path.name.startswith(tuple(prefixes))} - have \
        if previous.is_dir() and prefixes else set()
    take |= {name for name, leader in FOLLOWS.items() if leader in take and (previous / name).is_dir()}
    moved = []
    for name in sorted(take):
        shutil.rmtree(current / name, ignore_errors=True)
        shutil.move(str(previous / name), str(current / name))
        moved.append((name, "this run did not build it" if name not in have else f"it goes with {FOLLOWS[name]}"))
    return moved


def selftest():
    bad = []

    def check(label, ok):
        print(("ok   " if ok else "FAIL ") + label)
        bad.extend([] if ok else [label])
    with tempfile.TemporaryDirectory() as scratch:
        published, current = Path(scratch, "prev"), Path(scratch, "cur")
        for side, names in ((published, ("panel-esp32s3", "virtual-panel", "websim", "probe-esp32")), (current, ("websim", "virtual-panel"))):
            for name in names:
                (side / name).mkdir(parents=True)
                (side / name / "from").write_text(side.name)
        moved = dict(fill(published, current, ["panel-", "probe-", "virtual-panel"]))
        check("what this run did not build comes from the published run", (current / "probe-esp32" / "from").read_text() == "prev")
        check("what this run built stays its own", (current / "websim" / "from").read_text() == "cur")
        check("the virtual panel follows the panel image it names", (current / "virtual-panel" / "from").read_text() == "prev"
              and "virtual-panel" in moved)
        check("nothing to reuse moves nothing", fill(Path(scratch, "none"), current, ["panel-"]) == [])
        (published / "lumilangdocs").mkdir()
        check("an artifact of a job that ran is not taken", fill(published, current, ["panel-"]) == [] and not (current / "lumilangdocs").exists())
    runs = {"workflow_runs": [{"id": 1, "created_at": "2026-10-14T10:00:00Z"}, {"id": 2, "created_at": "2026-10-14T11:00:00Z"}]}
    arts = {1: [{"expired": False}], 2: [{"expired": True}]}
    get = lambda path: runs if "/runs?" in path else {"artifacts": arts[int(path.split("/runs/")[1].split("/")[0])]}  # noqa: E731
    check("the newest run that still keeps the inputs is found", find("a" * 40, get) == 1)
    check("no published sha finds nothing", find("", get) is None)
    print("pages_inputs selftest: " + ("ok" if not bad else f"{len(bad)} failed"))
    return 1 if bad else 0


def main(argv):
    if argv[:1] == ["selftest"]:
        return selftest()
    if argv[:1] == ["find"] and len(argv) == 2:
        try:
            run_id = find(argv[1])
        except CannotAsk as error:
            print(f"pages_inputs: GitHub not read, nothing reused: {error}", file=sys.stderr)
            return 0
        print(f"run_id={run_id}" if run_id else "run_id=")
        return 0
    if argv[:1] == ["fill"] and len(argv) >= 3:
        for name, why in fill(argv[1], argv[2], argv[3:]):
            print(f"reused {name} from the published run: {why}")
        return 0
    print(__doc__)
    return 0 if argv[:1] in (["--help"], ["-h"]) else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
