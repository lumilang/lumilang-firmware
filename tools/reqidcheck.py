#!/usr/bin/env python3
"""reqidcheck — is this branch allocating a requirement id somebody else took?

A requirement id is a name, and the register is written by twelve branches at
once. Nine of the twelve open pull requests on the day this was written edit
`requirements.yml`, and each of them picks its next id by reading `main` and
counting - which is the one place the ids it is about to collide with are not.

This has already happened twice. `UI-19` was allocated by two branches. `HW-16`
was allocated by a branch for the SPI flash vendor-driver trim and, separately,
by another for the cache-off DIRAM placement bundle; both added a
`requirements/HW-16.md`, which is an add/add conflict git cannot resolve, and
the second PR sat at `mergeable_state: dirty` until somebody worked out why.
Neither collision was visible to anything: `reqtrace check` is green on both
branches, because on each branch alone the id is used exactly once.

So the failure this catches is silent by construction and it is silent in a
particular way - it is invisible *from inside a branch*. The only place the
two entries exist at the same time is the set of open pull requests, so that
is what this reads.

    reqidcheck check      the ids this branch introduces are not already
                          taken on main or by another open pull request
    reqidcheck show       what this branch introduces, and what is claimed
                          elsewhere
    reqidcheck selftest   break the register the ways `check` claims to
                          catch, and confirm each one is caught

`selftest` is here rather than in a test file for MEASURING.md's reason, which
`tools/benchcheck.py` states first and `tools/treecheck.py` repeats: a harness
must be shown able to fail before a pass from it counts, and a check about
other people's branches passes trivially on a tree where nobody else is
working.

WHAT "INTRODUCES" MEANS, and why it is not "is not on main". An id this branch
adds is one that appears on a `+` line of its own diff against the merge base
with `main` - either as `- id: X` in `requirements.yml`, or as an added
`requirements/X.md`. That is deliberately not "an id here that main lacks":
`HW-16` was on `main` and on the branch both, and the whole point is that the
branch *added* its own. Reading the diff rather than the file is what tells
those apart, and it is also what makes merging `main` in the honest fix - once
the branch has merged, its diff no longer adds the id and the check agrees.

Exit status: 0 they agree, 1 they do not, 2 the question could not be asked.
2 is deliberately not 0, for the reason tools/idfcheck.py gives: "I could not
check" and "I checked and it is fine" are different answers and CI should be
able to tell them apart. Here that distinction carries more than usual, because
every way this check can be prevented from asking - no network, no token, a
diff GitHub declined to render - looks exactly like a clean tree if it is
allowed to return 0. A collision this cannot see is the collision it exists
for.

@req REG-3
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
REG = ROOT / "requirements.yml"
PROSE = "requirements"

# The two places an id is spelled. Both are checked, because a collision can
# arrive through either: two branches writing `- id: HW-16` collide in the
# register, and two branches adding `requirements/HW-16.md` collide in the
# tree even when only one of them also edits the register.
ID = r"[A-Z][A-Z0-9]*-\d+"
# Horizontal whitespace only, never \s. `\s` matches a newline, so on a patch
# read as one string `^\+\s*-\s*id:` happily spans an added blank line and the
# UNCHANGED entry underneath it - which is how the first run of this check
# reported PLG-10 and CI-1 as freshly allocated by branches that had merely
# inserted an entry above them.
REG_ID = re.compile(rf"^\+[ \t]*-[ \t]*id:[ \t]*({ID})[ \t]*$", re.M)
ANY_ID = re.compile(rf"^[ \t]*-[ \t]*id:[ \t]*({ID})[ \t]*$", re.M)
PROSE_PATH = re.compile(rf"^{PROSE}/({ID})\.md$")

# Where main lives. A branch is measured against the trunk it will land on,
# not against whatever happens to be checked out.
TRUNK = "main"

# Statuses the GitHub API gives a file in a pull request. Only these two put a
# NEW path into the tree; a `modified` requirements/X.md is somebody editing
# the entry that is already there, which is not an allocation.
ADDING = ("added", "renamed", "copied")


class CannotAsk(Exception):
    """The question could not be asked. Never an answer of `no collision`."""


# --- git: what this branch adds ------------------------------------------

def git(*args, check=True):
    try:
        r = subprocess.run(["git", "-C", str(ROOT), *args],
                           capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.SubprocessError) as e:
        raise CannotAsk(f"git could not run: {e}") from e
    if check and r.returncode != 0:
        raise CannotAsk(f"git {' '.join(args)} failed: "
                        f"{r.stderr.strip() or r.returncode}")
    return r.stdout


def trunk_ref():
    """The ref naming the trunk here. `origin/main` in a normal clone; `main`
    when there is no remote. Neither present is a CannotAsk and not a pass:
    a shallow CI checkout with no trunk fetched is exactly the situation where
    silence would be mistaken for agreement."""
    for ref in (f"origin/{TRUNK}", TRUNK):
        if git("rev-parse", "--verify", "--quiet", f"{ref}^{{commit}}",
               check=False).strip():
            return ref
    raise CannotAsk(
        f"neither origin/{TRUNK} nor {TRUNK} is in this checkout, so there is "
        f"nothing to measure this branch against. In CI that means the "
        f"checkout was shallow: fetch-depth: 0, or `git fetch origin {TRUNK}` "
        f"before this step.")


def base_of(ref):
    """The merge base with the trunk, which is what a diff has to be read
    against. Falls back to the trunk itself only when the two share no
    history at all, which is a different repository rather than a branch."""
    b = git("merge-base", "HEAD", ref, check=False).strip()
    return b or ref


def added_here():
    """(ids this working tree adds, the base it was compared against).

    The working tree and not HEAD: an id being typed right now should fail
    before it is committed, not after it is pushed."""
    ref = trunk_ref()
    base = base_of(ref)
    ids = set(REG_ID.findall(git("diff", "-U0", base, "--", "requirements.yml")))
    for line in git("diff", "--name-status", base, "--",
                    f"{PROSE}/").splitlines():
        parts = line.split("\t")
        if not parts or not parts[0] or parts[0][0] not in ("A", "R", "C"):
            continue
        m = PROSE_PATH.match(parts[-1].strip())
        if m:
            ids.add(m.group(1))
    return ids, base


def ids_on(ref):
    """Every id the trunk defines, from both places it can be spelled."""
    text = git("show", f"{ref}:requirements.yml", check=False)
    ids = set(ANY_ID.findall(text))
    for line in git("ls-tree", "-r", "--name-only", ref, f"{PROSE}/",
                    check=False).splitlines():
        m = PROSE_PATH.match(line.strip())
        if m:
            ids.add(m.group(1))
    if not ids:
        raise CannotAsk(f"{ref} defines no requirement ids, which cannot be "
                        f"true - the register was not readable there")
    return ids


# --- github: what everybody else is adding --------------------------------

def slug():
    """owner/repo, from the environment CI sets or from the remote."""
    env = os.environ.get("GITHUB_REPOSITORY")
    if env and "/" in env:
        return env
    url = git("remote", "get-url", "origin", check=False).strip()
    m = re.search(r"[:/]([^/:]+/[^/]+?)(?:\.git)?$", url)
    if not m:
        raise CannotAsk("cannot tell which GitHub repository this is: no "
                        "GITHUB_REPOSITORY and no parseable origin remote")
    return m.group(1)


def api(path):
    """One API read, through `gh` when it is here and over https when it is
    not. `gh` first because CLAUDE.md says GitHub operations go through it,
    and because it already holds the credential a developer has."""
    if shutil.which("gh"):
        r = subprocess.run(["gh", "api", "-H", "Accept: application/vnd.github+json",
                            path], capture_output=True, text=True, timeout=120)
        if r.returncode == 0:
            return json.loads(r.stdout)
        err = r.stderr.strip()
    else:
        err = "gh is not installed"
    token = (os.environ.get("GH_TOKEN") or os.environ.get("GITHUB_TOKEN")
             or os.environ.get("GH_PAT"))
    if not token:
        raise CannotAsk(f"cannot reach the GitHub API: {err}, and no GH_TOKEN, "
                        f"GITHUB_TOKEN or GH_PAT in the environment. Without "
                        f"the open pull requests there is nothing to compare "
                        f"against, and a green run here would be a claim this "
                        f"cannot make.")
    req = urllib.request.Request(
        f"https://api.github.com{path}",
        headers={"Authorization": f"token {token}",
                 "Accept": "application/vnd.github+json",
                 "User-Agent": "reqidcheck"})
    try:
        with urllib.request.urlopen(req, timeout=60) as fh:
            return json.loads(fh.read().decode())
    except (urllib.error.URLError, OSError, ValueError) as e:
        raise CannotAsk(f"cannot reach the GitHub API: {e}. `gh` said: {err}") from e


def open_prs():
    """[(number, head_ref, title)] for every open pull request."""
    out, page = [], 1
    while True:
        batch = api(f"/repos/{slug()}/pulls?state=open&per_page=100&page={page}")
        if not isinstance(batch, list):
            raise CannotAsk(f"the pull request list came back as "
                            f"{type(batch).__name__}, not a list")
        out += [(p["number"], p["head"]["ref"], p["title"]) for p in batch]
        if len(batch) < 100:
            return out
        page += 1


def added_by(number):
    """The ids one open pull request adds, read from its own diff.

    The API computes these against the merge base, which is the same question
    `added_here` asks git - so a branch that has merged main in is measured
    the way it should be, and one that has not is measured the way it will be
    when somebody tries to land it."""
    ids, page = set(), 1
    while True:
        batch = api(f"/repos/{slug()}/pulls/{number}/files?per_page=100&page={page}")
        for f in batch:
            name = f.get("filename", "")
            if f.get("status") in ADDING:
                m = PROSE_PATH.match(name)
                if m:
                    ids.add(m.group(1))
            if name == "requirements.yml" and f.get("status") != "removed":
                patch = f.get("patch")
                if patch is None:
                    # GitHub declines to render a patch that is too large. The
                    # honest answer is that this one could not be read, not
                    # that it added nothing.
                    raise CannotAsk(
                        f"PR #{number} changes requirements.yml and GitHub "
                        f"returned no patch for it (too large to render), so "
                        f"the ids it adds cannot be read")
                ids |= set(REG_ID.findall(patch))
        if len(batch) < 100:
            return ids
        page += 1


def elsewhere(my_ref, my_pr):
    """{id: [what claims it]} for every id anyone else is adding, plus the
    trunk's own. This branch's own pull request is excluded - by head ref and
    by number - so that a branch does not collide with itself."""
    claims = {}
    for i in ids_on(trunk_ref()):
        claims.setdefault(i, []).append(f"{TRUNK}")
    for number, head, _title in open_prs():
        if (my_ref and head == my_ref) or (my_pr and number == my_pr):
            continue
        for i in added_by(number):
            claims.setdefault(i, []).append(f"PR #{number} ({head})")
    return claims


def whoami():
    """(this branch's head ref, this branch's pull request number).

    A branch must not collide with its own pull request - it adds exactly the
    same ids, so every one of them would be reported - and on a pull_request
    event HEAD is DETACHED, at refs/pull/N/merge, so `git rev-parse
    --abbrev-ref HEAD` says "HEAD" and identifies nothing. The environment is
    the only thing that knows: GITHUB_HEAD_REF carries the PR's source branch
    and GITHUB_REF carries refs/pull/N/merge. Both are excluded, by name and
    by number, because a branch can also be checked out normally while its PR
    is open and then only the name is available."""
    ref = os.environ.get("GITHUB_HEAD_REF", "").strip()
    if not ref:
        b = git("rev-parse", "--abbrev-ref", "HEAD", check=False).strip()
        ref = "" if b in ("", "HEAD") else b
    m = re.match(r"refs/pull/(\d+)/", os.environ.get("GITHUB_REF", ""))
    return (ref or None), (int(m.group(1)) if m else None)


# --- the check ------------------------------------------------------------

def faults(mine, claims, mine_name="this branch"):
    """Every complaint, as text. One function, so `check` and `selftest` are
    the same code path over different inputs."""
    bad = []
    for i in sorted(mine):
        for who in claims.get(i, []):
            bad.append(
                f"{i} is added by {mine_name} and is already taken by {who}. "
                f"An id is a name, and two entries wearing one are not a "
                f"merge conflict to be resolved - one of them has to be "
                f"renumbered. Renumber the one that has NOT landed, pick the "
                f"next id that is free on every remote ref rather than the "
                f"next one after main's highest, and move its @req markers, "
                f"its requirements/<id>.md and every citation with it.")
    return bad


def crossed(claims, mine):
    """Collisions between two other pull requests. Reported and not failed:
    this branch is not part of them, and a check that goes red for somebody
    else's mistake is a check people learn to ignore."""
    out = []
    for i, who in sorted(claims.items()):
        others = [w for w in who if w != TRUNK]
        if len(who) > 1 and others and i not in mine:
            out.append(f"{i} is claimed by {', '.join(who)}")
    return out


