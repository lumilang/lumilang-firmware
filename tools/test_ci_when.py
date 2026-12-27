#!/usr/bin/env python3
"""ci_when runs where it can break and says so where it does not. @req CI-12"""
import functools
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

TOOL = Path(__file__).resolve().parent / "ci_when.py"
ROOT = TOOL.parent.parent


def arguments(base, paths, command, steps, traced, performance, kept):
    """ci_when's command line: the options, PATHs, then --check or `-- COMMAND`."""
    options = (["--performance"] if performance else []) + (["--base", base] if base else []) + (["--traced"] if traced else [])
    options += [word for named in steps if named for word in ("--step", named)] + [word for tree in kept for word in ("--kept", tree)]
    return [sys.executable, str(TOOL), *options, *paths, *(["--check"] if command == "--check" else ["--", *command.split()])]


def run(base, paths, command="echo ran", step="", directory=ROOT, traced=False, path="", event="", performance=False, environment=None,
        both=False, kept=()):
    """(status, stdout), or stdout and stderr with both. `step` is one JOB/NAME or a tuple of them. `environment` adds to the env,
    which has no CI event of its own."""
    steps = (step,) if isinstance(step, str) else step
    plain = {name: value for name, value in os.environ.items() if name not in ("CI_BASE_SHA", "GITHUB_EVENT_PATH", "GITHUB_EVENT_NAME")}
    plain.update({"PYTHONPATH": path} if path else {})
    plain.update({"GITHUB_EVENT_PATH": event} if event else {})
    result = subprocess.run(arguments(base, paths, command, steps, traced, performance, kept), capture_output=True, text=True, cwd=directory,
                            env={**plain, **(environment or {})})
    return result.returncode, result.stdout + (result.stderr if both else "")


FLOW = """jobs:
  a:
    steps:
      - {name: s, run: "true"}
      - parallel:
          - {name: p, run: "true"}
      - {name: t, run: "true"}
"""


def step_cases():
    """--step against a throwaway repository: an edit of the step runs it, an edit of another does not."""
    with tempfile.TemporaryDirectory(prefix="ci-when-") as scratch:
        def commit(text, on=None):
            if on:
                subprocess.run(["git", "checkout", "-q", on], cwd=scratch, check=True)
            Path(scratch, ".github/workflows").mkdir(parents=True, exist_ok=True)
            Path(scratch, ".github/workflows/build.yml").write_text(text)
            subprocess.run(["git", "add", "-A"], cwd=scratch, check=True)
            subprocess.run(["git", "-c", "user.email=t@t", "-c", "user.name=t", "commit", "-q", "-m", "x"], cwd=scratch, check=True)
            return subprocess.run(["git", "rev-parse", "HEAD"], cwd=scratch, capture_output=True, text=True, check=True).stdout.strip()
        subprocess.run(["git", "init", "-q"], cwd=scratch, check=True)
        base = commit(FLOW)
        commit(FLOW.replace('name: s, run: "true"', 'name: s, run: "false"'), on=base)
        yield "its own step edited: runs", run(base, ["x/"], step="a/s", directory=scratch), lambda status, out: out.strip() == "ran"
        yield "another step edited: skips", run(base, ["x/"], step="a/t", directory=scratch), lambda status, out: out.startswith("skipped:")
        commit(FLOW.replace('name: p, run: "true"', 'name: p, run: "false"'), on=base)
        yield "a parallel member edited: runs", run(base, ["x/"], step="a/p", directory=scratch), lambda status, out: out.strip() == "ran"
        yield "a step build.yml no longer has: exits 2", run(base, ["x/"], step="a/gone", directory=scratch), lambda status, out: status == 2
        yield ("two steps named, one edited: runs", run(base, ["x/"], step=("a/s", "a/p"), directory=scratch),
               lambda status, out: out.strip() == "ran")
        yield ("two steps named, neither edited: skips, naming both", run(base, ["x/"], step=("a/s", "a/t"), directory=scratch),
               lambda status, out: out.startswith("skipped:") and "a/s, the step a/t as it was" in out)
        yield "its job edited: runs", run(base, ["x/", "--job", "a"], directory=scratch), lambda status, out: out.strip() == "ran"
        yield "a job build.yml no longer has: exits 2", run(base, ["x/", "--job", "gone"], directory=scratch), lambda status, out: status == 2
        yield ("two steps named, one gone: exits 2", run(base, ["x/"], step=("a/s", "a/gone"), directory=scratch), lambda status, out: status == 2)
        yield ("--check on a step build.yml no longer has: exits 0, so the step runs",
               run(base, ["x/"], "--check", step="a/gone", directory=scratch), lambda status, out: status == 0)
        blocker = Path(scratch, "noyaml")
        blocker.mkdir()
        (blocker / "yaml.py").write_text("raise ImportError('no PyYAML here')\n")
        yield ("no PyYAML, as on the IDF image: a step whose build.yml may have changed runs",
               run(base, ["x/"], step="a/t", directory=scratch, path=str(blocker)), lambda status, out: out.strip() == "ran")


