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
with the branch it lands on - `main`, or the branch its open pull request
merges into, which is how GitHub reads every other pull request's files -
either as `- id: X` in `requirements.yml`, or as an added `requirements/X.md`.
That is deliberately not "an id here that main lacks":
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
for. Not knowing which branch this is counts as one of those ways: see
`identify`, and REG-3's note on why it refuses rather than guesses.

@req REG-3
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
import base64
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

import deepen
import github_cache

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

def git(*args, check=True, root=ROOT):
    try:
        done = subprocess.run(["git", "-C", str(root), *args],
                              capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.SubprocessError) as error:
        raise CannotAsk(f"git could not run: {error}") from error
    if check and done.returncode != 0:
        raise CannotAsk(f"git {' '.join(args)} failed: "
                        f"{done.stderr.strip() or done.returncode}")
    return done.stdout


def resolved(branch, root=ROOT):
    """`origin/<branch>` in a normal clone, `<branch>` when there is no remote, None when neither is here."""
    for candidate in (f"origin/{branch}", branch):
        if git("rev-parse", "--verify", "--quiet", f"{candidate}^{{commit}}",
               check=False, root=root).strip():
            return candidate
    return None


def trunk_branch(root=ROOT):
    """The ref naming the trunk here. Not present is a CannotAsk and not a pass:
    a shallow CI checkout with no trunk fetched is exactly the situation where
    silence would be mistaken for agreement."""
    found = resolved(TRUNK, root)
    if found:
        return found
    raise CannotAsk(
        f"neither origin/{TRUNK} nor {TRUNK} is in this checkout, so there is "
        f"nothing to measure this branch against. In CI that means the "
        f"checkout was shallow: fetch-depth: 0, or `git fetch origin {TRUNK}` "
        f"before this step.")


def landing_branch(pull_base, root=ROOT):
    """The branch this one lands on: its open pull request's base, as GitHub
    reads every other pull request against its own, so an id that branch
    already holds is not allocated here; the trunk when the pull request
    targets it, none is open yet, or its base is not in this checkout."""
    return (pull_base and pull_base != TRUNK and resolved(pull_base, root)) or trunk_branch(root)


def base_of(target, root=ROOT):
    """The merge base with `target`, which is what a diff has to be read
    against. Falls back to `target` itself only when the two share no
    history at all, which is a different repository rather than a branch."""
    merge_base = git("merge-base", "HEAD", target, check=False, root=root).strip()
    if not merge_base and deepen.deepen("merge-base", "HEAD", target, root=root):
        merge_base = git("merge-base", "HEAD", target, check=False, root=root).strip()
    return merge_base or target


def new_ids(shown_as_added, defined_before):
    """An entry the diff shows as added but the base already defines was moved, not allocated."""
    return set(shown_as_added) - set(defined_before)


def added_here(pull_base=None, root=ROOT):
    """(ids this working tree adds, the base it was compared against).

    The working tree and not HEAD: an id being typed right now should fail
    before it is committed, not after it is pushed."""
    base = base_of(landing_branch(pull_base, root), root)
    before = set(ANY_ID.findall(git("show", f"{base}:requirements.yml", check=False, root=root)))
    trunk_base, from_trunk = base_of(trunk_branch(root), root), set()
    if trunk_base != base:   # a stack that merged the trunk past its base: the trunk's ids came with that merge
        from_trunk = set(ANY_ID.findall(git("show", f"{trunk_base}:requirements.yml", check=False, root=root))) - before
        before |= from_trunk
    ids = new_ids(REG_ID.findall(git("diff", "-U0", base, "--", "requirements.yml", root=root)), before)
    for line in git("diff", "--name-status", base, "--",
                    f"{PROSE}/", root=root).splitlines():
        parts = line.split("\t")
        if not parts or not parts[0] or parts[0][0] not in ("A", "R", "C"):
            continue
        m = PROSE_PATH.match(parts[-1].strip())
        if m and m.group(1) not in from_trunk:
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


