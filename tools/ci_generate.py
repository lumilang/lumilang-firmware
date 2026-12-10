#!/usr/bin/env python3
"""ci_generate - build.yml is generated from the .part files under .github/workflows-src/; edit those. @req CI-41

    python3 tools/ci_generate.py check      exit 1 unless build.yml is what the sources generate
    python3 tools/ci_generate.py resolve    write build.yml from the sources (after a merge or rebase, fix the .part files first)
    python3 tools/ci_generate.py selftest

The sources are every .part file, concatenated in path order: 00-header.part, then each job's directory
(NN-job/00-job.part is the job up to `steps:`, the files after it are its steps in name order). A file may end
anywhere between two steps, or two members of a `parallel:` block. Add a step as a new file between two numbers.
A line `#@ci-verdict look-up` (after a job's checkout) or `#@ci-verdict keep` (at its end) becomes the steps that let
the job's steps reuse a pass on identical inputs (tools/ci_verdict.py).
"""
import argparse
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCES = ".github/workflows-src"
TARGET = ".github/workflows/build.yml"
MARKERS = ("<<<<<<< ", ">>>>>>> ")
FIX = "python3 tools/ci_generate.py resolve"


def generate_parts(root=ROOT):
    """The .part files joined, markers unexpanded; ValueError names a file that holds a merge conflict marker."""
    parts = sorted(Path(root, SOURCES).rglob("*.part"), key=lambda part: part.relative_to(root).as_posix())
    if not parts:
        raise ValueError(f"no .part file under {SOURCES}")
    text = []
    for part in parts:
        body = part.read_text()
        if any(line.startswith(MARKERS) for line in body.split("\n")):
            raise ValueError(f"{part.relative_to(root)} holds an unresolved merge conflict: resolve it, then run `{FIX}`")
        text.append(body)
    return "".join(text)


def generate(root=ROOT):
    """The text of build.yml: the .part files joined, each `#@ci-verdict` marker expanded into its steps (ci_verdict.py)."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import ci_verdict
    return ci_verdict.expand(generate_parts(root))


def check(root=ROOT):
    """None when build.yml is what the sources generate, else the sentence that says what to run."""
    target = Path(root, TARGET)
    if not target.exists() or target.read_text() != generate(root):
        return f"{TARGET} is not what {SOURCES}/ generates: edit the .part files, never build.yml, and run `{FIX}`"
    return None


def selftest():
    failures = []
    with tempfile.TemporaryDirectory(prefix="ci-gen-") as scratch:
        sources = Path(scratch, SOURCES)
        (sources / "010-a").mkdir(parents=True)
        (sources / "00-header.part").write_text("jobs:\n")
        (sources / "010-a/00-job.part").write_text("  a:\n    steps:\n")
        (sources / "010-a/010-s.part").write_text("      - run: x\n")
        Path(scratch, TARGET).parent.mkdir(parents=True)
        Path(scratch, TARGET).write_text(generate(scratch))
        if generate(scratch) != "jobs:\n  a:\n    steps:\n      - run: x\n":
            failures.append("the parts are joined in path order")
        if check(scratch) is not None:
            failures.append("a generated file passes")
        (sources / "010-a/005-new.part").write_text("      - run: w\n")
        if check(scratch) is None or FIX not in check(scratch):
            failures.append("a source edit with build.yml left behind fails, naming the command")
        Path(scratch, TARGET).write_text(generate(scratch))
        if check(scratch) is not None:
            failures.append("resolving makes the check pass")
        (sources / "010-a/010-s.part").write_text("<<<<<<< HEAD\n      - run: x\n=======\n      - run: y\n>>>>>>> main\n")
        try:
            generate(scratch)
            failures.append("a conflict marker in a source is refused")
        except ValueError as error:
            if "010-a/010-s.part" not in str(error):
                failures.append("a refused conflict names its file")
    print("ci_generate selftest:", "ok" if not failures else "; ".join(failures))
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("command", choices=("check", "resolve", "selftest"))
    command = parser.parse_args().command
    if command == "selftest":
        return selftest()
    try:
        if command == "resolve":
            Path(ROOT, TARGET).write_text(generate())
            print(f"wrote {TARGET} from {SOURCES}/; stage it with the sources")
            return 0
        problem = check()
    except ValueError as error:
        problem = str(error)
    print(problem or f"ci_generate: {TARGET} is what {SOURCES}/ generates")
    return 1 if problem else 0


if __name__ == "__main__":
    sys.exit(main())