def git_in(scratch, *args):
    """git in a throwaway repository, as an identity of its own; its stdout."""
    return subprocess.run(["git", "-c", "user.email=t@t", "-c", "user.name=t", *args], cwd=scratch, check=True,
                          capture_output=True, text=True).stdout.strip()


def commit_file(scratch, path, text):
    """Write `text` to `path` in a throwaway repository and commit it; the new HEAD."""
    Path(scratch, path).parent.mkdir(exist_ok=True)
    Path(scratch, path).write_text(text)
    git_in(scratch, "add", "-A")
    git_in(scratch, "commit", "-q", "-m", path)
    return git_in(scratch, "rev-parse", "HEAD")


def merge_cases():
    """A pull request whose event base.sha predates the main GitHub merged it onto: only the PR's own change counts."""
    with tempfile.TemporaryDirectory(prefix="ci-when-") as scratch:
        in_scratch = functools.partial(git_in, scratch)
        def commit(name, on=None):
            if on:
                in_scratch("checkout", "-q", on)
            Path(scratch, name).mkdir(exist_ok=True)
            Path(scratch, name, "f").write_text(name)
            in_scratch("add", "-A")
            in_scratch("commit", "-q", "-m", name)
            return in_scratch("rev-parse", "HEAD")
        in_scratch("init", "-q")
        stale = commit("base")
        main, head = commit("main", stale), commit("pr", stale)
        # GitHub's merge commit: the base branch first, the PR head second.
        merge = in_scratch("commit-tree", in_scratch("merge-tree", "--write-tree", main, head), "-p", main, "-p", head, "-m", "merge")
        own = in_scratch("commit-tree", in_scratch("merge-tree", "--write-tree", head, main), "-p", head, "-p", main, "-m", "main merged in")
        event = Path(scratch, "event.json")
        def pull(at, base=stale, pull_head=head):
            in_scratch("checkout", "-q", at)
            event.write_text('{"pull_request": {"base": {"sha": "%s"}, "head": {"sha": "%s"}}}' % (base, pull_head))
            return str(event)
        yield ("a stale base.sha on GitHub's merge commit: main's own change since it skips",
               run(stale, ["main/"], directory=scratch, event=pull(merge)), lambda status, out: out.startswith("skipped:"))
        yield ("a stale base.sha on GitHub's merge commit: the PR's own change runs",
               run(stale, ["pr/"], directory=scratch, event=pull(merge)), lambda status, out: out.strip() == "ran")
        yield ("a base other than the event's is taken as given",
               run(stale, ["main/"], directory=scratch, event=pull(merge, base=main)), lambda status, out: out.strip() == "ran")
        yield ("a head that merged main in, checked out as itself, keeps base.sha",
               run(stale, ["main/"], directory=scratch, event=pull(own, pull_head=own)), lambda status, out: out.strip() == "ran")
        yield ("no event (a push, a lab): base is taken as given",
               run(stale, ["main/"], directory=scratch), lambda status, out: out.strip() == "ran")