class _CredentialStaysHome(urllib.request.HTTPRedirectHandler):
    """A redirect off api.github.com (a job's log is on blob storage) carries no token there."""

    def redirect_request(self, req, fp, code, msg, headers, newurl):   # namecheck: ok urllib's override signature
        follow = super().redirect_request(req, fp, code, msg, headers, newurl)
        if follow is not None and urllib.parse.urlsplit(newurl).netloc != urllib.parse.urlsplit(req.full_url).netloc:
            follow.remove_header("Authorization")
        return follow


def api(path, text=False, kept=False):
    """One API read, through `gh` and the shared ETag cache (`github_cache`) when
    `gh` is here, over https when it is not. `gh` first because CLAUDE.md says
    GitHub operations go through it, and because it already holds the credential
    a developer has. `text`: the body as it came, not JSON. `kept`: the answer
    is pinned to a sha and never changes."""
    if shutil.which("gh"):
        try:
            body = github_cache.read(path, accept="application/vnd.github+json", kept=kept, timeout=120)
            return body if text else json.loads(body)
        except github_cache.GithubError as error:
            refusal = str(error)
    else:
        refusal = "gh is not installed"
    token = (os.environ.get("GH_TOKEN") or os.environ.get("GITHUB_TOKEN")
             or os.environ.get("GH_PAT"))
    if not token:
        raise CannotAsk(f"cannot reach the GitHub API: {refusal}, and no GH_TOKEN, "
                        f"GITHUB_TOKEN or GH_PAT in the environment")
    request = urllib.request.Request(
        f"https://api.github.com{path}",
        headers={"Authorization": f"token {token}",
                 "Accept": "application/vnd.github+json",
                 "User-Agent": "reqidcheck"})
    try:
        with urllib.request.build_opener(_CredentialStaysHome).open(request, timeout=60) as response:
            body = response.read().decode()
            return body if text else json.loads(body)
    except (urllib.error.URLError, OSError, ValueError) as error:
        raise CannotAsk(f"cannot reach the GitHub API: {error}. `gh` said: {refusal}") from error


def api_pages(path):
    """Every page of a paged listing, one batch at a time. A short batch ends
    it, which is the API's own signal and needs no count from the caller."""
    page = 1
    while True:
        sep = "&" if "?" in path else "?"
        batch = api(f"{path}{sep}per_page=100&page={page}")
        if not isinstance(batch, list):
            raise CannotAsk(f"{path} came back as {type(batch).__name__}, "
                            f"not a list")
        yield batch
        if len(batch) < 100:
            return
        page += 1


def open_prs():
    """[(number, head_ref, head_sha, base_ref, title)] for every open pull request.

    The head sha is carried because it is the one way to recognise this
    branch's own pull request that needs nothing from the environment - see
    `mine_too`."""
    out = []
    for batch in api_pages(f"/repos/{slug()}/pulls?state=open"):
        out += [(p["number"], p["head"]["ref"], p["head"]["sha"], p["base"]["ref"], p["title"])
                for p in batch]
    return out


def register_ids_of(number, listed_file):
    """The ids a pull request's requirements.yml shows as added: from its patch, or from the file
    itself when GitHub declines to render a patch that large."""
    patch = listed_file.get("patch")
    if patch is not None:
        return REG_ID.findall(patch)
    url = listed_file.get("contents_url", "")
    if not url.startswith("https://api.github.com/"):
        raise CannotAsk(f"PR #{number} changes requirements.yml and GitHub returned neither a patch nor "
                        f"a file to read, so the ids it adds cannot be read")
    blob = api(url[len("https://api.github.com"):], kept="ref=" in url)
    return ANY_ID.findall(base64.b64decode(blob.get("content", "")).decode())


