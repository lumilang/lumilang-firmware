#!/usr/bin/env python3
"""tools/ci_apt.sh and the logic job's ruff repair run against fakes, a mutant of each part goes red, and the
runner image holds what CI asks for. @req CI-51"""
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import ci_workflow  # noqa: E402

HELPER = ROOT / "tools/ci_apt.sh"
RUFF_STEP = "Python, as far as a reader can check it"
BOUND = "0.1"   # the helper's bound in the hanging cases, seconds
HANG = 1.5      # seconds a fake apt-get hangs: a helper that ends sooner has bounded it

FAKES = {
    "dpkg-query": 'echo "dpkg-query $*" >> "$FAKE_DIR/calls"\n'
                  'grep -qx -- "${!#}" "$FAKE_DIR/installed" && { echo "ii "; exit 0; }\nexit 1\n',
    "dpkg": 'echo "dpkg $*" >> "$FAKE_DIR/calls"\n'
            '[ "$1" = --audit ] && [ -e "$FAKE_DIR/half-done" ] && echo "half-installed packages"\nexit 0\n',
    "sudo": 'echo "sudo $*" >> "$FAKE_DIR/calls"\nexec "$@"\n',
    "apt-get": 'echo "apt-get $*" >> "$FAKE_DIR/calls"\n'
               'verb=; for word in "$@"; do case "$word" in update|install) verb=$word ;; esac; done\n'
               'case "$FAKE_MIRROR:$verb" in dead:*|update-dead:update) exec sleep ' + str(HANG) + ' ;;\n'
               '  refused:install) echo "E: Failed to fetch http://archive.ubuntu.com/x.deb  Connection failed [IP: 91.189.92.22 80]" >&2; exit 100 ;;\n'
               '  typo:install) echo "E: Unable to locate package $word" >&2; exit 100 ;;\n'
               '  locked:install) echo "E: Could not get lock /var/lib/apt/lists/lock. It is held by process 8171 (apt-get)" >&2; exit 100 ;; esac\n'
               'if [ "$verb" = install ]; then\n'
               '  case " $* " in *" --no-download "*) [ -e "$FAKE_DIR/cached" ] || exit 100 ;; esac\n'
               '  after=0; for word in "$@"; do\n'
               '    [ "$after" = 1 ] && case "$word" in -*) ;; *) echo "$word" >> "$FAKE_DIR/installed" ;; esac\n'
               '    [ "$word" = install ] && after=1\n'
               '  done\n'
               'fi\nexit 0\n',
    "ps": '[ -z "$FAKE_STALE" ] || echo "$FAKE_STALE"\nexit 0\n',
    "ruff": 'if [ -e "$FAKE_DIR/repaired" ] || [ "$FAKE_RUFF" = good ]; then echo "ruff $*" >> "$FAKE_DIR/calls"; exit 0; fi\n'
            'echo "ruff: Permission denied" >&2\nexit 126\n',
    "pip": 'echo "pip $*" >> "$FAKE_DIR/calls"\n[ "$FAKE_PIP" = repairs ] && touch "$FAKE_DIR/repaired"\nexit 0\n',
}


class Scratch:
    """A directory of fake commands and their call log; run() puts them first on PATH."""

    def __init__(self, directory, installed=()):
        self.directory = Path(directory)
        (self.directory / "bin").mkdir()
        for name, body in FAKES.items():
            fake = self.directory / "bin" / name
            fake.write_text("#!/bin/bash\n" + body)
            fake.chmod(0o755)
        (self.directory / "installed").write_text("".join(f"{package}\n" for package in installed))
        (self.directory / "calls").write_text("")
        self.snippet_path = self.directory / "99ci-apt"

    def calls(self):
        return (self.directory / "calls").read_text().splitlines()

    def snippet(self):
        return self.snippet_path.read_text() if self.snippet_path.exists() else ""

    def run(self, command, environment=None):
        """(status, stdout and stderr, seconds)."""
        settings = {"PATH": f"{self.directory / 'bin'}:/usr/bin:/bin", "HOME": str(self.directory), "FAKE_DIR": str(self.directory),
                    "CI_APT_CONF": str(self.snippet_path), "CI_APT_CACHE": str(self.directory / "no-cache"), "CI_APT_SECONDS": BOUND,
                    "FAKE_MIRROR": "up", "FAKE_RUFF": "broken", "FAKE_PIP": "", "FAKE_STALE": "", **(environment or {})}
        started = time.monotonic()
        result = subprocess.run(command, capture_output=True, text=True, cwd=ROOT, env=settings, timeout=60)
        return result.returncode, result.stdout + result.stderr, time.monotonic() - started