def reads_cases():
    """--reads FILE: the paths it lists are reads, and so is FILE itself."""
    with tempfile.TemporaryDirectory(prefix="ci-when-") as scratch:
        in_scratch = functools.partial(git_in, scratch)
        commit = functools.partial(commit_file, scratch)
        in_scratch("init", "-q")
        first = commit("reads.txt", "# the shared list\nsrc/   # what the step reads\n")
        second = commit("src/a.c", "a change")
        yield "--reads: a path its file lists is a read", run(first, ["--reads", "reads.txt", "y/"], directory=scratch), lambda status, out: out.strip() == "ran"
        commit("docs/x.md", "a change elsewhere")
        yield ("--reads: a change outside its paths skips", run(second, ["--reads", "reads.txt", "y/"], directory=scratch),
               lambda status, out: out.startswith("skipped:"))
        third = in_scratch("rev-parse", "HEAD")
        commit("reads.txt", "src/\nlib/\n")
        yield "--reads: an edit of its file runs", run(third, ["--reads", "reads.txt", "y/"], directory=scratch), lambda status, out: out.strip() == "ran"
        output, fourth = Path(scratch, "output"), in_scratch("rev-parse", "HEAD")
        for base, written in ((fourth, "run=false\n"), (third, "run=false\nrun=true\n")):
            status, _ = run(base, ["--reads", "reads.txt", "--github-output", "y/"], "--check", directory=scratch,
                            environment={"GITHUB_OUTPUT": str(output)})
            yield (f"--check --github-output: exits 0 and appends {written.splitlines()[-1]}",
                   (status, output.read_text()), lambda status, got, written=written: status == 0 and got == written)
        yield ("--reads naming no file: --check exits 0, so the step runs", run(third, ["--reads", "gone.txt", "y/"], "--check", directory=scratch),
               lambda status, out: status == 0)


def pin_cases():
    """A PATH through a link into a submodule: a moved pin runs the step and drops a kept pass; another path does neither."""
    with tempfile.TemporaryDirectory(prefix="ci-when-pin-") as scratch:
        git_in(scratch, "init", "-q")
        Path(scratch, "lumilang").symlink_to("lumilang-engine/lumilang")
        commit_file(scratch, "elsewhere", "1")

        def pin(digit):
            git_in(scratch, "update-index", "--add", "--cacheinfo", f"160000,{digit * 40},lumilang-engine")
            git_in(scratch, "-c", "user.email=t@t", "-c", "user.name=t", "commit", "-q", "-m", "pin")
            return git_in(scratch, "rev-parse", "HEAD")

        first = pin("1")
        yield ("pin: nothing moved: skips", run(first, ["lumilang/examples/"], directory=scratch), lambda status, out: out.startswith("skipped:"))
        pin("2")
        yield ("pin: the engine's pin moved: a step that reads the engine through the link runs",
               run(first, ["lumilang/examples/"], directory=scratch), lambda status, out: out.strip() == "ran")
        yield ("pin: the engine's pin moved: a step that reads nothing of it skips",
               run(first, ["elsewhere"], directory=scratch), lambda status, out: out.startswith("skipped:"))
        read = "import os, sys; sys.path.insert(0, sys.argv[1]); os.chdir(sys.argv[2]); import ci_verdict; " \
               "print(ci_verdict.predicate('a/s', {'paths': ['lumilang/examples/']})('lumilang-engine'))"
        shown = subprocess.run([sys.executable, "-c", read, str(TOOL.parent), scratch], capture_output=True, text=True)
        yield ("pin: a kept pass's inputs hold the pin", (shown.returncode, shown.stdout), lambda status, out: out.strip() == "True")
        read = "import os, sys; sys.path.insert(0, sys.argv[1]); import ci_verdict, ci_when, localgate_scope; os.chdir(sys.argv[2]); " \
               "steps = [key for key, (_, reads, _) in localgate_scope.STEPS.items() if any(read.startswith('lumilang/') for read in reads)]; " \
               "print(len(steps) > 50, all(ci_verdict.predicate('/'.join(key), {'traced': True})('lumilang-engine') and " \
               "ci_when.reads_of('/'.join(key), [], True)('lumilang-engine') for key in steps))"
        shown = subprocess.run([sys.executable, "-c", read, str(TOOL.parent), scratch], capture_output=True, text=True)
        yield ("pin: the kept pass and the kept tree of every traced step that reads the engine hold the pin",
               (shown.returncode, shown.stdout), lambda status, out: out.strip() == "True True")