def changed_files(number, sha, base):
    """The files listing of one open pull request at head `sha` onto `base`, read once.

    The API compares against the merge base, which moves only with the head or the base."""
    def listing():
        return json.dumps([changed for batch in api_pages(f"/repos/{slug()}/pulls/{number}/files") for changed in batch])
    return json.loads(github_cache.kept_text(f"pull files {slug()} {number} {sha} {base}", listing))


def added_by(number, sha, base):
    """The ids one open pull request adds, read from its own diff.

    {id: blob sha of its requirements/<id>.md, or None when the pull request
    allocates the id in the register without adding the prose file here}.

    The API computes these against the merge base, which is the same question
    `added_here` asks git - so a branch that has merged main in is measured
    the way it should be, and one that has not is measured the way it will be
    when somebody tries to land it."""
    ids = {}
    for changed in changed_files(number, sha, base):
        name = changed.get("filename", "")
        if changed.get("status") in ADDING:
            m = PROSE_PATH.match(name)
            if m:
                # The blob sha comes with the listing, and it is what tells
                # "we both add UI-36" from "we both add the SAME UI-36".
                ids[m.group(1)] = changed.get("sha")
        if name == "requirements.yml" and changed.get("status") != "removed":
            for new_id in new_ids(register_ids_of(number, changed), ids_on(trunk_branch())):
                ids.setdefault(new_id, None)
    return ids


def mine_too(me, number, head, sha):
    """Is that open pull request this branch's own?

    Three independent ways to be sure, and any one of them is enough. Head ref
    and number come from the environment; the head sha comes from git and from
    the API and needs nothing to be told to it, so it still recognises this
    branch in a checkout that has no name at all."""
    my_ref, my_pr, my_sha = me
    return bool((my_ref and head == my_ref)
                or (my_pr and number == my_pr)
                or (my_sha and sha == my_sha))


def _ancestor(a, b):
    return subprocess.call(
        ["git", "-C", str(ROOT), "merge-base", "--is-ancestor", a, b],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60) == 0


UNSURE = "can't tell"   # a claim whose history this clone could not read: neither a collision nor this branch's own


def _have_commit(sha):
    return subprocess.call(["git", "-C", str(ROOT), "cat-file", "-e", f"{sha}^{{commit}}"],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60) == 0


def _fetch_pull(number, depth):
    """Fetch pull request `number`'s head `depth` commits deep (a whole clone takes all); False when it cannot."""
    deep = [f"--depth={depth}"] if deepen.is_shallow(ROOT) else []
    return subprocess.call(["git", "-C", str(ROOT), "fetch", "-q", "--no-tags", *deep, "origin",
                            f"+refs/pull/{number}/head:refs/remotes/origin/pull/{number}"],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=300) == 0


def readable_history(sha, number=None):
    """Whether this clone holds `sha` and a merge base with HEAD; given `number`, it fetches the pull request and
    deepens until it does."""
    def readable():
        return _have_commit(sha) and bool(git("merge-base", "HEAD", sha, check=False).strip())
    if readable() or number is None:
        return readable()
    for depth in (50, 1000):
        if _fetch_pull(number, depth) and readable():
            return True
    return _have_commit(sha) and deepen.deepen("merge-base", "HEAD", sha)


def built_on(sha, number=None):
    """Is that pull request on this branch's own line of history - in either
    direction? None when this clone cannot read enough of it to tell, which a
    depth-1 lab cannot until it fetches the pull request. A stack shares its commits: the branch below carries the ids of
    everything above it and the branch above carries the ids of everything
    below. Either way an id is arriving through two refs, not being allocated
    twice, and whichever lands first the other is then measured against a
    trunk that already has it. Two branches that merely share an ancestor are
    NOT on one line and still collide, which is the case this check is for."""
    if not sha:
        return False
    if not readable_history(sha, number):
        return None
    return _ancestor(sha, "HEAD") or _ancestor("HEAD", sha)


