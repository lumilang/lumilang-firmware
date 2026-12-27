#!/usr/bin/env python3
"""commitrule - the commit message rule, checked where a commit lands. @req CI-46

The rule (CLAUDE.md, .githooks/commit-msg): one short expression, one line, at most 72 characters, no Co-Authored-By or
Claude-Session line. A squash merge makes the pull request title and ` (#N)` the commit message, so the title obeys it with that suffix.

    commitrule.py title              the pull request title in the event payload ($GITHUB_EVENT_PATH)
    commitrule.py commits            every commit a pull request adds after SINCE, read from the checkout (base..head), less EXCEPTIONS
    commitrule.py push               every commit a push to main brings, read from the checkout, no cutoff, no exemption; loud, unable to block
    commitrule.py queue              every commit a merge queue run would bring to main (its squash message included), judged as a push is
    commitrule.py message FILE       one message file, as the commit-msg hook gets it
    commitrule.py selftest

A commit also breaks the rule when its author or committer is Claude or noreply@anthropic.com, and a Co-authored-by line
in any spelling counts as the attribution. `commits` ignores merge commits and commits dated before SINCE, so a branch older than the rule is not forced to rewrite
history (which needs a force-push); it fails when the checkout lists fewer or more commits than the pull request counts.
A commit listed in EXCEPTIONS (hash, date, decision, reason; one per decision) passes and is named; an entry without a reason or
whose commit the pull request does not add fails, so the list cannot outlive its commits.
Exit 1 names every offender, each with the rule it breaks. Nothing is interpolated into a shell: the payload is read here, as data.
"""
import datetime
import functools
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

LIMIT = 72
SINCE = datetime.datetime(2026, 11, 1, 11, 0, tzinfo=datetime.timezone.utc)
ATTRIBUTION = re.compile(r"^\s*(co-?authored-?by|claude-session)\s*:", re.IGNORECASE | re.MULTILINE)
ASSISTANT_IDENTITY = re.compile(r"claude|noreply@anthropic\.com", re.IGNORECASE)
EXCEPTIONS = Path(__file__).resolve().parent / "commitrule_exceptions.txt"
ENTRY = re.compile(r"(?P<sha>[0-9a-f]{40}) (?P<date>\d{4}-\d\d-\d\d) (?P<decision>DEC-\d+) (?P<reason>\S.*)")


def problems(message):
    """[why] this message breaks the rule; [] when it is one short line without an attribution."""
    text = message.replace("\r\n", "\n").strip("\n")
    out = []
    if ATTRIBUTION.search(text):
        out.append("it carries a Co-Authored-By or Claude-Session line")
    if "\n" in text.strip():
        out.append("it spans more than one line")
    first = text.split("\n", 1)[0].rstrip()
    if len(first) > LIMIT:
        out.append(f"its first line is {len(first)} characters, over {LIMIT}")
    if not first:
        out.append("it is empty")
    return out


def identity_problems(who, name, email):
    """[why] an author or committer is Claude or its address."""
    return [f"the {who} is {name} <{email}>"] if ASSISTANT_IDENTITY.search(f"{name} {email}") else []


def commit_problems(message, author=("", ""), committer=("", "")):
    """Every way one commit breaks the rule: its message, and who it names as author and committer."""
    return problems(message) + identity_problems("author", *author) + identity_problems("committer", *committer)


def event():
    return json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text())


def report(what, found):
    for label, why in found:
        print(f"::error title=Commit message rule::{what} {label}: {'; '.join(why)}")
        print(f"FAIL {what} {label}: {'; '.join(why)}")
    print(f"commitrule: {what}: {len(found)} breach(es)")
    return 1 if found else 0


def squashed(title, number):
    """The message a squash merge makes of a pull request title: GitHub appends the number."""
    return f"{title} (#{number})"


def check_title():
    pull = event()["pull_request"]
    why = problems(squashed(pull["title"], pull["number"]))
    return report("pull request title", [(repr(pull["title"][:80]), why)] if why else [])


def added_after(commit, since=SINCE):
    """A non-merge commit committed at or after `since`."""
    if len(commit.get("parents", [])) > 1:
        return False
    stamp = commit["commit"]["committer"]["date"]
    return datetime.datetime.fromisoformat(stamp.replace("Z", "+00:00")) >= since


def who(person):
    return person.get("name", ""), person.get("email", "")


FIELDS = ("sha", "parents", "author name", "author email", "author date", "committer name", "committer email", "committer date")