def kept_cases():
    """--kept: a tree a runner kept from another branch's job is rebuilt although the diff leaves the step's reads alone."""
    with tempfile.TemporaryDirectory(prefix="ci-when-") as scratch:
        in_scratch = functools.partial(git_in, scratch)
        commit = functools.partial(commit_file, scratch)
        def job(base, notes, check=True):
            """One job's build step on this slot: (status, stdout and stderr), the step noted under `notes`."""
            return run(base, ["src/"], "--check" if check else "echo ran", step="j/build", directory=scratch, both=True,
                       environment={"RUNNER_TEMP": str(notes)}, kept=["out"])
        def park(notes, status="success"):
            subprocess.run([sys.executable, str(TOOL.with_name("ci_kept.py")), "park", status, str(Path(scratch, "park"))], cwd=scratch, check=True,
                           capture_output=True, env={**os.environ, "RUNNER_TEMP": str(notes)})
        in_scratch("init", "-q")
        Path(scratch, ".gitignore").write_text("out/\n")
        commit("src/a.c", "other branch")
        Path(scratch, "out").mkdir()
        Path(scratch, "out/bin").write_text("built from the other branch")
        job("", Path(scratch, "t0"))   # the other branch's job, on a push: it runs, then parks its tree
        park(Path(scratch, "t0"))
        base = commit("src/a.c", "this branch")
        head = commit("docs/x.md", "a docs-only change")
        yield ("--kept: a tree parked from other bytes of a read, a diff outside the reads: runs, says why",
               job(base, Path(scratch, "t1")), lambda status, out: status == 0 and "other bytes" in out and "src/a.c" in out)
        Path(scratch, "out/bin").write_text("built from this branch")
        park(Path(scratch, "t1"))
        commit("docs/y.md", "another docs-only change")
        yield ("--kept: the same bytes on every read: skips", job(head, Path(scratch, "t2")),
               lambda status, out: status == 1 and "skipped:" in out)
        yield ("--kept: the command form skips too", job(head, Path(scratch, "t2"), check=False),
               lambda status, out: status == 0 and "skipped:" in out and "ran" not in out.split())
        Path(scratch, "out/bin").write_text("rebuilt by a job that records nothing")
        yield ("--kept: a file under the tree moved since its record: runs", job(head, Path(scratch, "t3")),
               lambda status, out: status == 0 and "changed since its record" in out)
        park(Path(scratch, "t3"), status="failure")
        yield ("--kept: a failed job drops the record: runs", job(head, Path(scratch, "t4")),
               lambda status, out: status == 0 and "no record" in out)
        yield ("--kept without --step: exits 2", run(head, ["src/"], directory=scratch, kept=["out"]), lambda status, out: status == 2)
        def both(notes):   # a step that builds into out/ and reads lib/, which no job on this runner made
            return run(head, ["src/"], "--check", step="j/build", directory=scratch, both=True,
                       environment={"RUNNER_TEMP": str(notes)}, kept=["out", "lib"])
        both(Path(scratch, "t5"))
        park(Path(scratch, "t5"))   # a record of this checkout that holds lib/ as absent
        yield ("--kept: a tree not on this runner, though its record says so too: runs, says why", both(Path(scratch, "t6")),
               lambda status, out: status == 0 and "lib is not on this runner" in out)


