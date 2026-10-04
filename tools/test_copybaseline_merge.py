#!/usr/bin/env python3
"""
Two branches that each paste new duplicate blocks and `copycheck record` merge
without a conflict, and the merged baseline still checks clean; the same two
branches conflict when `.gitattributes` does not say merge=union, so the test
is shown able to fail. One branch also removes a duplicate, so the merge
brings back a stale fingerprint, which `check` accepts. Real jscpd, scratch
git repository: `python3 tools/test_copybaseline_merge.py`.

@req CI-10
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
import copycheck as cc  # noqa: E402

BASELINE = "tools/copy-baseline.txt"
PAIRS = 4  # per branch: enough new lines that two sorted insertions land in one gap


def git(cwd, *args, check=True):
    r = subprocess.run(["git", "-C", str(cwd), *args], capture_output=True, text=True)
    if check and r.returncode:
        sys.exit(f"git {' '.join(args)}: {r.stderr.strip()}")
    return r


def block(tag):
    """Six lines of code, 50+ tokens, unlike every other tag's."""
    return (f"def {tag}(w):\n"
            f"    for slot in w.{tag}_slots:\n"
            f"        if slot.{tag}_owner is None:\n"
            f"            slot.assign(owner=w.name, retries=w.retries + len('{tag}'))\n"
            f"            continue\n"
            f"        slot.finish(owner=w.name, reason='{tag} template')\n"
            f"        w.{tag}_slots.remove(slot)\n")


def paste(repo, branch, tags):
    for t in tags:
        for side in "12":
            (repo / f"{branch}_{t}_{side}.py").write_text(block(t))


def record_and_commit(repo, msg):
    git(repo, "add", "-A")  # tracked_files reads the index
    cc._record_at(repo, cc.tracked_files(repo), repo / BASELINE)
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", msg)


def scenario(attributes):
    """Merge branch b into a; return (merge exit status, repo kept alive, tmp)."""
    tmp = tempfile.TemporaryDirectory()
    repo = Path(tmp.name)
    git(repo, "init", "-q", "-b", "main")
    for k, v in (("user.name", "t"), ("user.email", "t@example.com")):
        git(repo, "config", k, v)
    (repo / "tools").mkdir()
    (repo / ".gitattributes").write_text(attributes)
    paste(repo, "base", ["old1", "old2", "old3"])
    git(repo, "add", "-A")
    record_and_commit(repo, "base")
    for name in "ab":
        git(repo, "checkout", "-q", "-b", name, "main")
        paste(repo, name, [f"{name}new{i}" for i in range(PAIRS)])
        if name == "b":  # b also removes a pair, a keeps it
            for side in "12":
                (repo / f"base_old1_{side}.py").unlink()
        record_and_commit(repo, name)
    git(repo, "checkout", "-q", "a")
    merged = git(repo, "merge", "-q", "--no-edit", "b", check=False)
    return merged.returncode, repo, tmp


def main():
    attrs = (ROOT / ".gitattributes").read_text()
    have = git(ROOT, "check-attr", "merge", "--", BASELINE).stdout.strip()
    assert have.endswith(": merge: union"), f"{BASELINE} is not merge=union: {have!r}"

    rc, repo, tmp = scenario(attrs)
    with tmp:
        assert rc == 0, "two branches that each recorded new pairs stopped on a conflict"
        new, gone, _o, _n, _r = cc._diff_against_baseline(
            repo, cc.tracked_files(repo), repo / BASELINE)
        assert not new, f"the merged baseline does not cover the merged tree: {len(new)} new"
        assert len(gone) == 1, f"expected the one stale fingerprint b dropped, got {len(gone)}"
    print(f"ok    two branches each recording {PAIRS} new pairs merge clean; the merge "
          "checks clean with one stale fingerprint")

    rc, _repo, tmp = scenario("")
    with tmp:
        assert rc != 0, "without the attribute the scenario merged cleanly, so it proves nothing"
    print("ok    the same two branches conflict without the attribute (able to fail)")


if __name__ == "__main__":
    main()
