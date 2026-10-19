#!/usr/bin/env python3
"""pinstale - warns when a submodule pin is more than MAX_BEHIND merged pull requests behind its origin's main. @req CI-38

    python3 tools/pinstale.py check [PATH...] [--max N]    every submodule in .gitmodules, or the named ones
    python3 tools/pinstale.py selftest

A stale pin is a warning (exit 0), never a failure: it names the path, the pin and the count, and no bot bumps it.
A fetch that fails, or a pin the checkout lacks, exits 2 (CI-14). Submodules pinned only for reachability are stale by design (PLAB-29): name the
ones to check. The count is the distinct pull requests named by the commits main holds that the pin lacks (a squash
subject ending (#N), or a merge commit), read with a shallow fetch of the pin, then of main since its date;
it needs GH_PAT or GH_TOKEN for a private repository, and is slower than the pre-push gate's second, so CI runs it and the hook does not.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import optional_submodules

MAX_BEHIND = 10
REMOTE = "https://github.com/{}.git"
PULL_REQUEST = re.compile(r"\(#(\d+)\)\s*$|^Merge pull request #(\d+)")


class CannotAsk(Exception):
    """GitHub did not answer, or the pin cannot be dated: no count, so no verdict."""


def submodules(root, paths):
    """[(path, pin sha, owner/repo)] for each named submodule, or every one .gitmodules names."""
    config = subprocess.run(["git", "config", "-f", ".gitmodules", "--get-regexp", r"^submodule\..*\.(path|url)$"],
                            cwd=root, capture_output=True, text=True)
    if config.returncode != 0:
        raise CannotAsk(f".gitmodules names no submodule: {config.stderr.strip()}")
    fields = {}
    for line in config.stdout.splitlines():
        key, _, value = line.partition(" ")
        name, _, field = key[len("submodule."):].rpartition(".")
        fields.setdefault(name, {})[field] = value
    found = []
    optional = optional_submodules.optional_modules(root)
    for entry in fields.values():
        if paths and entry["path"] not in paths or not paths and entry["path"] in optional:
            continue
        listing = subprocess.run(["git", "ls-tree", "HEAD", entry["path"]], cwd=root, capture_output=True, text=True)
        tree = listing.stdout.split() if listing.returncode == 0 else []
        repository = re.search(r"github\.com[/:]([^/]+/[^/]+?)(?:\.git)?/?$", entry["url"])
        if len(tree) < 3 or tree[0] != "160000" or not repository:
            raise CannotAsk(f"{entry['path']}: HEAD holds no pin, or {entry['url']} is not a GitHub repository")
        found.append((entry["path"], tree[2], repository.group(1)))
    missing = set(paths) - {path for path, _, _ in found}
    if missing:
        raise CannotAsk(f"not a submodule in .gitmodules: {', '.join(sorted(missing))}")
    return found


def merged_requests(subjects):
    """The distinct pull request numbers the commit subjects name."""
    numbers = set()
    for subject in subjects:
        match = PULL_REQUEST.search(subject)
        if match:
            numbers.add(match.group(1) or match.group(2))
    return numbers


def ask_subjects(pin, repository):
    """The subjects of the commits on the repository's main that the pin lacks: the pin is fetched alone for its date,
    then main since that date."""
    helper = '!f() { echo username=x-access-token; echo "password=$GH_PAT"; }; f'   # the token stays out of argv and the log
    environment = {**os.environ, "GH_PAT": os.environ.get("GH_PAT") or os.environ.get("GH_TOKEN", "")}
    remote = REMOTE.format(repository)
    with tempfile.TemporaryDirectory() as scratch:
        def git(*argv):
            answer = subprocess.run(["git", "-C", scratch, "-c", f"credential.helper={helper}", *argv], capture_output=True, text=True, env=environment)
            if answer.returncode != 0:
                raise CannotAsk(f"{repository}: git {argv[0]} {pin[:9]}: {answer.stderr.strip()[:200]}")
            return answer.stdout
        git("init", "-q")
        git("fetch", "-q", "--depth", "1", remote, pin)
        since = int(git("show", "-s", "--format=%ct", pin)) - 1   # the pin itself must be in the shallow history
        git("fetch", "-q", f"--shallow-since=@{since}", remote, "main")
        return git("log", "--format=%s", f"{pin}..FETCH_HEAD").splitlines()


def behind(pins, ask=ask_subjects):
    """[(path, pin, repository, count)]: the merged pull requests main holds that each pin lacks. A pin that
    the fetch cannot reach from its date would be wrongly counted, so it is refused instead."""
    return [(path, pin, repository, len(merged_requests(ask(pin, repository)))) for path, pin, repository in pins]


def check(root, paths, maximum):
    try:
        rows = behind(submodules(root, paths))
    except (CannotAsk, ValueError) as error:
        print(f"pinstale: cannot ask: {error}", file=sys.stderr)
        return 2
    stale = [row for row in rows if row[3] > maximum]
    for path, pin, repository, count in rows:
        print(f"pinstale: {path} {pin[:9]} is {count}{'+' if count >= 100 else ''} merged pull request(s) behind {repository} main")
    for path, pin, repository, count in stale:
        print(f"::warning::{path} pins {pin[:9]}, {count}{'+' if count >= 100 else ''} merged pull requests behind {repository} main, "
              f"more than {maximum}")
    print(f"pinstale: {len(stale)} stale pin(s)")
    return 0


def selftest_counts():
    squashed = [f"Subject {number} (#{number})" for number in range(1, 12)]
    answers = {"eleven": squashed, "ten": squashed[:10], "twice": squashed[:5] + squashed[:5] + ["x"],
               "merges": [f"Merge pull request #{number} from a/b" for number in range(1, 12)], "plain": ["direct push"] * 20}
    pins = [(name, "a" * 40, name) for name in answers]
    got = {path: count for path, _, _, count in behind(pins, lambda pin, repository: answers[repository])}
    want = {"eleven": 11, "ten": 10, "twice": 5, "merges": 11, "plain": 0}
    return [] if got == want else [f"counted {got}, wanted {want}"]


def git_in(where, *argv):
    return subprocess.run(["git", "-C", str(where), "-c", "user.name=t", "-c", "user.email=t@t", *argv],
                          capture_output=True, text=True, check=True).stdout.strip()


def selftest_submodules(tree, pin):
    """.gitmodules and the tree's gitlinks are read; a path it lacks is refused."""
    git_in(tree, "init", "-q")
    Path(tree, ".gitmodules").write_text('[submodule "a"]\n\tpath = a\n\turl = https://github.com/o/a.git\n'
                                          '[submodule "b"]\n\tpath = b\n\turl = git@github.com:o/b.git\n'
                                          '[submodule "c"]\n\tpath = c\n\turl = https://github.com/o/c.git\n\tupdate = none\n')
    for path, sha in (("a", pin), ("b", "2" * 40), ("c", "3" * 40)):
        git_in(tree, "update-index", "--add", "--cacheinfo", f"160000,{sha},{path}")
    git_in(tree, "commit", "-q", "-m", "pins")
    failures = [] if submodules(tree, []) == [("a", pin, "o/a"), ("b", "2" * 40, "o/b")] else ["pins read from the tree and .gitmodules, an opt-in one left out"]
    if submodules(tree, ["c"]) != [("c", "3" * 40, "o/c")]:
        failures.append("an opt-in submodule named on the command line was not checked")
    try:
        submodules(tree, ["nope"])
        failures.append("a path .gitmodules lacks was not refused")
    except CannotAsk:
        pass
    return failures