def performance_cases(head):
    """--performance: a push, a scheduled run, a dispatch and the label run the gate whatever the diff; an unlabelled pull
    request is judged by its diff; a decision that cannot be made runs the gate."""
    with tempfile.TemporaryDirectory(prefix="ci-when-") as scratch:
        def pull(*labels, readable=True):
            event = Path(scratch, "-".join(labels) + "event.json")
            event.write_text(json.dumps({"pull_request": {"labels": [{"name": name} for name in labels],
                                                          "base": {"sha": head}, "head": {"sha": "0" * 40}}}) if readable else "{")
            return {"GITHUB_EVENT_NAME": "pull_request", "GITHUB_EVENT_PATH": str(event)}
        yield ("--performance on an unlabelled pull request that leaves PATH alone: skips, naming the label",
               run(head, ["tools/"], performance=True, environment=pull("ci")),
               lambda status, out: status == 0 and out.startswith("skipped:") and "run-perf-gates" in out)
        yield ("--performance --check on the same: exits 1", run(head, ["tools/"], "--check", performance=True, environment=pull()),
               lambda status, out: status == 1)
        yield ("--performance on a pull request labelled run-perf-gates: runs although PATH is untouched",
               run(head, ["tools/"], performance=True, environment=pull("ci", "run-perf-gates")), lambda status, out: out.strip() == "ran")
        yield ("--performance with only the issue label perf: skips, that label means something else",
               run(head, ["tools/"], performance=True, environment=pull("perf")), lambda status, out: out.startswith("skipped:"))
        yield ("--performance on a pull request whose labels cannot be read: runs",
               run(head, ["tools/"], performance=True, environment=pull(readable=False)), lambda status, out: out.strip() == "ran")
        yield ("a plain step ignores the label: skips on a labelled pull request",
               run(head, ["tools/"], environment=pull("run-perf-gates")), lambda status, out: out.startswith("skipped:"))
        for event in ("push", "schedule", "workflow_dispatch"):
            yield (f"--performance on a {event} run: runs although the base is given and nothing changed",
                   run(head, ["tools/"], performance=True, environment={"GITHUB_EVENT_NAME": event}),
                   lambda status, out: out.strip() == "ran")


def crash_cases(head):
    """A crash of the decision (here: no git on PATH) runs the step and says so, under --check as exit 0, never as a skip."""
    without_git = {"PATH": ""}
    yield ("a crashed decision under --check: exits 0 and says it crashed",
           run(head, ["tools/"], "--check", environment=without_git, both=True),
           lambda status, out: status == 0 and "crashed" in out and "this step runs" in out)
    yield ("a crashed decision runs the command", run(head, ["tools/"], "/bin/echo ran", performance=True, environment=without_git, both=True),
           lambda status, out: status == 0 and "ran" in out.splitlines())


def logic_step(listing):
    """A traced logic step (tools/logic-reads.json) that reads no build.yml, with a listed directory when `listing`: (name, reads)."""
    reads = json.loads((ROOT / "tools/logic-reads.json").read_text())["steps"]
    for name, patterns in reads.items():
        quiet = "*" not in patterns and not any(read.startswith((".github/", "+")) for read in patterns)
        listed = [read[:-2] for read in patterns if read.endswith("/+") and read.count("/") >= 2]
        if quiet and (listed or not listing):
            return name, patterns, (listed[0] if listed else "")
    raise SystemExit("test_ci_when: tools/logic-reads.json has no logic step to test with")


def listing_cases():
    """A logic step's listed directory: an entry added to it runs the step, an edit of a file the step did not read does not."""
    name, patterns, folder = logic_step(True)
    with tempfile.TemporaryDirectory(prefix="ci-when-") as scratch:
        commit = functools.partial(commit_file, scratch)
        git_in(scratch, "init", "-q")
        Path(scratch, folder).mkdir(parents=True)
        base = commit(f"{folder}/zz-unread.txt", "one")
        step = f"logic/{name}"
        commit(f"{folder}/zz-unread.txt", "two")
        yield (f"a logic step whose trace listed {folder}/: an edit of a file it never read skips",
               run(base, [], "--check", step=step, traced=True, directory=scratch), lambda status, out: status == 1)
        commit(f"{folder}/zz-new.txt", "new")
        yield (f"a logic step whose trace listed {folder}/: a file added there runs it",
               run(base, [], "--check", step=step, traced=True, directory=scratch), lambda status, out: status == 0)
        middle = git_in(scratch, "rev-parse", "HEAD")
        Path(scratch, folder, "zz-sub").mkdir()
        commit(f"{folder}/zz-sub/x.txt", "deeper")
        yield (f"a logic step whose trace listed {folder}/: a directory added there runs it",
               run(middle, [], "--check", step=step, traced=True, directory=scratch), lambda status, out: status == 0)
        deeper = git_in(scratch, "rev-parse", "HEAD")
        git_in(scratch, "rm", "-q", f"{folder}/zz-sub/x.txt")
        git_in(scratch, "commit", "-q", "-m", "x")
        yield (f"a logic step whose trace listed {folder}/: a directory emptied there by a removal runs it",
               run(deeper, [], "--check", step=step, traced=True, directory=scratch), lambda status, out: status == 0)