def package_manager_calls(scratch, verb):
    """The numbered log lines of an apt-get call with that verb."""
    return [(number, line) for number, line in enumerate(scratch.calls()) if line.startswith("apt-get") and f" {verb}" in line]


def nothing_missing_case(scratch, helper):
    status, _, _ = scratch.run([helper, "present", "also-present"])
    yield ("every package installed: exit 0, no apt-get, no snippet", status == 0 and not scratch.snippet_path.exists()
           and not [line for line in scratch.calls() if line.startswith(("apt-get", "sudo"))])


def one_missing_cases(scratch, helper):
    status, _, _ = scratch.run([helper, "--no-install-recommends", "present", "absent"])
    updates, installs = package_manager_calls(scratch, "update"), package_manager_calls(scratch, "install")
    yield ("one missing: update, then install of it alone with the caller's flag", status == 0 and len(updates) == 1 and len(installs) == 1
           and updates[0][0] < installs[0][0] and installs[0][1].endswith("-y -qq --no-install-recommends absent"))
    yield ("the install waits for a dpkg lock", bool(installs) and "DPkg::Lock::Timeout=60" in installs[0][1])
    snippet = scratch.snippet()
    yield ("the snippet forces IPv4", 'Acquire::ForceIPv4 "true"' in snippet)
    yield ("the snippet retries", re.search(r'Acquire::Retries "[1-9]', snippet) is not None)
    yield ("the snippet shortens the timeout", re.search(r'Acquire::http::Timeout "(\d|1\d|20)"', snippet) is not None)


def repeat_cases(scratch, helper):
    scratch.run([helper, "another-absent"])
    yield ("the snippet is written once across two installs", len([line for line in scratch.calls() if line.startswith("sudo tee")]) == 1)
    (scratch.directory / "half-done").write_text("")
    scratch.run([helper, "third-absent"])
    calls = scratch.calls()
    last_package_call = max(number for number, line in enumerate(calls) if line.startswith("apt-get"))
    yield ("a half-done dpkg is finished before apt-get runs", "dpkg --configure -a" in calls and calls.index("dpkg --configure -a") < last_package_call)
    yield ("no package: exit 2", scratch.run([helper])[0] == 2)


def stale_cases(scratch, helper):
    """A listed apt-get older than three bounds (300 s at CI_APT_SECONDS=100) is ended before the install; a younger one is left."""
    scratch.run([helper, "absent"], {"CI_APT_SECONDS": "100", "FAKE_STALE": "4194303 100 S apt-get"})
    yield ("an apt-get younger than three bounds is left running", not [line for line in scratch.calls() if line.startswith("sudo kill")])
    _, output, _ = scratch.run([helper, "other-absent"], {"CI_APT_SECONDS": "100", "FAKE_STALE": "4194303 99999 S apt-get"})
    calls = scratch.calls()
    scratch.run([helper, "zombie-absent"], {"CI_APT_SECONDS": "100", "FAKE_STALE": "4194302 99999 Z apt-get"})
    yield ("a dead apt-get awaiting its parent is not ended", "sudo kill -9 4194302" not in scratch.calls())
    yield ("an apt-get left running by a killed step is ended, and said", "sudo kill -9 4194303" in calls and "ending apt-get 4194303" in output)
    yield ("it is ended before the install runs", [line for line in calls if line.startswith(("sudo kill", "apt-get"))][-3].startswith("sudo kill"))