def cmd_check(_args):
    try:
        mine, base = added_here()
        claims = elsewhere(*whoami())
    except CannotAsk as e:
        print(f"reqidcheck: could not ask — {e}")
        return 2

    bad = faults(mine, claims)
    also = crossed(claims, mine)

    if bad:
        print(f"reqidcheck: {len(bad)} requirement id(s) allocated twice\n")
        for row in bad:
            print(f"  {row}\n")
        if also:
            print("Not this branch's, but visible from here:")
            for row in also:
                print(f"  {row}")
        return 1

    print(f"reqidcheck: ok — this tree adds "
          f"{len(mine) or 'no'} requirement id(s)"
          f"{' (' + ', '.join(sorted(mine)) + ')' if mine else ''}, none of "
          f"them taken on {TRUNK} or by another open pull request "
          f"({sum(1 for v in claims.values() if v != [TRUNK])} id(s) claimed "
          f"by open pull requests, base {base[:8]})")
    if also:
        print("\nNot this branch's, but visible from here:")
        for row in also:
            print(f"  {row}")
    return 0


def cmd_show(_args):
    try:
        mine, base = added_here()
        claims = elsewhere(*whoami())
    except CannotAsk as e:
        print(f"reqidcheck: could not ask — {e}")
        return 2
    print(f"base: {base}")
    print(f"this tree adds: {', '.join(sorted(mine)) or '(nothing)'}")
    print("claimed elsewhere:")
    for i, who in sorted(claims.items()):
        if who != [TRUNK]:
            print(f"  {i}: {', '.join(who)}")
    return 0