def frame_cases():
    """A traced logic step judges a build.yml edit by its own text and its job's frame: settings, ungated steps, workflow env."""
    name, _, _ = logic_step(False)
    flow = {"env": {"TOP": "1"}, "jobs": {"logic": {"env": {"JOB": "1"}, "steps": [
        {"name": "set-up", "run": "true"},
        {"name": name, "run": f"python3 tools/ci_when.py --step 'logic/{name}' --traced --check || exit 0"},
        {"name": "another traced step", "run": "python3 tools/ci_when.py --step 'logic/another traced step' --traced --check || exit 0"}]}}}
    with tempfile.TemporaryDirectory(prefix="ci-when-") as scratch:
        git_in(scratch, "init", "-q")
        Path(scratch, ".github/workflows").mkdir(parents=True)
        base = commit_file(scratch, ".github/workflows/build.yml", json.dumps(flow))
        step = f"logic/{name}"
        def edited(change):
            git_in(scratch, "checkout", "-q", base)
            changed = json.loads(json.dumps(flow))
            change(changed)
            commit_file(scratch, ".github/workflows/build.yml", json.dumps(changed))
            return run(base, [], "--check", step=step, traced=True, directory=scratch)
        yield ("a traced logic step: another traced step's edit skips it",
               edited(lambda flow: flow["jobs"]["logic"]["steps"][2].update(run=flow["jobs"]["logic"]["steps"][2]["run"] + "; false")),
               lambda status, out: status == 1)
        yield ("a traced logic step: another step that loses its gate is the job's frame, and runs it",
               edited(lambda flow: flow["jobs"]["logic"]["steps"][2].update(run="false")), lambda status, out: status == 0)
        yield ("a traced logic step: its own edit runs it",
               edited(lambda flow: flow["jobs"]["logic"]["steps"][1].update(run="false")), lambda status, out: status == 0)
        yield ("a traced logic step: an edit of an ungated step before it runs it",
               edited(lambda flow: flow["jobs"]["logic"]["steps"][0].update(run="false")), lambda status, out: status == 0)
        yield ("a traced logic step: an edit of the job's env runs it",
               edited(lambda flow: flow["jobs"]["logic"]["env"].update(JOB="2")), lambda status, out: status == 0)
        yield ("a traced logic step: an edit of the workflow's env runs it",
               edited(lambda flow: flow["env"].update(TOP="2")), lambda status, out: status == 0)
        yield ("a traced logic step: an edit of another job skips it",
               edited(lambda flow: flow["jobs"].update(other={"steps": [{"name": "x", "run": "true"}]})), lambda status, out: status == 1)