def cache_case(scratch, helper):
    (scratch.directory / "cache").mkdir()
    scratch.run([helper, "absent"], {"CI_APT_CACHE": str(scratch.directory / "cache")})
    yield ("a runner volume's apt cache is used when it exists",
           f'Dir::Cache::archives "{scratch.directory}/cache/archives"' in scratch.snippet()
           and (scratch.directory / "cache/archives/partial").is_dir())


def runner_image_cases(scratch, helper):
    """On the runner image nothing is installed: a missing package fails at once and names the image."""
    image = {"LUMILANG_RUNNER_IMAGE": "ubuntu"}
    before = len(scratch.calls())
    for flags in ((), ("--optional",)):
        status, output, _ = scratch.run([helper, *flags, "present", "unbaked"], image)
        yield (f"the runner image lacks a package{' (--optional)' if flags else ''}: exit 1, said",
               status == 1 and "::error::the CI runner image lacks unbaked" in output)
    yield ("the runner image holds every package: exit 0", scratch.run([helper, "present"], image)[0] == 0)
    yield ("the runner image never runs apt-get", not [line for line in scratch.calls()[before:] if line.startswith(("apt-get", "sudo"))])


def image_keeps_wheels(dockerfile):
    """(name, passed): each requirements file a job pip-installs has its wheels in the image's offline /opt/wheels."""
    for requirements, kept in ((".github/ci-requirements.txt", "ci-requirements.txt"),
                               ("k8s/esp32-lab/operator/requirements.txt", "operator-requirements.txt")):
        baked = (f"COPY {requirements} /opt/wheels/{kept}\n" in dockerfile
                 and re.search(rf"pip download [^\n]*-d /opt/wheels -r /opt/wheels/{re.escape(kept)}", dockerfile) is not None)
        yield (f"the runner image keeps the wheels of {requirements}, which a job installs with pip offline", baked)


def image_holds_what_ci_asks():
    """(name, passed): the ubuntu pool's image against the packages and pins its jobs name."""
    dockerfile = (ROOT / "k8s/ci-runners/Dockerfile.ubuntu-runner").read_text()
    packages = set(re.sub(r"\\\n", " ", dockerfile.split("apt-get install", 1)[1].split("&& rm -rf", 1)[0]).split())
    # lumilang-fuzz.yml is not read: its pool does not run this image.
    texts = [(ROOT / name).read_text() for name in ("docs/verify_edit.sh", "tools/owner_flows/browser.sh", ".github/workflows/build.yml")]
    asked = set()
    for text in texts:
        for arguments in re.findall(r"^[^#\n]*tools/ci_apt\.sh\"?((?: +[^\s;|&>]+)+)", re.sub(r"\\\n\s*", " ", text), re.MULTILINE):
            asked |= {word for word in arguments.split() if not word.startswith("-")}
    missing = sorted(asked - packages)
    used = set()
    for workflow in (ROOT / ".github").glob("**/*.yml"):
        used |= set(re.findall(r"python-version: *'([0-9]+\.[0-9]+)'", workflow.read_text()))
    absent = sorted(version for version in used if f"/python-{version}." not in dockerfile)
    yield ("the runner image holds every CPython a workflow sets up" + (": lacks " + ", ".join(absent) if absent else ""), bool(used) and not absent)
    yield ("the runner image sets no pip variable that reaches setup-python's own pip", not re.search(r"^ENV .*PIP_NO_INDEX", dockerfile, re.MULTILINE))
    yield from image_keeps_wheels(dockerfile)
    yield ("the runner image holds every package its jobs ask tools/ci_apt.sh for" + (": lacks " + ", ".join(missing) if missing else ""),
           bool(asked) and not missing)
    for name, argument, path, pattern in (
            ("Chrome", "CHROME_VERSION", "docs/verify_edit.sh", r"^CHROME_VERSION=(\S+)$"),
            ("puppeteer-core", "PUPPETEER_VERSION", "k8s/esp32-lab/seed-shared.frag", r"PUPPETEER=([0-9.]+)"),
            ("puppeteer-core off the image", "PUPPETEER_VERSION", "tools/owner_flows/browser.sh", r"puppeteer-core@([0-9.]+)")):
        baked = re.findall(rf"^ARG {argument}=(\S+)$", dockerfile, re.MULTILINE)
        wanted = re.findall(pattern, (ROOT / path).read_text(), re.MULTILINE)
        yield (f"the runner image's {name} is {path}'s", len(baked) == 1 and wanted[:1] == baked)


