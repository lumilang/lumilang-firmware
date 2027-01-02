#!/usr/bin/env python3
"""test_cap_python_asyncio - asyncio on a panel is MicroPython's own, and programs written for it run there as they are.

1. What is frozen into the firmware is, byte for byte, the files of the pinned release (freeze_asyncio.py hands them to
   mpy-cross), and nothing else but panel_asyncio.py; a planted edit is noticed. @req PLG-135
2. MicroPython's own tests of asyncio, tests/extmod/asyncio_*.py of that release, run unchanged in the panel's session and
   print what MicroPython expects: the .exp file beside a test, or what this python3 prints where there is none. ELSEWHERE names those that do not, each
   with its reason; one that begins to pass has to leave that list. @req PLG-202

    python3 plugin/test/test_cap_python_asyncio.py [test ...]
"""
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_cap_python_dev as session  # noqa: E402

sys.path[:0] = [str(session.CAP), str(session.ROOT / "tools")]
import fetchdep  # noqa: E402
import freeze_asyncio  # noqa: E402
import genembed  # noqa: E402

ELSEWHERE = {
    "basic": "round(number, -2) is not in this build of MicroPython",
    "wait_task": "round(number, -2) is not in this build of MicroPython",
    "event_queue": "imports `micropython`, which an app has not",
    "iterator_event": "imports `micropython`, which an app has not",
    "threadsafeflag": "ThreadSafeFlag, for interrupts, which an app has not",
    "as_uasyncio": "the name `uasyncio` from before MicroPython 1.21",
    "new_event_loop": "the panel goes on with the tasks a stopped loop leaves, once the top level is over",
    "heaplock": "asyncio's streams and sockets are not on a panel; its requests are lumilang.http's",
}


def frozen_edits(tree: Path, planted: str = "") -> list:
    """The names mpy-cross is given that are not the release's file; `planted` is changed on its way there."""
    edited = []

    def compiler(command, cwd, **_):
        if "-o" in command:
            name = command[-1]
            given = (cwd / name).read_bytes() + (b"\n" if name == planted else b"")
            own = session.CAP / "panel_asyncio.py" if name == "asyncio.py" else tree / "extmod/asyncio" / name
            if not own.is_file() or given != own.read_bytes():
                edited.append(name)
            seen.append(name)
        return subprocess.CompletedProcess(command, 0, "#if MICROPY_LONGINT_IMPL != 1\n#error x\n#endif\n", "")

    seen = []
    real, freeze_asyncio.subprocess = freeze_asyncio.subprocess, type("Recorder", (), {"run": staticmethod(compiler)})
    try:
        with tempfile.TemporaryDirectory() as work:
            freeze_asyncio.freeze(tree, Path("mpy-cross"), Path("qstrs"), Path(work))
    finally:
        freeze_asyncio.subprocess = real
    return edited if len(seen) > len(freeze_asyncio.FILES) else ["nothing was compiled"]


def files_are_the_releases(tree: Path) -> bool:
    edited, noticed = frozen_edits(tree), frozen_edits(tree, "core.py") == ["core.py"]
    print(f"  {'FAIL' if edited else 'ok  '}  asyncio's files are the pinned release's{': not ' + ', '.join(edited) if edited else ''}")
    print(f"  {'ok  ' if noticed else 'FAIL'}  an edit to one of them is noticed")
    return not edited and noticed


def says(binary: Path, port: str, test: Path) -> str:
    """What `test` prints in a session of the panel; its traceback with it if it raises, and how the session ended if not well."""
    done = subprocess.run([str(binary), port, "script"], capture_output=True, text=True, errors="replace", timeout=120,
                          env=dict(os.environ, SCRIPT_FILE=str(test), DEV_DUMP="1"))
    console = done.stdout.partition("--- console of sf1 ---\n")[2].partition("\n---\n")[0].strip()
    return console if done.returncode == 0 else f"{console}\n(ended with {done.returncode})\n{done.stderr[-600:]}"


def expected(test: Path) -> str:
    written = test.with_suffix(".py.exp")
    return (written.read_text() if written.exists() else
            subprocess.run([sys.executable, str(test)], capture_output=True, text=True, timeout=120, check=True).stdout).strip()


def programs_run(binary: Path, port: str, tests: list) -> bool:
    with ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
        printed = list(pool.map(lambda test: says(binary, port, test), tests))
    fails = 0
    for test, found in zip(tests, printed):
        name, wanted = test.stem[len("asyncio_"):], expected(test)
        if found != wanted and name not in ELSEWHERE:
            found = says(binary, port, test)   # alone: the programs order their lines by sleeps of some 10 ms
        runs = found == wanted and not wanted.startswith("SKIP")
        if runs == (name in ELSEWHERE):
            fails += 1
            print(f"  FAIL  {name}: " + ("runs now: take it out of ELSEWHERE" if runs else f"prints\n{found[-900:]}\nnot\n{wanted[-900:]}"))
    lacking = sum(test.stem[len("asyncio_"):] in ELSEWHERE for test in tests)
    print(f"  {'FAIL' if fails else 'ok  '}  MicroPython's own programs for asyncio: {len(tests) - lacking} to run, {lacking} need what a panel has not, {fails} wrong")
    return not fails and bool(tests)


def main() -> int:
    tree = fetchdep.source_dir(genembed.PIN)
    good = files_are_the_releases(tree)
    wanted = sys.argv[1:]
    tests = [test for test in sorted((tree / "tests/extmod").glob("asyncio_*.py")) if not wanted or test.stem[len("asyncio_"):] in wanted]
    with tempfile.TemporaryDirectory() as temp:
        binary = session.build(Path(temp))
        if not binary:
            return 2
        good &= programs_run(binary, "9", tests)   # port 9: none of them asks a server
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