def os_frame_cases():
    """A traced OS step judges a build.yml edit by its own text and its job's frame, which holds every step that builds what the
    tests use; an edit of an action the job uses runs it."""
    test, other = "Nine documents at five geometries lay out the way they did", "An arc's style classes reach the pixel"
    gate = "python3 tools/ci_when.py --step 'os-e2e/{}' --traced --check || exit 0; true"
    flow = {"jobs": {"os-e2e": {"env": {"JOB": "1"}, "steps": [
        {"name": "set-up", "uses": "./.github/actions/os-host-tier"},
        {"name": "The records build the records drivers share is compiled once", "run": gate.format("The records build the records drivers share is compiled once")},
        {"name": "lumilang render_harness builds", "run": gate.format("lumilang render_harness builds")},
        {"name": test, "run": gate.format(test)}, {"name": other, "run": gate.format(other)}]},
        "android": {"steps": [{"name": "a", "run": "true"}]}}}
    with tempfile.TemporaryDirectory(prefix="ci-when-") as scratch:
        git_in(scratch, "init", "-q")
        Path(scratch, ".github/workflows").mkdir(parents=True)
        Path(scratch, ".github/actions/os-host-tier").mkdir(parents=True)
        commit_file(scratch, ".github/actions/os-host-tier/action.yml", "runs: {}")
        base = commit_file(scratch, ".github/workflows/build.yml", json.dumps(flow))
        step = f"os-e2e/{test}"

        def edited(change):
            git_in(scratch, "checkout", "-q", base)
            changed = json.loads(json.dumps(flow))
            change(changed["jobs"])
            commit_file(scratch, ".github/workflows/build.yml", json.dumps(changed))
            return run(base, [], "--check", step=step, traced=True, directory=scratch)
        steps = lambda jobs: jobs["os-e2e"]["steps"]   # noqa: E731
        yield ("an OS step: an edit of another job skips it", edited(lambda jobs: jobs["android"]["steps"][0].update(run="false")),
               lambda status, out: status == 1)
        yield ("an OS step: another test step's edit skips it", edited(lambda jobs: steps(jobs)[4].update(run=steps(jobs)[4]["run"] + "; false")),
               lambda status, out: status == 1)
        yield ("an OS step: its own edit runs it", edited(lambda jobs: steps(jobs)[3].update(run=steps(jobs)[3]["run"] + "; false")),
               lambda status, out: status == 0)
        yield ("an OS step: an edit of a producer it uses runs it", edited(lambda jobs: steps(jobs)[1].update(run=steps(jobs)[1]["run"] + "; false")),
               lambda status, out: status == 0)
        yield ("an OS step: an edit of a shared build it uses runs it", edited(lambda jobs: steps(jobs)[2].update(run=steps(jobs)[2]["run"] + "; false")),
               lambda status, out: status == 0)
        yield ("an OS step: an edit of the job's env runs it", edited(lambda jobs: jobs["os-e2e"]["env"].update(JOB="2")),
               lambda status, out: status == 0)
        git_in(scratch, "checkout", "-q", base)
        commit_file(scratch, ".github/actions/os-host-tier/action.yml", "runs: {using: composite}")
        yield ("an OS step: an edit of the action the job sets up with runs it", run(base, [], "--check", step=step, traced=True, directory=scratch),
               lambda status, out: status == 0)


def reuse_cases():
    """On a pull request a step that passed on these exact inputs reports that pass (ci_verdict.py); a read changed since,
    a producer's read changed, a failed cache look-up, or a push runs it."""
    step = "logic/Plugin logic"
    with tempfile.TemporaryDirectory(prefix="ci-when-reuse-") as scratch:
        git_in(scratch, "init", "-q")
        first = commit_file(scratch, "x/a", "1")
        commit_file(scratch, "p/a", "1")
        runner_temporary = Path(scratch, "temp")
        verdicts = runner_temporary / "ci-verdict"
        context = {"job": "logic", "matrix": "null", "runner": "r", "run": "RUN-1", "job_url": "JOB-1",
                   "steps": {"Plugin logic": ["logic/Producer"]}, "producers": {"logic/Producer": {"traced": False, "paths": ["p/"], "reads": []}}}
        verdicts.mkdir(parents=True)
        (verdicts / "context.json").write_text(json.dumps(context))
        pull = {"RUNNER_TEMP": str(runner_temporary), "GITHUB_EVENT_NAME": "pull_request"}

        def again(environment=pull, base=""):
            return run(base, ["x/"], step=step, directory=scratch, environment=environment, both=True)

        def keep():
            """What the keep step does after a job that passed: the pending passes become the restored file."""
            records = {json.loads(path.read_text())["step"]: json.loads(path.read_text()) for path in (verdicts / "pending").glob("*.json")}
            (verdicts / "kept").mkdir(exist_ok=True)
            (verdicts / "kept" / "bundle.json").write_text(json.dumps({"steps": records}))
            for path in (verdicts / "pending").glob("*.json"):
                path.unlink()

        yield "reuse: nothing kept yet, so it runs", again(), lambda status, out: out.splitlines()[0] == "ran"
        keep()
        yield "reuse: the same inputs on the next head report the kept pass", again(), \
            lambda status, out: out.startswith("skipped: it passed on these exact inputs in RUN-1")
        commit_file(scratch, "elsewhere", "1")
        commit_file(scratch, "tools/ci_unrelated.py", "1")
        yield "reuse: a file it does not read changed, a CI tool outside the gate too, so it still reports the pass", again(), \
            lambda status, out: out.startswith("skipped: it passed")
        commit_file(scratch, "tools/ci_when.py", "1")
        yield "reuse: the gate's own code changed, so it runs", again(), lambda status, out: out.splitlines()[0] == "ran"
        keep()
        second = commit_file(scratch, "x/a", "2")
        yield "reuse: a file it reads changed, so it runs", again(), lambda status, out: out.splitlines()[0] == "ran"
        keep()
        commit_file(scratch, "p/a", "2")
        yield "reuse: a producer before it read a changed file, so it runs", again(), lambda status, out: out.splitlines()[0] == "ran"
        keep()
        yield "reuse: kept again, it reports the pass", again(), lambda status, out: out.startswith("skipped: it passed")
        commit_file(scratch, "x/b", "1")
        yield "reuse: against a base its reads differ from, it runs", again(base=first), lambda status, out: out.splitlines()[0] == "ran"
        keep()
        yield "reuse: the same base again reports the pass", again(base=first), lambda status, out: out.startswith("skipped: it passed")
        yield "reuse: a base whose reads differ from the kept one runs it", again(base=second), lambda status, out: out.splitlines()[0] == "ran"
        keep()
        yield "reuse: kept on that base, it reports the pass", again(base=second), lambda status, out: out.startswith("skipped: it passed")
        yield "reuse: a push never reads a kept pass", again({**pull, "GITHUB_EVENT_NAME": "push"}, base=second), \
            lambda status, out: out.splitlines()[0] == "ran"
        (verdicts / "kept" / "bundle.json").write_text("")
        yield "reuse: a failed cache look-up (nothing restored) runs it", again(base=second), lambda status, out: out.splitlines()[0] == "ran"
    yield ("ci_verdict, which keeps and reads the passes, is shown able to fail",
           (subprocess.run([sys.executable, str(ROOT / "tools/ci_verdict.py"), "selftest"], capture_output=True, text=True).returncode, ""),
           lambda status, out: status == 0)


