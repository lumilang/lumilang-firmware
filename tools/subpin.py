#!/usr/bin/env python3
"""subpin.py - a submodule pointer a change moves names a commit its repository keeps on its default branch. @req CI-9

    python3 tools/subpin.py check       the pointers this pull request or push moves (GITHUB_EVENT_PATH), else vs origin/main
    python3 tools/subpin.py selftest

A submodule's own suites run in its own repository; here a bump has to be checked out at the pin (so the
consumer smoke runs against it) and on the default branch of the repo that owns it (so it is not a commit
only one clone has). With GH_PAT in the environment git authenticates with it, as the submodules action does.
"""
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import optional_submodules

NULL = "0" * 40


def git(*args, cwd=None, check=True):
    cred = ["-c", "credential.helper=!f() { echo username=x-access-token; echo \"password=$GH_PAT\"; }; f"] \
        if os.environ.get("GH_PAT") else []
    r = subprocess.run(["git", *cred, *args], cwd=cwd, capture_output=True, text=True)
    if check and r.returncode:
        raise RuntimeError("git %s: %s" % (" ".join(args), r.stderr.strip()))
    return r


def base_sha(head):
    path = os.environ.get("GITHUB_EVENT_PATH", "")
    event = json.loads(Path(path).read_text()) if path and Path(path).is_file() else {}
    before = event.get("pull_request", {}).get("base", {}).get("sha") or event.get("before") or ""
    return before if before and before != NULL else git("merge-base", "origin/main", head).stdout.strip()


def moved_pins(base, head):
    """{path: pinned sha} for each gitlink the diff adds or changes."""
    out = git("diff", "--raw", "--no-abbrev", "--no-renames", "%s...%s" % (base, head)).stdout
    return {m.group(2): m.group(1) for m in re.finditer(r"^:\d+ 160000 \w+ (\w+) [AM]\t(.*)$", out, re.M)}


def problem(path, sha):
    """Why the pointer is not usable, else ''."""
    if git("rev-parse", "HEAD", cwd=path, check=False).stdout.strip() != sha:
        return "%s is not checked out at its pin %s" % (path, sha[:10])
    ref = re.search(r"ref: (\S+)\s+HEAD", git("ls-remote", "--symref", "origin", "HEAD", cwd=path).stdout)
    if not ref:
        return "%s: origin names no default branch" % path
    if git("rev-parse", "--is-shallow-repository", cwd=path).stdout.strip() == "true":
        git("fetch", "-q", "--unshallow", "origin", cwd=path, check=False)
    git("fetch", "-q", "origin", ref.group(1), cwd=path)
    if git("merge-base", "--is-ancestor", sha, "FETCH_HEAD", cwd=path, check=False).returncode:
        return "%s: %s is not on %s of its repository" % (path, sha[:10], ref.group(1).removeprefix("refs/heads/"))
    return ""


def check():
    head = git("rev-parse", "HEAD").stdout.strip()
    pins = moved_pins(base_sha(head), head)
    # An `update = none` module is not checked out here and the runner's token need not read it: prgate.py's submodules verdict asks its origin. @req PLAB-40
    optional = optional_submodules.optional_modules()
    pins = {path: sha for path, sha in pins.items() if path not in optional}
    bad = [message for message in (problem(path, sha) for path, sha in pins.items()) if message]
    print("\n".join("FAIL " + b for b in bad) or "subpin: %d pointer(s) moved, each on its default branch" % len(pins))
    return 1 if bad else 0


def _sub_repo(tmp):
    """(super repo, {A, B, X: sha}, run): the submodule's main holds A then B; X is on another branch only."""
    def run(*a, cwd):
        git("-c", "user.email=t@t", "-c", "user.name=t", "-c", "protocol.file.allow=always", *a, cwd=cwd)

    def commit(d, name):
        (d / name).write_text(name)
        run("add", ".", cwd=d)
        run("commit", "-q", "-m", name, cwd=d)
        return git("rev-parse", "HEAD", cwd=d).stdout.strip()
    origin, sup = tmp / "origin", tmp / "super"
    for d in (origin, sup):
        d.mkdir()
        run("init", "-q", "-b", "main", cwd=d)
    pins = {"A": commit(origin, "A"), "B": commit(origin, "B")}
    run("checkout", "-q", "-b", "side", cwd=origin)
    pins["X"] = commit(origin, "X")
    run("checkout", "-q", "main", cwd=origin)
    run("submodule", "add", "-q", str(origin), "sub", cwd=sup)
    run("-C", "sub", "checkout", "-q", pins["A"], cwd=sup)
    run("add", "sub", cwd=sup)
    run("commit", "-q", "-m", "base", cwd=sup)
    return sup, pins, run


def _bump(sup, run, sha):
    run("-C", "sub", "fetch", "-q", "origin", cwd=sup)
    run("-C", "sub", "fetch", "-q", "origin", "side", cwd=sup)
    run("-C", "sub", "checkout", "-q", sha, cwd=sup)
    run("add", "sub", cwd=sup)
    run("commit", "-q", "-m", "bump", cwd=sup)
    return git("rev-parse", "HEAD", cwd=sup).stdout.strip()


def selftest():
    bad = []
    with tempfile.TemporaryDirectory() as t:
        sup, pins, run = _sub_repo(Path(t))
        base = git("rev-parse", "HEAD", cwd=sup).stdout.strip()
        os.chdir(sup)
        for name, fragment in (("B", ""), ("X", "is not on main")):
            moved = moved_pins(base, _bump(sup, run, pins[name]))
            got = problem("sub", pins[name])
            ok = moved == {"sub": pins[name]} and (fragment in got if fragment else not got)
            print(("ok   " if ok else "FAIL ") + "a pin on %s: %s" % (name, got or "accepted"))
            bad += [] if ok else [name]
        run("-C", "sub", "checkout", "-q", pins["A"], cwd=sup)
        got = problem("sub", pins["B"])
        print(("ok   " if "not checked out" in got else "FAIL ") + "a submodule left at another commit: " + got)
        bad += [] if "not checked out" in got else ["unchecked"]
        run("config", "-f", ".gitmodules", "submodule.sub.update", "none", cwd=sup)
        event = Path(t) / "event.json"
        event.write_text(json.dumps({"pull_request": {"base": {"sha": base}}}))
        os.environ["GITHUB_EVENT_PATH"] = str(event)
        ok = check() == 0
        print(("ok   " if ok else "FAIL ") + "an optional module's off-branch pin is left to prgate, not failed here")
        bad += [] if ok else ["optional"]
    return 1 if bad else 0


if __name__ == "__main__":
    cmd = sys.argv[1:2]
    if cmd == ["check"]:
        sys.exit(check())
    if cmd == ["selftest"]:
        sys.exit(selftest())
    print(__doc__)
    sys.exit(0 if cmd in (["--help"], ["-h"]) else 2)