def logic_cases(helper):
    """(name, passed), lazily: what the helper installs, writes and calls, on a mirror that answers."""
    with tempfile.TemporaryDirectory(prefix="ci-apt-") as directory:
        scratch = Scratch(directory, installed=["present", "also-present"])
        for group in (nothing_missing_case, runner_image_cases, one_missing_cases, repeat_cases, stale_cases):
            yield from group(scratch, helper)
    with tempfile.TemporaryDirectory(prefix="ci-apt-") as directory:
        yield from cache_case(Scratch(directory), helper)


def hang_cases(helper):
    """(name, passed), lazily: what the helper does when the mirror hangs, or answers only from the cache."""
    with tempfile.TemporaryDirectory(prefix="ci-apt-") as directory:
        scratch = Scratch(directory)
        status, output, seconds = scratch.run([helper, "absent"], {"FAKE_MIRROR": "dead"})
        yield ("a mirror that never answers: exit 1 before one hang ends, one runner-fault line",
            status == 1 and seconds < HANG and output.count("::error::runner fault, not code") == 1)
        status, output, _ = scratch.run([helper, "absent"], {"FAKE_MIRROR": "refused"})
        yield ("a mirror that refuses the files: exit 1, one runner-fault line", status == 1 and output.count("runner fault, not code") == 1)
        status, output, _ = scratch.run([helper, "absent"], {"FAKE_MIRROR": "locked"})
        yield ("a lock another apt-get still holds: exit 1, one runner-fault line", status == 1 and output.count("runner fault, not code") == 1)
        status, output, _ = scratch.run([helper, "absent"], {"FAKE_MIRROR": "typo"})
        yield ("a package apt cannot find: exit 1, and the failure is not called a runner fault", status == 1 and "runner fault" not in output
               and "::error::apt-get install absent failed with exit 100" in output)
        status, output, _ = scratch.run([helper, "--optional", "absent"], {"FAKE_MIRROR": "dead"})
        yield ("--optional on a dead mirror: exit 0 and a warning", status == 0 and "::warning::runner fault, not code" in output)
        status, _, seconds = scratch.run([helper, "absent"], {"FAKE_MIRROR": "update-dead"})
        yield ("an update that does not finish and nothing cached: exit 1 at once", status == 1 and seconds < HANG)
        (scratch.directory / "cached").write_text("")
        status, _, _ = scratch.run([helper, "absent"], {"FAKE_MIRROR": "update-dead"})
        yield ("an update that does not finish, the packages cached: they install from the cache",
            status == 0 and any(line.startswith("apt-get") and "--no-download" in line for line in scratch.calls()))


def installing_steps():
    """[(file, step name, step)] for every workflow step of the repository that runs tools/ci_apt.sh."""
    found = []
    for workflow in sorted((ROOT / ".github/workflows").glob("*.yml")):
        document = ci_workflow.parse(workflow.read_text())
        for job in (document.get("jobs") or {}).values():
            found += [(workflow.name, ci_workflow.step_key(step), step) for step in ci_workflow.steps(job)
                      if "tools/ci_apt.sh" in str(step.get("run", ""))]
    return found


def installs_outside_the_helper():
    """Lines of a workflow, composite action or script of CI that call apt-get themselves."""
    files = [*(ROOT / ".github/workflows").glob("*.yml"), *(ROOT / ".github/actions").glob("**/action.yml"), ROOT / "docs/verify_edit.sh"]
    return [f"{file.relative_to(ROOT)}:{number}" for file in files for number, line in enumerate(file.read_text().splitlines(), 1)
            if re.search(r"\bapt(-get)?\s+(-\S+\s+)*(install|update)\b", line) and not line.lstrip().startswith("#")]