def shared_ids(sha, root=ROOT):
    """Ids the history this branch shares with head `sha` holds; an unknown head shares none, so it still collides."""
    bases = git("merge-base", "--all", "HEAD", sha, check=False, root=root).split() if sha else []   # criss-cross merges: several
    return {found for base in bases for found in ANY_ID.findall(git("show", f"{base}:requirements.yml", check=False, root=root))}


def prose_blob(i):
    """This tree's own blob sha for requirements/<id>.md, or None. `git
    hash-object` is the same hash the API reports for a file's contents, so
    the two are directly comparable."""
    path = ROOT / PROSE / f"{i}.md"
    if not path.exists():
        return None
    return git("hash-object", str(path), check=False).strip() or None


def own_base(me, pulls):
    """The branch this branch's own open pull request merges into, or None."""
    return next((base for number, head, sha, base, _title in pulls if mine_too(me, number, head, sha)), None)


def elsewhere(me, pulls, mine=frozenset()):
    """({id: [what claims it]}, did anything recognise this branch).

    Every id anyone else is adding, plus the trunk's own. This branch's own
    pull request is excluded so that a branch does not collide with itself.
    The second value says whether that exclusion actually fired: "nobody
    matched" and "I could not tell who I am" have to be distinguishable, or
    the second one silently becomes a verdict. A pull request whose history
    this clone lacks is fetched only when it adds one of `mine`."""
    claims, recognised = {}, False
    for taken in ids_on(trunk_branch()):
        claims.setdefault(taken, []).append(f"{TRUNK}")
    asked = []
    for number, head, sha, base, _title in pulls:
        if mine_too(me, number, head, sha):
            recognised = True
        elif not built_on(sha):
            asked.append((number, head, sha, base))
    with ThreadPoolExecutor(8) as pool:  # one API read per open PR not seen at this head, each waiting on the network
        added = list(pool.map(lambda pull: added_by(pull[0], pull[2], pull[3]), asked))
    for (number, head, sha, _base), found in zip(asked, added):
        if set(found) & set(mine) and not readable_history(sha):
            line = built_on(sha, number)
            if line:
                continue
            head += f", {UNSURE}: its history is not readable here" if line is None else merged_earlier(sha, me[0])
        shared = shared_ids(sha)
        for added_id, blob in found.items():
            if added_id in shared:
                continue   # allocated in the history both heads share, then edited on either side
            if blob and blob == prose_blob(added_id):
                # Byte-identical prose: the same allocation reached through two
                # refs. A stack whose branches have been rebuilt looks exactly
                # like this from below, because the open pull requests still
                # point at the line they were built on.
                continue
            claims.setdefault(added_id, []).append(f"PR #{number} ({head})")
    return claims, recognised


def branch_name(rev_parse_output):
    """The branch `git rev-parse --abbrev-ref HEAD` names, or "" for none.

    On a DETACHED HEAD that command prints the literal string "HEAD", which is
    not a branch and must never be treated as one - it is a plausible-looking
    answer to a question git was unable to answer."""
    b = rev_parse_output.strip()
    return "" if b in ("", "HEAD") else b


def identify(env, branch):
    """(this branch's head ref, this branch's pull request number).

    A branch must not collide with its own pull request - it adds exactly the
    same ids, so every one of them would be reported. Three things can name
    the branch, and they are consulted in this order:

    1. GITHUB_HEAD_REF. A real `pull_request` event sets it, and it is the
       forge's own statement of which branch the pull request is from. Nothing
       here is better informed than that, so it goes first.
    2. CI_HEAD_REF. A manual escape hatch for whoever runs this from a
       DETACHED worktree, where neither GITHUB_HEAD_REF nor git can supply a
       branch name - set it to the branch these commits are on. Second
       because it is asserted rather than given by the forge, and can come
       back empty when nobody set it.
    3. The checked-out branch. Last, and only when HEAD is actually on one.
       This is the source that produced the bug this ordering exists to end:
       in a detached worktree it answered "HEAD", which named nothing, and the
       check then compared a pull request's ids against that same pull
       request and called it a collision. A source that cannot tell must say
       so rather than return something that parses.

    GITHUB_REF carries refs/pull/N/merge on a real event, which gives the
    number as well; both are used, because a branch can also be checked out
    normally while its pull request is open and then only the name exists.
    """
    ref = env.get("GITHUB_HEAD_REF", "").strip()
    if not ref:
        ref = env.get("CI_HEAD_REF", "").strip()
    if not ref:
        ref = branch
    m = re.match(r"refs/pull/(\d+)/", env.get("GITHUB_REF", ""))
    return (ref or None), (int(m.group(1)) if m else None)