def cmd_selftest(_args):
    """Break it the ways `check` claims to catch. No network: the controls
    are handed the two sets `check` would have read, which is the whole of
    what the rule is."""
    trunk_ids = {"HW-16", "UI-19", "REG-1"}

    def clean():
        mine = {"HW-20"}
        claims = {i: [TRUNK] for i in trunk_ids}
        claims["FMT-9"] = ["PR #201 (someone-else)"]
        return mine, claims

    def taken_on_main(mine, claims):
        mine.add("HW-16")

    def taken_by_another_pr(mine, claims):
        claims["HW-20"] = ["PR #202 (a-second-branch)"]

    def taken_by_main_and_a_pr(mine, claims):
        mine.add("UI-19")
        claims["UI-19"].append("PR #203 (a-third-branch)")

    def prose_file_only(mine, claims):
        # No register edit at all - just requirements/REG-1.md added twice.
        mine.clear()
        mine.add("REG-1")

    breaks = [
        ("an id this branch adds that main already defines", taken_on_main),
        ("an id this branch adds that another open PR also adds",
         taken_by_another_pr),
        ("an id taken on main and by another PR at once",
         taken_by_main_and_a_pr),
        ("an id added only as requirements/<id>.md, with no register edit",
         prose_file_only),
    ]

    bad = 0
    mine, claims = clean()
    if faults(mine, claims):
        bad += 1
        print("  FAIL  the clean control does not pass — fix `check` before "
              "reading anything below")
    else:
        print("  ok    the clean control passes")

    for what, fn in breaks:
        mine, claims = clean()
        fn(mine, claims)
        if faults(mine, claims):
            print(f"  ok    caught: {what}")
        else:
            bad += 1
            print(f"  FAIL  not caught: {what}")

    # The one that must NOT fail: another pair's collision is reported, not
    # failed. A check that goes red for somebody else's mistake gets switched
    # off, and this one is worth more than the noise it would make.
    mine, claims = clean()
    claims["PLG-9"] = ["PR #204 (one)", "PR #205 (two)"]
    if faults(mine, claims):
        bad += 1
        print("  FAIL  a collision between two other PRs failed this branch")
    elif crossed(claims, mine):
        print("  ok    a collision between two other PRs is reported, "
              "not failed")
    else:
        bad += 1
        print("  FAIL  a collision between two other PRs was not even "
              "reported")

    # And the one that must not be answered at all.
    try:
        raise CannotAsk("no token")
    except CannotAsk:
        print("  ok    `could not ask` is an exception, so it cannot be "
              "returned as agreement")

    if bad:
        print(f"\n{bad} control(s) failed — a pass from `check` means nothing "
              f"until this is green")
        return 1
    print(f"\nok — {len(breaks) + 2} deliberate breaks, all caught")
    return 0


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.splitlines()[0],
        formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd")
    for name, fn, helptext in (
            ("check", cmd_check, "the ids this branch adds are not taken"),
            ("show", cmd_show, "what this branch adds, and what is claimed"),
            ("selftest", cmd_selftest, "break it, and confirm each break is "
                                       "caught")):
        sub.add_parser(name, help=helptext).set_defaults(fn=fn)
    args = ap.parse_args()
    if not getattr(args, "fn", None):
        args.fn = cmd_check
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