def selftest_fetch(origin, pin, stranger):
    """A shallow fetch since the pin counts what main holds; a pin main's history lacks is refused, not counted."""
    global REMOTE
    REMOTE = "{}"
    failures = []
    try:
        counted = len(merged_requests(ask_subjects(pin, str(origin))))
        if counted != 11:
            failures.append(f"a shallow fetch since the pin counted {counted} pull requests, wanted 11")
        try:
            ask_subjects(stranger, str(origin))
            failures.append("a pin origin's main lacks was counted")
        except CannotAsk:
            pass
    finally:
        REMOTE = "https://github.com/{}.git"
    return failures


def selftest():
    failures = selftest_counts()
    with tempfile.TemporaryDirectory() as directory:
        origin, tree = Path(directory, "origin"), Path(directory, "tree")
        origin.mkdir()
        tree.mkdir()
        git_in(origin, "init", "-q", "-b", "main")
        for number in range(1, 15):
            git_in(origin, "commit", "-q", "--allow-empty", "-m", "direct push" if number == 3 else f"Change {number} (#{number})")
            if number == 2:
                pin = git_in(origin, "rev-parse", "HEAD")
        failures += selftest_submodules(tree, pin)
        git_in(tree, "commit", "-q", "--allow-empty", "-m", "only here")
        failures += selftest_fetch(origin, pin, git_in(tree, "rev-parse", "HEAD"))
    for failure in failures:
        print(f"FAIL  {failure}")
    print("pinstale selftest:", "FAIL" if failures else "ok")
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("command", choices=["check", "selftest"])
    parser.add_argument("paths", nargs="*", help="submodule paths (default: every one)")
    parser.add_argument("--max", type=int, default=MAX_BEHIND, help=f"merged pull requests behind that warn (default {MAX_BEHIND})")
    arguments = parser.parse_args()
    if arguments.command == "selftest":
        return selftest()
    return check(Path(__file__).resolve().parents[1], arguments.paths, arguments.max)


if __name__ == "__main__":
    sys.exit(main())