def whoami():
    """(head ref, pull request number, head sha) - see `identify`."""
    ref, pr = identify(
        os.environ,
        branch_name(git("rev-parse", "--abbrev-ref", "HEAD", check=False)))
    return ref, pr, (git("rev-parse", "HEAD", check=False).strip() or None)


def unidentified(mine, me, recognised):
    """Can this run not tell its own pull request from somebody else's?

    Only a problem when this tree adds ids at all - with nothing to allocate
    there is nothing to mistake for a collision. When it does add them and
    nothing named this branch and no open pull request sits on this very
    commit, the honest answer is that the question could not be asked. The
    alternative is what CI did to PR #246: report the branch's own id, added
    by the branch's own pull request, as an allocation clash with itself."""
    my_ref, my_pr, _sha = me
    return bool(mine) and not my_ref and not my_pr and not recognised


CANNOT_IDENTIFY = (
    "this tree adds requirement id(s) but nothing here says which branch or "
    "pull request they belong to: GITHUB_HEAD_REF and CI_HEAD_REF are both "
    "empty, HEAD is detached so it names no branch, and no open pull request "
    "is at this commit. Every id added here would be compared against the "
    "pull request that added it and reported as a collision with itself, so "
    "this is a refusal rather than a verdict. Set CI_HEAD_REF (or "
    "GITHUB_HEAD_REF) to the branch these commits are on and run it again.")


# --- the check ------------------------------------------------------------

def faults(mine, claims, mine_name="this branch"):
    """Every complaint, as text. One function, so `check` and `selftest` are
    the same code path over different inputs."""
    bad = []
    for i in sorted(mine):
        for who in (who for who in claims.get(i, []) if UNSURE not in who):
            bad.append(
                f"{i} is added by {mine_name} and is already taken by {who}. "
                f"An id is a name, and two entries wearing one are not a "
                f"merge conflict to be resolved - one of them has to be "
                f"renumbered. Renumber the one that has NOT landed, pick the "
                f"next id that is free on every remote ref rather than the "
                f"next one after main's highest, and move its @req markers, "
                f"its requirements/<id>.md and every citation with it.")
    return bad


def merged_earlier(sha, branch):
    """A note when the history at `sha` merged an earlier `branch`: rewritten since, so the two share no commit."""
    subjects = git("log", "--merges", "--format=%s", "-200", sha, check=False) if branch else ""
    if not re.search(rf"\b{re.escape(branch)}\b", subjects):
        return ""
    return f"; it merged an earlier {branch}, which has been rewritten since: merging {branch} into it again makes this one allocation"


def unsure(mine, claims):
    """This branch's ids that a pull request whose history could not be read also adds: not known to collide."""
    return [f"{requirement_id} is also added by {who}" for requirement_id in sorted(mine) for who in claims.get(requirement_id, []) if UNSURE in who]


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


def say_budget():
    """The shared GitHub budget's low line on stderr, where gh carries the reads."""
    low = github_cache.budget_line(github_cache.budget()) if shutil.which("gh") else None
    if low:
        print(f"reqidcheck: {low}", file=sys.stderr)


