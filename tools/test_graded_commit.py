#!/usr/bin/env python3
"""
.githooks/graded-commit, held to a fixture repository: the commit the
pre-push gate grades is the merge CI builds. A branch that already holds
origin's main is graded as it is; a branch that does not is graded as its
merge with main (both parents, both sides' changes); a branch already in main
has nothing to grade; a branch that does not merge, and an origin that cannot
be fetched, are both refused. A pushed submodule pin is asked of the
submodule's origin, and an origin that fails or hangs refuses rather than
answering from a cached ref. Plain asserts, needs only git and sh:
`python3 tools/test_graded_commit.py`.

@req PLAB-27
"""
import fcntl
import subprocess
import tempfile
import time
from pathlib import Path

LIB = Path(__file__).resolve().parent.parent / ".githooks" / "graded-commit"
STOPPED = 300   # seconds: a stage stopped at its limit returns before this however loaded the runner; a missed stop waits 600+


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

        git(repo, "checkout", "-q", "main")
        (repo / "hooks").mkdir()
        (repo / "hooks" / "post-checkout").write_text("#!/bin/sh\ntouch \"$(git rev-parse --git-common-dir)/ran\"\n")
        (repo / "hooks" / "post-checkout").chmod(0o755)
        for path, text in (("tools/gate.py", "gate\n"), (".github/build.yml", "jobs\n"), ("panel/big.c", "big\n"),
                           ("tools/icon.png", "pointer\n"), ("tools/.gitattributes", "*.png filter=fake\n")):
            (repo / path).parent.mkdir(parents=True, exist_ok=True)
            (repo / path).write_text(text)
        git(repo, "config", "filter.fake.clean", "cat")
        git(repo, "config", "filter.fake.smudge", "'sh -c \"cat >/dev/null; echo ${GIT_LFS_SKIP_SMUDGE:-smudged}\"'")
        git(repo, "add", "tools", ".github", "panel")
        git(repo, "commit", "-q", "-m", "trees")
        gate = git(repo, "rev-parse", "HEAD")
        git(repo, "config", "core.hooksPath", "hooks")
        scratch = tmp / "scratch"
        got = sh(repo, f'. {LIB}; scratch_tree {scratch} {gate}')
        assert got[0] == 0, f"the scratch tree was not made: {got}"
        assert git(scratch, "rev-parse", "HEAD") == gate, "the scratch tree is not at the graded commit"
        assert (scratch / "tools" / "gate.py").is_file() and (scratch / ".github" / "build.yml").is_file(), \
            "the scratch tree lacks the gate's own files"
        assert not (scratch / "panel").exists(), "the scratch tree checked out more than the gate's own files"
        assert not (repo / ".git" / "ran").exists(), "making the scratch tree ran post-checkout and its submodule clones"
        print("ok    the scratch tree holds the gate's own files at the graded commit, with no post-checkout")

        # The filter applies inside the gate's own paths (tools/.gitattributes), so a hook that smudged would show it;
        # a copy of the hook that does not set GIT_LFS_SKIP_SMUDGE must make the same check fail.
        assert (scratch / "tools" / "icon.png").read_text() == "1\n", "an LFS file in the scratch tree was smudged"
        text = LIB.read_text()
        broken = tmp / "graded-commit-smudging"
        broken.write_text(text.replace("GIT_LFS_SKIP_SMUDGE=1", "GIT_LFS_SKIP_SMUDGE="))
        assert broken.read_text() != text, "the hook no longer names GIT_LFS_SKIP_SMUDGE=1: update this check"
        got = sh(repo, f'. {broken}; scratch_tree {tmp / "scratch-smudging"} {gate}')
        assert got[0] == 0 and (tmp / "scratch-smudging" / "tools" / "icon.png").read_text() == "smudged\n", \
            f"the smudge check cannot fail: a hook that smudges passed it: {got}"
        print("ok    an LFS file stays a pointer in the scratch tree, and the check fails against a hook that smudges")

        began = time.monotonic()   # STOPPED bounds sit far under each stuck child's own sleep and far over a loaded runner
        got = sh(repo, f'. {LIB}; bounded 1 "a stuck stage" sh -c "sleep 600 & sleep 600"')
        assert got[0] == 124 and "a stuck stage did not finish in 1s" in got[2] and time.monotonic() - began < STOPPED, \
            f"a stage past its limit was not stopped by name: {got}"
        assert sh(repo, f'. {LIB}; bounded 5 "a quick stage" sh -c "exit 3"')[0] == 3, "a stage's own status was not kept"
        print("ok    a stage past its limit is stopped and named, one within it keeps its own status")

        scratch_location(tmp, repo, gate)
        stage_status(repo)
        no_prompts(tmp, repo)
        upload_limit(tmp, repo)
        pins_asked(tmp, repo)