def pull_commits(base, head, root=None):
    """Every commit `head` adds to `base`, merges included, read from the checkout in the API's shape; raises when git cannot."""
    out = subprocess.run(["git", "log", "--format=" + "%x00".join(("%H", "%P", "%an", "%ae", "%aI", "%cn", "%ce", "%cI", "%B")) + "%x1e",
                          f"{base}..{head}"], cwd=root, capture_output=True, text=True, check=True).stdout
    commits = []
    for record in out.split("\x1e")[:-1]:
        values = record.lstrip("\n").split("\x00")
        field = dict(zip(FIELDS, values))
        commits.append({"sha": field["sha"], "parents": field["parents"].split(),
                        "commit": {"message": values[-1], **{role: {"name": field[f"{role} name"], "email": field[f"{role} email"],
                                                                     "date": field[f"{role} date"]} for role in ("author", "committer")}}})
    return commits


def count_mismatch(commits, counted):
    """The finding when the checkout lists other than the `counted` commits the pull request adds (a shallow or cut list), else None."""
    if len(commits) == counted:
        return None
    return ("commit count", [f"the checkout lists {len(commits)} commits and the pull request adds {counted}, so this is not that list"])


def exceptions(text):
    """({full sha: entry line}, [finding]) from the exceptions list; a line that is not hash, date, decision and reason is a finding."""
    listed, found = {}, []
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        entry = ENTRY.fullmatch(line.strip())
        if entry:
            listed[entry["sha"]] = line.strip()
        else:
            found.append((f"exceptions line {number}", ["it is not a full hash, a date, a decision id and a reason"]))
    return listed, found


def stale(listed, commits):
    """A finding for each listed commit the pull request does not add."""
    added = {commit["sha"] for commit in commits}
    return [(sha[:9], ["it is listed as an exception and the pull request does not add it"]) for sha in listed if sha not in added]


def breaches(commits, listed=()):
    """(sha, [why]) for each commit added after SINCE, and not listed, that breaks the rule."""
    return [(commit["sha"][:9], why) for commit in commits if added_after(commit) and commit["sha"] not in listed
            for why in [commit_problems(commit["commit"]["message"], *(who(commit["commit"][role]) for role in ("author", "committer")))] if why]


def check_commits():
    pull = event()["pull_request"]
    try:
        commits = pull_commits(pull["base"]["sha"], pull["head"]["sha"])
    except subprocess.CalledProcessError as error:
        print(f"::error title=Commit message rule::the checkout cannot list the commits: {error.stderr.strip()}")
        return 1
    listed, found = exceptions(EXCEPTIONS.read_text())
    for sha in sorted(listed.keys() & {commit["sha"] for commit in commits}):
        print(f"commitrule: exception used: {listed[sha]}")
    found += breaches(commits, listed) + stale(listed, commits) + [finding for finding in [count_mismatch(commits, pull["commits"])] if finding]
    print(f"commitrule: {len(commits)} commits listed, {len(listed)} exception(s)")
    return report(f"commits added after {SINCE:%Y-%m-%d %H:%M} UTC", found)


def pushed_breaches(payload, root=None):
    """(count, breaches) of every commit a push brings, read from the checkout: the payload names only the first of a large push."""
    commits = pull_commits(payload["before"], payload["after"], root)
    listed = {commit["sha"] for commit in commits}
    named = [commit for commit in [*(payload.get("commits") or []), payload.get("head_commit")] if commit]
    found = [(sha[:9], why) for sha, why in ((commit["sha"], commit_problems(commit["commit"]["message"], who(commit["commit"]["author"]),
                                                                             who(commit["commit"]["committer"]))) for commit in commits) if why]
    missing = sorted({commit["id"][:9] for commit in named if commit["id"] not in listed})
    if missing or not commits:
        found.append(("commit list", [f"the checkout lists {len(commits)} commits and lacks {', '.join(missing) or 'all of them'} of the push"]))
    return len(commits), found


def check_push():
    """Every commit a push to main brings, with no date cutoff and no exemption (a squash merge's and a merge commit included)."""
    try:
        count, found = pushed_breaches(event())
    except (KeyError, subprocess.CalledProcessError) as error:
        print(f"::error title=Commit message rule::the checkout cannot list the pushed commits: {getattr(error, 'stderr', None) or repr(error)}")
        return 1
    print(f"commitrule: {count} commits listed")
    return report("the commits pushed to main", found)


def queued_breaches(payload, root=None):
    """(count, breaches) of the commits a merge_group event's entry adds to its base: the commit main would get."""
    group = payload["merge_group"]
    return pushed_breaches({"before": group["base_sha"], "after": group["head_sha"]}, root)