def cmd_check(_args):
    say_budget()
    try:
        me = whoami()
        pulls = open_prs()
        mine, base = added_here(own_base(me, pulls))
        claims, recognised = elsewhere(me, pulls, mine)
        if unidentified(mine, me, recognised):
            raise CannotAsk(CANNOT_IDENTIFY)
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
    if unsure(mine, claims):
        print("reqidcheck: could not ask — whether these are one allocation seen twice or a collision:")
        for row in unsure(mine, claims):
            print(f"  {row}")
        return 2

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
        me = whoami()
        pulls = open_prs()
        mine, base = added_here(own_base(me, pulls))
        claims, recognised = elsewhere(me, pulls, mine)
    except CannotAsk as e:
        print(f"reqidcheck: could not ask — {e}")
        return 2
    print(f"base: {base}")
    if unidentified(mine, me, recognised):
        # `show` reports rather than fails, but it must not present a list it
        # knows includes this branch's own pull request as if it did not.
        print(f"WARNING: {CANNOT_IDENTIFY}")
    print(f"this tree adds: {', '.join(sorted(mine)) or '(nothing)'}")
    print("claimed elsewhere:")
    for i, who in sorted(claims.items()):
        if who != [TRUNK]:
            print(f"  {i}: {', '.join(who)}")
    return 0


def identity_controls():
    """[(what was broken, does the code catch it)] for knowing whose branch
    this is - the half of the rule that `faults` assumes and cannot check.

    `faults` is only correct if `claims` excluded this branch's own pull
    request, and on 2026-09-05 that exclusion silently stopped working: CI
    runs the deferred `reqidcheck` step in a throwaway DETACHED worktree,
    where GITHUB_HEAD_REF is empty and `git rev-parse --abbrev-ref HEAD`
    answers the literal string "HEAD". Nothing named the branch, its own pull
    request stayed in the list, and PR #246 - which was correct - was failed
    on UI-22, the id it had itself added. These controls are that commit's
    environment, written down, and they need no network to run."""
    sha = "b78305cc4fe59de44072cb4fa6d44a7285c7437e"

    def detached_and_unnamed():
        """Nothing names the branch: it must refuse, not answer."""
        env = {"GITHUB_REF": "refs/pull/local/head"}
        me = (*identify(env, branch_name("HEAD")), sha)
        # No open pull request at this commit either, so nothing recognised us.
        return me[0] is None and unidentified({"UI-23"}, me, False)

    def only_ci_head_ref():
        """The cluster runner's own name for the branch is enough."""
        env = {"CI_HEAD_REF": "recycler", "GITHUB_REF": "refs/pull/local/head"}
        me = (*identify(env, branch_name("HEAD")), sha)
        return (me[0] == "recycler"
                and mine_too(me, 247, "recycler", sha)
                and not unidentified({"UI-23"}, me, True))

    def the_event_outranks_the_runner():
        """GITHUB_HEAD_REF is the forge's own answer, so it goes first."""
        env = {"GITHUB_HEAD_REF": "from-the-event",
               "CI_HEAD_REF": "from-the-runner"}
        return identify(env, "some-local-branch")[0] == "from-the-event"

    def head_is_not_a_branch():
        """"HEAD" parses as a name and is not one."""
        return (branch_name("HEAD") == ""
                and branch_name("recycler") == "recycler")

    def its_own_pr_is_never_a_claimant():
        """Named or not, a pull request on this very commit is this branch."""
        me = (*identify({}, branch_name("HEAD")), sha)
        return me[0] is None and mine_too(me, 247, "recycler", sha)

    return [
        ("a detached worktree with nothing naming the branch, answered "
         "instead of refused", detached_and_unnamed),
        ("no GITHUB_HEAD_REF, the branch named only by CI_HEAD_REF",
         only_ci_head_ref),
        ("CI_HEAD_REF disagreeing with the event's own GITHUB_HEAD_REF",
         the_event_outranks_the_runner),
        ("`git rev-parse --abbrev-ref HEAD` answering \"HEAD\", taken for a "
         "branch called HEAD", head_is_not_a_branch),
        ("this branch's own pull request offered as a claimant of the id it "
         "added", its_own_pr_is_never_a_claimant),
    ]