def ruff_cases():
    """The logic job's ruff step, taken from build.yml and run against a ruff that does not run until pip reinstalls it."""
    step = next(step for step in ci_workflow.steps(ci_workflow.load(ROOT)["jobs"]["logic"]) if step.get("name") == RUFF_STEP)
    cases = []
    for name, environment, expected_status, expect_pip in (
            ("a ruff that runs: pip is not called", {"FAKE_RUFF": "good"}, 0, False),
            ("a ruff that does not run until pip reinstalls it: reinstalled once, then checked", {"FAKE_PIP": "repairs"}, 0, True),
            ("a ruff pip cannot repair: the step stays red", {}, 126, True)):
        with tempfile.TemporaryDirectory(prefix="ci-ruff-") as directory:
            scratch = Scratch(directory)
            status, _, _ = scratch.run(["bash", "-e", "-c", step["run"]], environment)
            pips = [line for line in scratch.calls() if line.startswith("pip")]
            reinstalled = len(pips) == 1 and "--force-reinstall" in pips[0] and re.search(r"ruff==\d", pips[0]) is not None
            cases.append((name, status == expected_status and bool(pips) == expect_pip and (reinstalled or not pips)
                          and ("ruff check" in scratch.calls() or status != 0)))
    return cases


MUTANTS = (
    ("the helper skips the dpkg check", '[ "${#missing[@]}" -gt 0 ] || exit 0\n', "", logic_cases),
    ("the helper drops the retries", 'Acquire::Retries "3";\n', "", logic_cases),
    ("the helper writes no snippet", "printf '%s\\n' \"$settings\" | $SUDO tee \"$conf\" >/dev/null ||", "true ||", logic_cases),
    ("the helper forgets IPv4", 'Acquire::ForceIPv4 "true";\n', "", logic_cases),
    ("the helper calls every failure a runner fault", '|| cause=""', '|| cause="x"', hang_cases),
    ("the helper leaves a stale apt-get running", "$SUDO kill -9 $stale; }", "true; }", logic_cases),
    ("the helper installs on the runner image", 'if [ -n "${LUMILANG_RUNNER_IMAGE:-}" ]; then', "if false; then", logic_cases),
    ("the helper has no time bound", "$SUDO timeout -k 5 \"$bound\" apt-get", "$SUDO apt-get", hang_cases),
)


def mutant_is_caught(mutant, text):
    """Whether some case of the mutant's suite fails on a copy of the helper with that one part broken."""
    name, old, new, suite = mutant
    if old not in text:
        return f"{name}: the mutant applies", False
    with tempfile.TemporaryDirectory(prefix="ci-apt-mutant-") as directory:
        copy = Path(directory, "ci_apt.sh")
        copy.write_text(text.replace(old, new))
        copy.chmod(0o755)
        return f"{name}: a case goes red", any(not passed for _, passed in suite(str(copy)))


def main():
    results = list(logic_cases(str(HELPER))) + list(hang_cases(str(HELPER)))
    lines = installs_outside_the_helper()
    results.append(("no CI step or script calls apt-get itself" + (": " + ", ".join(lines) if lines else ""), not lines))
    steps = installing_steps()
    results += [(f"{file}: {name} has a timeout of at most three minutes", 0 < (step.get("timeout-minutes") or 0) <= 3)
                for file, name, step in steps]
    results.append(("a step of build.yml installs through tools/ci_apt.sh", any(file == "build.yml" for file, _, _ in steps)))
    results += ruff_cases()
    results += image_holds_what_ci_asks()
    text = HELPER.read_text()
    results += [mutant_is_caught(mutant, text) for mutant in MUTANTS]   # never in threads: a fork holds a script another just wrote, and its exec fails with ETXTBSY
    for name, passed in results:
        print(("ok   " if passed else "FAIL ") + name)
    return 0 if all(passed for _, passed in results) else 1


if __name__ == "__main__":
    sys.exit(main())