def check_queue():
    """What a merge queue entry would push to main, judged before it lands: a red here drops the entry instead of turning main red."""
    try:
        count, found = queued_breaches(event())
    except (KeyError, subprocess.CalledProcessError) as error:
        print(f"::error title=Commit message rule::the checkout cannot list the queued commits: {getattr(error, 'stderr', None) or repr(error)}")
        return 1
    print(f"commitrule: {count} commits listed")
    return report("the commits the queue would push to main", found)


def selftest():
    ok = True

    def check(label, good):
        nonlocal ok
        ok &= bool(good)
        print(("ok   " if good else "FAIL ") + label)

    check("one short line passes", not problems("ci: one short expression"))
    check("72 characters pass, 73 fail", not problems("x" * 72) and problems("x" * 73))
    check("a title is judged with the ` (#N)` a squash merge appends: 64 characters pass, 68 fail",
          not problems(squashed("x" * 64, 3946)) and problems(squashed("x" * 68, 3946)))
    check("a body fails", any("more than one line" in why for why in problems("subject\n\nbody")))
    check("a Co-Authored-By line fails", any("Co-Authored-By" in why for why in problems("subject\n\nCo-Authored-By: Claude <a@b>")))
    check("a Claude-Session line fails, in any case", problems("subject\nclaude-session: https://x"))
    check("a trailing newline is not a second line", not problems("subject\n"))
    check("Co-authored-by in any spelling fails", all(problems(f"subject\n\n{line}") for line in (
        "Co-authored-by: Claude <noreply@anthropic.com>", "co-authored-by: Claude Opus <x@y>", "CO-AUTHORED-BY: someone <noreply@anthropic.com>",
        "Co-Authored-By: Claude Sonnet 5.5 <noreply@anthropic.com>", "Coauthored-by: Claude <a@b>")))
    check("an author or committer that is Claude fails", identity_problems("author", "Claude", "c@x") and identity_problems("committer", "Alex", "noreply@anthropic.com")
          and commit_problems("subject", ("Claude Code", "a@b"), ("Alex Lindstrom", "t@n")))
    check("a person as author and committer passes", not commit_problems("subject", ("Alex Lindstrom", "owner@example.invalid"), ("GitHub", "noreply@github.com")))
    check("an empty message fails", problems("") and problems("\n"))
    after, before = "2026-11-01T11:00:00Z", "2026-11-01T10:59:59Z"
    make = lambda stamp, parents=1: {"parents": [{}] * parents, "commit": {"committer": {"date": stamp}}}   # noqa: E731
    check("a commit at the cutoff counts, one before it does not", added_after(make(after)) and not added_after(make(before)))
    check("a merge commit is exempt", not added_after(make(after, parents=2)))
    selftest_listing(check)
    selftest_push(check)
    hook = Path(__file__).resolve().parent.parent / ".githooks" / "commit-msg"
    check("the hook states the same limit", not hook.exists() or f"-gt {LIMIT}" in hook.read_text())
    print("commitrule selftest: " + ("ok" if ok else "failed"))
    return 0 if ok else 1


def selftest_git(root, *arguments):
    """git's answer in the throwaway repository at `root`."""
    identity = ["-c", "user.name=Selftest", "-c", "user.email=selftest@example.invalid", "-c", "commit.gpgsign=false"]
    return subprocess.run(["git", *identity, *arguments], cwd=root, capture_output=True, text=True, check=True).stdout.strip()


