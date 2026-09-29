#!/usr/bin/env python3
"""
.githooks/graded-commit, held to a fixture repository: the commit the
pre-push gate grades is the merge CI builds. A branch that already holds
origin's main is graded as it is; a branch that does not is graded as its
merge with main (both parents, both sides' changes); a branch already in main
has nothing to grade; a branch that does not merge, and an origin that cannot
be fetched, are both refused. Plain asserts, needs only git and sh:
`python3 tools/test_graded_commit.py`.

@req PLAB-27
"""
import subprocess
import tempfile
from pathlib import Path

LIB = Path(__file__).resolve().parent.parent / ".githooks" / "graded-commit"


def sh(cwd, script):
    r = subprocess.run(["sh", "-c", script], cwd=cwd, capture_output=True, text=True)
    return r.returncode, r.stdout.strip(), r.stderr.strip()


def git(cwd, *args):
    rc, out, err = sh(cwd, "git " + " ".join(args))
    assert rc == 0, f"git {args}: {err}"
    return out


def commit(repo, name, text):
    (repo / name).write_text(text)
    git(repo, "add", name)
    git(repo, "commit", "-q", "-m", name)
    return git(repo, "rev-parse", "HEAD")


def graded(repo, sha, rc, out=None, err="", why=""):
    """Run graded_commit; assert its exit status, its stdout if given, a word of its stderr."""
    got = sh(repo, f'PRE=refs/prepush/test; . {LIB}; graded_commit {sha}')
    assert got[0] == rc and out in (None, got[1]) and err in got[2], f"{why}: {got}"
    return got[1]


def main():
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        origin, repo = tmp / "origin.git", tmp / "work"
        git(tmp, "init", "-q", "--bare", "-b", "main", str(origin))
        git(tmp, "clone", "-q", str(origin), str(repo))
        for k, v in (("user.name", "t"), ("user.email", "t@example.com")):
            git(repo, "config", k, v)
        git(repo, "checkout", "-q", "-b", "main")
        root = commit(repo, "shared.txt", "one\ntwo\nthree\n")
        git(repo, "push", "-q", "origin", "main")

        # a branch cut from main, and main moving on by a file of its own
        git(repo, "checkout", "-q", "-b", "feature")
        head = commit(repo, "feature.txt", "feature\n")
        git(repo, "checkout", "-q", "main")
        tip = commit(repo, "main.txt", "main\n")
        git(repo, "push", "-q", "origin", "main")

        merged, base = graded(repo, head, 0, why="a clean divergence was not merged").split()
        assert base == tip, "the merge was not made against origin's current main"
        assert git(repo, "rev-list", "--parents", "-n1", merged).split() == [merged, head, tip], \
            "the graded commit is not a merge of the head into main"
        assert git(repo, "ls-tree", "--name-only", merged).split() == ["feature.txt", "main.txt", "shared.txt"], \
            "the merge lacks one side's change"
        print("ok    a branch behind main is graded as its merge with main")

        graded(repo, tip, 2, "", why="a commit already in main was not skipped")
        graded(repo, root, 2, "", why="an ancestor of main was not skipped")
        print("ok    a commit main already holds has nothing to grade")

        git(repo, "checkout", "-q", "-b", "ahead", "main")
        ahead = commit(repo, "ahead.txt", "ahead\n")
        graded(repo, ahead, 0, f"{ahead} {tip}", why="a branch that holds main was not graded as itself")
        print("ok    a branch that already holds main is graded as it stands")

        git(repo, "checkout", "-q", "-b", "clash", root)
        clash = commit(repo, "shared.txt", "one\nTWO\nthree\n")
        git(repo, "checkout", "-q", "main")
        commit(repo, "shared.txt", "one\n2\nthree\n")
        git(repo, "push", "-q", "origin", "main")
        graded(repo, clash, 1, "", "conflict: shared.txt", "a branch that does not merge was not refused, naming the file")
        print("ok    a branch that does not merge is refused, naming the file")

        git(repo, "remote", "set-url", "origin", str(tmp / "gone.git"))
        graded(repo, head, 1, "", "cannot fetch", "an unreachable origin did not refuse")
        print("ok    an origin that cannot be fetched refuses, rather than grading a guess")


if __name__ == "__main__":
    main()