def scratch_location(sandbox, repository, gate):
    """In a lab (LOCALGATE_TMPDIR set) the scratch worktree is at one fixed path a lab can name to git, made again each
    push; with no LOCALGATE_TMPDIR, or while another hook holds the path, it is a fresh temporary directory."""
    panel = sandbox / "panel"
    panel.mkdir()
    ask = f'LOCALGATE_TMPDIR={panel}; export LOCALGATE_TMPDIR; . {LIB}; scratch_dir; echo "$SCRATCH"'
    assert sh(repository, ask)[1] == str(panel / "prepush-scratch"), "a lab's scratch worktree is not at its fixed path"
    for push in (1, 2):
        got = sh(repository, f'LOCALGATE_TMPDIR={panel}; export LOCALGATE_TMPDIR; . {LIB}; scratch_dir; scratch_tree "$SCRATCH" {gate} && echo ok')
        assert got[1].endswith("ok") and (panel / "prepush-scratch" / "tools" / "gate.py").is_file(), \
            f"push {push}: the fixed scratch worktree was not made, stale from the last push or not: {got}"
    with open(panel / "prepush-scratch.lock", "w") as held:
        fcntl.flock(held, fcntl.LOCK_EX | fcntl.LOCK_NB)
        busy = sh(repository, ask)[1]
    assert busy and busy != str(panel / "prepush-scratch") and Path(busy).is_dir(), \
        f"a second hook was given the path the first one is using: {busy}"
    assert sh(repository, f'unset LOCALGATE_TMPDIR; . {LIB}; scratch_dir; echo "$SCRATCH"')[1].startswith(tempfile.gettempdir()), \
        "with no LOCALGATE_TMPDIR the scratch worktree is not a temporary directory"
    sh(repository, f"git worktree remove --force {panel / 'prepush-scratch'}; git worktree prune; rmdir {busy}")
    print("ok    the scratch worktree is at one fixed path in a lab, a temporary directory otherwise or when it is taken")


def stage_status(repository):
    """A stage killed by a signal before its limit is reported as that, with its status; only a stage the limit stopped
    is reported as past its limit, even when it ignored the first signal and had to be killed."""
    began = time.monotonic()
    got = sh(repository, f". {LIB}; bounded {STOPPED} 'a killed stage' sh -c 'kill -9 $$'")
    assert got[0] == 137 and "a killed stage" in got[2] and "signal 9" in got[2] and "did not finish" not in got[2] \
        and time.monotonic() - began < STOPPED, f"a stage killed by a signal at once was reported as past its limit: {got}"
    print("ok    a stage killed by a signal (an out-of-memory kill) is reported as that, not as a timeout")

    began = time.monotonic()
    got = sh(repository, f". {LIB}; bounded 1 'a stubborn stage' sh -c 'trap \"\" TERM; sleep 600'")
    assert got[0] == 124 and "a stubborn stage did not finish in 1s" in got[2] and 5 < time.monotonic() - began < STOPPED, \
        f"a stage the limit had to kill was not reported as past its limit: {got}"
    print("ok    a stage that ignores the stop and is killed at the limit is still reported as past its limit")


def no_prompts(sandbox, repository):
    """No stage may stop to ask a question nobody can answer: ssh runs with BatchMode (after the user's own ssh
    command), git and credential helpers are told not to prompt, and the stage's limit still applies."""
    asked, hang = sandbox / "ssh-asked", sandbox / "ssh-hang"
    for directory, body in ((asked, 'printf "%s\\n" "$*" >> "$SSH_LOG"; exit 255\n'), (hang, "sleep 1000\n")):
        directory.mkdir()
        (directory / "ssh").write_text("#!/bin/sh\n" + body)
        (directory / "ssh").chmod(0o755)
    log = sandbox / "ssh.log"
    fetch = "unset GIT_SSH_COMMAND; bounded 20 'asking over ssh' git fetch --quiet ssh://git@example.invalid/x.git"
    got = sh(repository, f"PATH={asked}:$PATH SSH_LOG={log}; export SSH_LOG; . {LIB}; {fetch}")
    assert got[0] != 0 and "-o BatchMode=yes" in log.read_text(), f"ssh was not told never to prompt: {got} {log.read_text()}"
    git(repository, "config", "core.sshCommand", "'ssh -i /key'")
    log.unlink()
    sh(repository, f"PATH={asked}:$PATH SSH_LOG={log}; export SSH_LOG; . {LIB}; {fetch}")
    git(repository, "config", "--unset", "core.sshCommand")
    assert "-i /key" in log.read_text() and "-o BatchMode=yes" in log.read_text(), \
        f"the user's own ssh command was dropped or not made non-interactive: {log.read_text()}"
    got = sh(repository, f". {LIB}; bounded 5 'a stage' sh -c 'echo $GIT_TERMINAL_PROMPT $GCM_INTERACTIVE'")
    assert got[1] == "0 never", f"git and credential helpers were not told never to prompt: {got}"
    print("ok    a stage runs with ssh in BatchMode and git told never to prompt, the user's ssh command kept")
    began = time.monotonic()
    got = sh(repository, f"PATH={hang}:$PATH; . {LIB}; bounded 1 'asking over ssh' git fetch --quiet ssh://git@example.invalid/x.git")
    assert got[0] == 124 and "asking over ssh did not finish in 1s" in got[2] and time.monotonic() - began < STOPPED, \
        f"an ssh that never answers was not stopped at the limit: {got}"
    print("ok    an ssh that never answers is still stopped at the stage's limit")