def selftest_listing(check):
    """A real repository: every commit past a merge is listed, a merge is exempt, and a count the list does not reach fails."""
    with tempfile.TemporaryDirectory() as root:
        run = functools.partial(selftest_git, root)
        run("init", "-q", "-b", "main")
        run("commit", "-q", "--allow-empty", "-m", "Base.")
        base = run("rev-parse", "HEAD")
        run("checkout", "-q", "-b", "side")
        for title in ["One.", "x" * 73, "Three.\n\nCo-Authored-By: Claude <noreply@anthropic.com>"]:
            run("commit", "-q", "--allow-empty", "-m", title)
        run("checkout", "-q", "main")
        run("commit", "-q", "--allow-empty", "-m", "Main moves on.")
        run("merge", "-q", "--no-ff", "-m", "Main is merged into the branch, with a title much longer than seventy-two characters.", "side")
        commits = pull_commits(base, "HEAD", root)
    check("the checkout lists every commit the branch adds, merges included", len(commits) == 5)
    check("a 73-character title and an attribution fail, the merge commit is exempt",
          sorted(why[0][:18] for _, why in breaches(commits)) == ["it carries a Co-Au", "its first line is "])
    check("a list cut short of the pull request's count fails, a longer one (a shallow base) too, a whole one passes",
          count_mismatch(commits[:4], 5) and count_mismatch(commits + commits[:1], 5) and count_mismatch(commits, 5) is None)
    long, other = (next(commit["sha"] for commit in commits if commit["commit"]["message"].startswith(start)) for start in ("x" * 73, "One."))
    entry = lambda sha, reason=" a title one character long": f"{sha} 2026-11-16 DEC-1{reason}"   # noqa: E731
    check("an unlisted 73-character title fails beside a listed commit, a listed one passes",
          long[:9] in dict(breaches(commits, exceptions(entry(other))[0])) and long[:9] not in dict(breaches(commits, exceptions(entry(long))[0])))
    check("a listed commit the pull request does not add is a stale entry, an added one is not",
          stale(exceptions(entry("0" * 40))[0], commits) and not stale(exceptions(entry(long))[0], commits))
    check("an entry without a reason fails, one with a reason and a comment line pass",
          exceptions(entry(long, reason=""))[1] and exceptions(entry(long, reason=" "))[1] and exceptions("# note\n" + entry(long)) == ({long: entry(long)}, []))
    check("the shipped exceptions list parses", not exceptions(EXCEPTIONS.read_text())[1])


def selftest_push(check):
    """A push of 21 commits whose payload names 20: the last one is read too, and a list that is not the push's fails."""
    with tempfile.TemporaryDirectory() as root:
        run = functools.partial(selftest_git, root)

        def push(before, after):
            shas = run("rev-list", "--reverse", f"{before}..{after}").splitlines()
            return pushed_breaches({"before": before, "after": after, "commits": [{"id": sha} for sha in shas[:20]]}, root)
        run("init", "-q", "-b", "main")
        run("commit", "-q", "--allow-empty", "-m", "Base.")
        base = run("rev-parse", "HEAD")
        for number in range(20):
            run("commit", "-q", "--allow-empty", "-m", f"Commit {number}.")
        run("commit", "-q", "--allow-empty", "-m", "Commit 21.")
        whole = run("rev-parse", "HEAD")
        run("commit", "-q", "--amend", "--allow-empty", "-m", "x" * 73)
        long = run("rev-parse", "HEAD")
        run("commit", "-q", "--allow-empty", "-m", "After the long one.")
        after_long = run("rev-parse", "HEAD")
        run("checkout", "-q", "-b", "side", base)
        run("commit", "-q", "--allow-empty", "-m", "Side.")
        run("merge", "-q", "--no-ff", "-m", "Merge the side.\n\nWith a body.", whole)
        merged = run("rev-parse", "HEAD")
        check("a push of 21 good commits passes", push(base, whole) == (21, []))
        check("the 21st commit of a push is judged", [sha for sha, _ in push(base, long)[1]] == [long[:9]])
        check("a push after a breach already on main judges only its own commits", push(long, after_long) == (1, []))
        check("a merge commit pushed to main is judged", [sha for sha, _ in push(base, merged)[1]] == [merged[:9]])
        run("checkout", "-q", "-b", "queued", whole)
        run("commit", "-q", "--allow-empty", "-m", "A pull request title (#63)")
        one_line = run("rev-parse", "HEAD")
        run("checkout", "-q", "-b", "queued-long", whole)
        run("commit", "-q", "--allow-empty", "-m", "A pull request title (#62)\n\nCo-authored-by: Alex <alex@example.invalid>")
        queued = run("rev-parse", "HEAD")
        group = lambda head: {"merge_group": {"base_sha": whole, "head_sha": head}}   # noqa: E731
        check("a queued squash with a body and a co-author trailer fails before it reaches main, a one-line one passes",
              [sha for sha, _ in queued_breaches(group(queued), root)[1]] == [queued[:9]] and queued_breaches(group(one_line), root) == (1, []))
        check("a list without a commit the push names fails, an empty one too",
              pushed_breaches({"before": base, "after": whole, "head_commit": {"id": long}}, root)[1] and pushed_breaches({"before": whole, "after": whole}, root)[1])


def main(argv):
    command = argv[0] if argv else ""
    if command == "selftest":
        return selftest()
    if command == "message" and len(argv) == 2:
        text = "\n".join(line for line in Path(argv[1]).read_text().splitlines() if not line.startswith("#"))
        found = problems(text)
        print("\n".join(found))
        return 1 if found else 0
    handlers = {"title": check_title, "commits": check_commits, "push": check_push, "queue": check_queue}
    if command in handlers:
        return handlers[command]()
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
