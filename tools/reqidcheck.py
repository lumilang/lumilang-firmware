#!/usr/bin/env python3
"""Runs lumilang-interfaces' tools/reqidcheck.py: the register tools every LumiLang repository shares, pinned as a submodule."""
import json
import os
import re
import subprocess
import sys
import urllib.request
from pathlib import Path

QUEUE = re.compile(r"refs/heads/gh-readonly-queue/.+/pr-(\d+)-([0-9a-f]{40})")


def head_ref_of(number):
    """The branch of pull request `number` of the repository this run is in."""
    token = os.environ.get("GH_TOKEN") or os.environ.get("GITHUB_TOKEN") or os.environ.get("LUMILANG_READ_TOKEN")
    request = urllib.request.Request(f"https://api.github.com/repos/{os.environ['GITHUB_REPOSITORY']}/pulls/{number}",
                                     headers={"Authorization": f"Bearer {token}", "Accept": "application/vnd.github+json"})
    with urllib.request.urlopen(request, timeout=30) as response:
        return json.load(response)["head"]["ref"]


def update_ref(name, sha):
    subprocess.run(["git", "-C", str(Path(__file__).resolve().parent.parent), "update-ref", name, sha], check=True)


def queue_env(env, head_ref=head_ref_of, ref=update_ref):
    """A merge queue's run has no head or base branch: its own pull request would read as another's, and the entries queued
    ahead of it as ids it allocates. Both come from the queue branch's name, pr-<number>-<the commit it was built on>. @req REG-3"""
    queued = QUEUE.fullmatch(env.get("GITHUB_REF", ""))
    if not queued or env.get("GITHUB_HEAD_REF"):
        return
    ref("refs/remotes/origin/queue-base", queued[2])
    env["GITHUB_HEAD_REF"], env["GITHUB_BASE_REF"] = head_ref(int(queued[1])), "queue-base"


def queue_selftest():
    sha, moved = "0123456789abcdef0123456789abcdef01234567", []

    def ran(**env):
        queue_env(env, head_ref={81: "its-branch"}.__getitem__, ref=lambda *at: moved.append(at))
        return env.get("GITHUB_HEAD_REF"), env.get("GITHUB_BASE_REF")

    cases = [("a queue run takes its pull request's branch and the commit it was built on",
              ran(GITHUB_REF=f"refs/heads/gh-readonly-queue/main/pr-81-{sha}") == ("its-branch", "queue-base")
              and moved == [("refs/remotes/origin/queue-base", sha)]),
             ("any other run is left as it is", ran(GITHUB_REF="refs/heads/main") == (None, None) and len(moved) == 1)]
    for name, held in cases:
        print(f"{'ok  ' if held else 'FAIL'} {name}")
    return all(held for _, held in cases)


_SHARED = Path(__file__).resolve().parent.parent / "lumilang-interfaces" / "tools" / "reqidcheck.py"
if not _SHARED.is_file():
    sys.exit(f"{_SHARED} is missing: git submodule update --init lumilang-interfaces")
sys.path.insert(1, str(_SHARED.parent))
if os.environ.get("CI_HEAD_REF"):   # a gate's lane is detached: without its branch, its own pull request reads as another's (REG-3)
    os.environ.setdefault("GITHUB_HEAD_REF", os.environ["CI_HEAD_REF"])
if sys.argv[1:2] == ["selftest"] and not queue_selftest():
    sys.exit(1)
if sys.argv[1:2] == ["check"]:
    try:
        queue_env(os.environ)
    except (OSError, KeyError, ValueError, subprocess.CalledProcessError) as error:
        print(f"reqidcheck: cannot tell which pull request this queue run is for: {error}")
        sys.exit(2)
__file__ = str(_SHARED)
exec(compile(_SHARED.read_text(), __file__, "exec"))