def upload_limit(sandbox, repository):
    """The LFS upload, the one network stage after the gate, has a named limit, is handed the ref list on stdin, and
    is the only way the hook calls git-lfs."""
    for name, body in (("lfs-ok", 'cat > "$LFS_STDIN"\n'), ("lfs-hang", "sleep 1000\n")):
        (sandbox / name).mkdir()
        (sandbox / name / "git-lfs").write_text("#!/bin/sh\n" + body)
        (sandbox / name / "git-lfs").chmod(0o755)
    reference_list, seen = sandbox / "lfs-refs", sandbox / "lfs-seen"
    reference_list.write_text(f"refs/heads/x {'1' * 40} refs/heads/x {'0' * 40}\n")
    got = sh(repository, f"PATH={sandbox / 'lfs-ok'}:$PATH LFS_STDIN={seen}; export LFS_STDIN; . {LIB}; lfs_upload origin url < {reference_list}")
    assert got[0] == 0 and seen.read_text() == reference_list.read_text(), f"the LFS upload was not given the ref list: {got}"
    began = time.monotonic()
    got = sh(repository, f"PATH={sandbox / 'lfs-hang'}:$PATH; . {LIB}; LFS_UPLOAD_SECONDS=1; lfs_upload origin url < {reference_list}")
    assert got[0] == 124 and "LFS" in got[2] and "did not finish in 1s" in got[2] and "push again" in got[2] \
        and time.monotonic() - began < STOPPED, f"an LFS upload that never finishes was not stopped by name: {got}"
    hook = (LIB.parent / "pre-push").read_text().splitlines()
    assert not [line for line in hook if "git lfs" in line and not line.lstrip().startswith("#")], \
        "the hook calls git lfs outside lfs_upload, which has the limit"
    print("ok    the LFS upload is stopped at a named limit, keeps its stdin, and is the hook's only way to git-lfs")


def pins_asked(sandbox, repository):
    """submodule_pins asks the submodule's origin; an origin that hangs or cannot be fetched refuses by name, even
    when a cached ref still holds the pin (its branch since deleted on origin)."""
    sub = sandbox / "suborigin"
    git(sandbox, "init", "-q", "-b", "main", str(sub))
    for key, value in (("user.name", "t"), ("user.email", "t@example.com")):
        git(sub, "config", key, value)
    commit(sub, "a.txt", "a\n")
    git(sub, "checkout", "-q", "-b", "feature")
    pin = commit(sub, "a.txt", "b\n")
    git(sub, "checkout", "-q", "main")
    git(repository, "checkout", "-q", "main")
    git(repository, "-c", "protocol.file.allow=always", "submodule", "add", "-q", str(sub), "sub")
    git(repository / "sub", "fetch", "-q", "origin")
    git(repository / "sub", "checkout", "-q", pin)
    git(repository, "add", "sub")
    git(repository, "commit", "-q", "-m", "pin")
    reference_list = sandbox / "refs"
    reference_list.write_text(f"refs/heads/x {git(repository, 'rev-parse', 'HEAD')} refs/heads/x {'0' * 40}\n")
    ask = f'. {LIB}; REFS={reference_list}; PIN_ASK_SECONDS=1; submodule_pins'
    got = sh(repository, ask)
    assert got[0] == 0 and not got[1], f"a pin its origin has was refused: {got}"
    print("ok    a pin its submodule's origin has passes")

    git(sub, "branch", "-q", "-D", "feature")
    (sandbox / "bin").mkdir()
    (sandbox / "bin" / "git-remote-hang").write_text("#!/bin/sh\nsleep 1000\n")
    (sandbox / "bin" / "git-remote-hang").chmod(0o755)
    git(repository / "sub", "remote", "set-url", "origin", "hang::x")
    began = time.monotonic()
    got = sh(repository, f'PATH={sandbox / "bin"}:$PATH; {ask}')
    assert got[0] != 0 and "asking sub's origin for its pins did not finish in 1s" in got[2] and "sub" in got[1] \
        and time.monotonic() - began < STOPPED, f"a hung origin let a pin through on a cached ref: {got}"
    print("ok    a submodule origin past its limit refuses the push by name, not answered from a cached ref")

    git(repository / "sub", "remote", "set-url", "origin", str(sandbox / "gone"))
    got = sh(repository, ask)
    assert got[0] != 0 and "sub" in got[1], f"an origin that cannot be fetched let a pin through on a cached ref: {got}"
    assert "git -C sub fetch origin" in got[1] and "push again" in got[1], f"the refusal does not say how to retry: {got}"
    print("ok    a submodule origin that cannot be fetched refuses the push, not answered from a cached ref")


if __name__ == "__main__":
    main()