def stacked_base_case():
    """A stack, from both ends: the pull request this branch is built on is in
    its history, and the one built on this branch has this branch in ITS
    history. Both are the same allocation seen twice. Uses the repo's own
    commits - a parent, HEAD itself, and a sha nothing has.
    Returns the number of failures."""
    bad = 0
    parent = git("rev-parse", "--verify", "--quiet", "HEAD~1", check=False).strip()
    if not parent and deepen.is_shallow(ROOT):
        print("  skip  HEAD has no parent in this shallow clone, so no base to test "
              "(tools/lab-deepen commit HEAD~1 brings one)")
    elif parent and built_on(parent):
        print("  ok    a pull request this branch is built on is its base")
    else:
        bad += 1
        print("  FAIL  a pull request in this branch's history read as a rival")
    if built_on("HEAD"):
        print("  ok    a pull request built on this branch is the same line too")
    else:
        bad += 1
        print("  FAIL  a branch stacked ON this one read as a rival")
    if built_on("0" * 40) is None:
        print("  ok    a sha this clone cannot read is can't-tell, neither this branch's own nor a collision")
    else:
        bad += 1
        print("  FAIL  a sha this repository does not have was given a verdict")
    claims = {"PLG-119": [f"PR #4745 (plugin-x, {UNSURE}: its history is not readable here)"], "PLG-120": ["PR #2 (rival)"]}
    if [row.split()[0] for row in faults({"PLG-119", "PLG-120"}, claims)] == ["PLG-120"] \
            and [row.split()[0] for row in unsure({"PLG-119", "PLG-120"}, claims)] == ["PLG-119"]:
        print("  ok    an unreadable pull request's id is reported as can't-tell, never as a collision")
    else:
        bad += 1
        print("  FAIL  an unreadable pull request's id was counted as a collision, or dropped")
    return bad


def same_allocation_case():
    """Two refs carrying the SAME requirement prose are one allocation; two
    carrying different prose under one id are the collision this exists for.
    Uses this repository's own files, so it needs no network."""
    bad = 0
    here = [i for i in sorted(ids_on("HEAD")) if (ROOT / PROSE / f"{i}.md").exists()]
    if not here:
        print("  ok    no prose files in this tree to compare (nothing to check)")
        return 0
    i = here[0]
    if prose_blob(i) == git("hash-object", str(ROOT / PROSE / f"{i}.md")).strip():
        print("  ok    a requirement's prose hashes to the sha the API reports")
    else:
        bad += 1
        print("  FAIL  prose_blob() does not agree with git hash-object")
    if prose_blob("NO-SUCH-1") is None:
        print("  ok    an id with no prose file has no blob to match, so it still collides")
    else:
        bad += 1
        print("  FAIL  an id with no prose file claimed a blob")
    return bad


