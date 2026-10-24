#!/usr/bin/env python3
"""A kept object follows its sources' bytes, not their mtimes (CI-12, #3135).

CI's panel job back-dates every file its parked trees were built from, in the
workspace each job on a runner shares. An object another branch compiled is
then newer than main's bytes of the same file, and an mtime make links it.
Each case below writes every version of a file inside the checkout with the
mtime that job gives it, so only its bytes tell them apart. Needs only `cc`;
`selftest` shows a case fails when files are judged by their mtimes.
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import harness  # noqa: E402

BACKDATE = 1_000_000_000   # the panel job's `touch -d @1000000000`
COMPILER = shutil.which(harness.CC) or harness.CC   # kept_objects() stats it


def scratch():
    """A directory inside the checkout, where harness judges a file by its bytes."""
    harness.BUILD.mkdir(parents=True, exist_ok=True)
    return tempfile.TemporaryDirectory(dir=harness.BUILD, prefix="test_kept_objects.")


def write_backdated(path: Path, text: str):
    path.write_text(text)
    os.utime(path, (BACKDATE, BACKDATE))


def compile_kept(units, output):
    """mkapk's and wasmsim's path: kept_objects() with the caller's own compiler run, then seal()."""
    objects, todo, seal = harness.kept_objects(COMPILER, units, ["-O0"], output)
    for source, object_file, dependencies, _ in todo:
        subprocess.run([COMPILER, "-c", str(source), "-o", str(object_file), "-MMD", "-MF", str(dependencies), "-O0"], check=True)
    seal()
    return objects, len(todo)


def compile_harness(units, output):
    return harness.compile_all(units, ["-O0"], output, "test")


def check_source_reverted_with_old_mtime_is_rebuilt(build, root: Path):
    source = root / "unit.c"
    units = [(source, "unit", [])]
    write_backdated(source, "int from_main(void) { return 1; }\n")
    build(units, root / "out")
    write_backdated(source, "int from_branch(void) { return 2; }\n")
    build(units, root / "out")
    write_backdated(source, "int from_main(void) { return 1; }\n")
    objects, built = build(units, root / "out")
    assert built == 1 and b"from_main" in objects[0].read_bytes(), "an object another branch built was kept"
    assert build(units, root / "out")[1] == 0, "an unchanged source was compiled again"


def check_header_reverted_with_old_mtime_is_rebuilt(build, root: Path):
    source, header = root / "unit.c", root / "unit.h"
    source.write_text('#include "unit.h"\nint value(void) { return VALUE; }\n')
    units = [(source, "unit", [])]
    write_backdated(header, "#define VALUE 1\n")
    build(units, root / "out")
    write_backdated(header, "#define VALUE 2\n")
    build(units, root / "out")
    write_backdated(header, "#define VALUE 1\n")
    assert build(units, root / "out")[1] == 1, "an object built against another branch's header was kept"


def check_changed_flags_rebuild(root: Path):
    source = root / "unit.c"
    source.write_text("int value(void) { return VALUE; }\n")
    units = [(source, "unit", [])]
    harness.compile_all(units, ["-DVALUE=1"], root / "out", "test")
    assert harness.compile_all(units, ["-DVALUE=2"], root / "out", "test")[1] == 1, "an object built with other flags was kept"


def check_link_redone_when_an_object_is_dropped(root: Path):
    (root / "main.c").write_text("int main(void) { return 0; }\n")
    (root / "extra.c").write_text("int extra(void) { return 3; }\n")
    units = [(root / "main.c", "main", []), (root / "extra.c", "extra", [])]
    objects, _ = compile_harness(units, root / "out")
    program = root / "program"
    harness.link(objects, program)
    first = program.stat().st_ino
    harness.link(objects[:1], program)
    assert program.stat().st_ino != first, "an executable linked with another branch's object set was kept"


def check_embed_stub_follows_document_bytes(root: Path):
    document = root / "screen.json"
    stub = root / "stub.c"
    write_backdated(document, '{"main": 1}')
    harness.embed_stub([document], stub)
    before = stub.read_text()
    write_backdated(document, '{"branch": 2}')
    harness.embed_stub([document], stub)
    assert stub.read_text() != before, "an embedded document's new bytes left the stub as it was"


def run():
    for name, case in [
        ("compile_all: a reverted, back-dated source", lambda root: check_source_reverted_with_old_mtime_is_rebuilt(compile_harness, root)),
        ("kept_objects: a reverted, back-dated source", lambda root: check_source_reverted_with_old_mtime_is_rebuilt(compile_kept, root)),
        ("compile_all: a reverted, back-dated header", lambda root: check_header_reverted_with_old_mtime_is_rebuilt(compile_harness, root)),
        ("kept_objects: a reverted, back-dated header", lambda root: check_header_reverted_with_old_mtime_is_rebuilt(compile_kept, root)),
        ("compile_all: the same sources under other flags", check_changed_flags_rebuild),
        ("link: an object dropped from the set", check_link_redone_when_an_object_is_dropped),
        ("embed_stub: a document rewritten with an old mtime", check_embed_stub_follows_document_bytes),
    ]:
        with scratch() as directory:
            case(Path(directory))
        print(f"ok  {name}")


def selftest():
    """Every file judged by its mtime, as outside the checkout: the case must fail."""
    harness.CHECKOUT = "\0"
    with scratch() as directory:
        try:
            check_source_reverted_with_old_mtime_is_rebuilt(compile_harness, Path(directory))
        except AssertionError as error:
            print(f"ok  selftest: judged by mtimes, the case fails ({error})")
            return
    sys.exit("selftest: judged by mtimes, the case passed, so it cannot fail")


if __name__ == "__main__":
    if sys.argv[1:] in (["-h"], ["--help"]):
        sys.exit(__doc__)
    selftest() if sys.argv[1:] == ["selftest"] else run()