def git(*args):
    r = subprocess.run(["git", *args], capture_output=True, text=True, cwd=ROOT)
    return r.stdout.split() if r.returncode == 0 else []


head = git("rev-parse", "HEAD")[0]
parent = git("rev-parse", "HEAD~1")
changed = git("diff", "--name-only", "HEAD~1", "HEAD")
cases = [
    ("no base: runs", run("", ["nothing/"]), lambda rc, out: out.strip() == "ran"),
    ("unreadable base: runs", run("0" * 40, ["nothing/"]), lambda rc, out: out.strip() == "ran"),
    ("nothing changed since HEAD: skips, says why", run(head, ["tools/"]), lambda rc, out: rc == 0 and out.startswith("skipped:")),
    ("its exit status is the command's", run("", ["x/"], "false"), lambda rc, out: rc == 1),
]
if parent and changed:
    cases.append(("a changed path: runs", run(parent[0], [changed[0]]), lambda rc, out: out.strip() == "ran"))
cases += list(step_cases())
cases += list(merge_cases())
cases += list(pin_cases())
cases += list(kept_cases())
cases += list(reads_cases())
cases += list(performance_cases(head))
cases += list(crash_cases(head))
cases += list(listing_cases())
cases += list(frame_cases())
cases += list(os_frame_cases())
cases += list(reuse_cases())
TRACED = "os-e2e/Nine documents at five geometries lay out the way they did"
cases += [("--check on a diff outside its traced reads: exits 1, says why", run(head, [], "--check", step=TRACED, traced=True),
           lambda status, out: status == 1 and out.startswith("skipped:")),
          ("--check with no base: exits 0, so the step runs", run("", [], "--check", step=TRACED, traced=True),
           lambda status, out: status == 0),
          ("--traced on a step nothing traced: runs, it is never skipped", run(head, [], step="os-e2e/no such step", traced=True),
           lambda status, out: status == 0 and out.strip() == "ran"),
          ("--check on a step nothing traced: exits 0, so the step runs", run(head, [], "--check", step="os-e2e/no such step", traced=True),
           lambda status, out: status == 0)]
cases.append(("ci_workflow, the one reader of build.yml, is shown able to fail",
              (subprocess.run([sys.executable, str(ROOT / "tools/ci_workflow.py"), "selftest"], capture_output=True, text=True).returncode, ""),
              lambda status, out: status == 0))
bad = [name for name, got, ok in cases if not ok(*got)]
for name, _, _ in cases:
    print(("FAIL " if name in bad else "ok   ") + name)
sys.exit(1 if bad else 0)