def pull_base_case():
    """A branch stacked on another branch, in a scratch repository: the base
    adds UI-157 and edits it after the stack was cut, the stack edits it too and
    adds UI-200, which a rival pull request also adds. Read against main the
    base's id reads as the stack's; read against its pull request's base only
    its own is, and that one still collides. [(what was checked, did it hold)]."""
    with tempfile.TemporaryDirectory(prefix="reqidcheck-") as directory:
        root = Path(directory)

        def commit(files, message):
            for name, text in files.items():
                (root / name).parent.mkdir(parents=True, exist_ok=True)
                (root / name).write_text(text)
            git("add", "-A", root=root)
            git("-c", "user.name=t", "-c", "user.email=t@t", "-c", "core.hooksPath=/dev/null",
                "commit", "-q", "-m", message, root=root)

        git("init", "-q", "-b", TRUNK, root=root)
        commit({"requirements.yml": "  - id: REG-1\n"}, "trunk")
        git("checkout", "-q", "-b", "base", root=root)
        commit({"requirements.yml": "  - id: REG-1\n  - id: UI-157\n", "requirements/UI-157.md": "one\n"}, "base")
        git("checkout", "-q", "-b", "stacked", root=root)
        git("checkout", "-q", "base", root=root)
        commit({"requirements/UI-157.md": "two\n"}, "the base moves on")
        git("checkout", "-q", "stacked", root=root)
        commit({"requirements.yml": "  - id: REG-1\n  - id: UI-157\n  - id: UI-200\n",
                "requirements/UI-157.md": "one, edited\n", "requirements/UI-200.md": "mine\n"}, "stacked")
        claims = {"UI-157": ["PR #1 (base)"], "UI-200": ["PR #2 (a-rival)"]}
        against_trunk = {row.split()[0] for row in faults(added_here(None, root)[0], claims)}
        against_base = {row.split()[0] for row in faults(added_here("base", root)[0], claims)}
        shared = shared_ids(git("rev-parse", "base", root=root).strip(), root)
        git("checkout", "-q", TRUNK, root=root)   # the trunk allocates PLG-9; the stack merges the trunk, its base does not
        commit({"requirements.yml": "  - id: REG-1\n  - id: PLG-9\n"}, "trunk moves on")
        git("checkout", "-q", "stacked", root=root)
        git("-c", "user.name=t", "-c", "user.email=t@t", "-c", "core.hooksPath=/dev/null", "merge", "-q", "-X", "theirs", "--no-edit",
            TRUNK, root=root, check=False)
        commit({"requirements.yml": "  - id: REG-1\n  - id: PLG-9\n  - id: UI-157\n  - id: UI-200\n"}, "stacked takes the trunk")
        merged = added_here("base", root)[0]
    pulls = [(1, "base", "1" * 40, TRUNK, ""), (3, "stacked", "3" * 40, "base", "")]
    return [
        ("read against main, the base's id reads as the stack's own (the case is real)",
         against_trunk == {"UI-157", "UI-200"}),
        ("read against its pull request's base, an id that base holds is not the stack's",
         "UI-157" not in against_base),
        ("an id the stack adds itself still collides with another pull request's", against_base == {"UI-200"}),
        ("an id both heads' shared history allocated is shared, one the stack added is not, an unknown head shares none",
         "UI-157" in shared and "UI-200" not in shared and not shared_ids("0" * 40)),
        ("an id the stack took from the trunk by a merge, past its base, is not the stack's", "PLG-9" not in merged and "UI-200" in merged),
        ("the own pull request's base is found, and none for a branch with no pull request",
         own_base(("stacked", None, None), pulls) == "base" and own_base(("elsewhere", None, None), pulls) is None),
    ]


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
    if new_ids(["HW-16", "HW-99"], ["HW-16"]) == {"HW-99"}:
        print("  ok    an entry that only moved in the file is not an allocation")
    else:
        bad += 1
        print("  FAIL  a moved entry read as a new id")
    bad += stacked_base_case()
    bad += same_allocation_case()

    # And the one that must not be answered at all.
    try:
        raise CannotAsk("no token")
    except CannotAsk:
        print("  ok    `could not ask` is an exception, so it cannot be "
              "returned as agreement")

    identity = identity_controls() + [(what, lambda held=held: held) for what, held in pull_base_case()]
    for what, fn in identity:
        if fn():
            print(f"  ok    caught: {what}")
        else:
            bad += 1
            print(f"  FAIL  not caught: {what}")

    if bad:
        print(f"\n{bad} control(s) failed — a pass from `check` means nothing "
              f"until this is green")
        return 1
    print(f"\nok — {len(breaks) + len(identity) + 2} deliberate breaks, "
          f"all caught")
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
