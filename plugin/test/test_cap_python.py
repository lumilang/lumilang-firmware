#!/usr/bin/env python3
"""test_cap_python - the `python` capability on the host: MicroPython's embed package (genembed.py),
cap_python.c and python_vm.c compiled with cc, run against test_cap_python.c's fake renderer;
then Flappy's script (plugin/plugins/flappy) played for 600 frames; then each failed check in a process of
its own (PLG-136): stopped in compile, top level or handler; aborting on a second, in a held region, with no
run, outside MicroPython and on another task; then a call no budget reaches, from each entry (PLG-140).

    python3 plugin/test/test_cap_python.py

Under ASan and UBSan; HOST_SANITIZE=0 turns both off.
@req PLG-102 @req PLG-136 @req PLG-140
"""
import concurrent.futures
import os
import resource
import signal
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CAP = ROOT / "plugin" / "caps" / "cap_python"
JSON_STREAM = ROOT / "panel" / "components" / "json_stream"
# LumiLang's number functions for python_math.c, where no renderer is linked (PLG-176).
NUMBER_HOST = ROOT / "plugin" / "host" / "python_number_host.c"
LUMILANG_INCLUDES = [f"-I{ROOT / 'lumilang' / 'engine'}", f"-I{ROOT / 'lumilang' / 'include'}"]


def lwjson_include() -> Path:
    """json_stream.c's lwjson tree, at its pin (REG-7)."""
    sys.path.insert(0, str(ROOT / "tools"))
    import fetchdep
    return fetchdep.source_dir(ROOT / "lumilang/engine/deps/lwjson.json") / "lwjson/src/include"


COMPILE_WRAP = "-Wl,--wrap=mp_compile"   # as CMakeLists.txt links; test_cap_python_dev.py links it too


def sanitize() -> list:
    return ["-fsanitize=undefined", "-fno-sanitize-recover=undefined"] if os.environ.get("HOST_SANITIZE", "1") != "0" else []


# This test's ASan, as MicroPython's own CI builds it: locals stay on the real stack, where its collector looks.
ADDRESS_SANITIZER = ["-fsanitize=address", "--param", "asan-use-after-return=0", "-DMP_ASAN=1"]


# The C library's assert entry wrapped, as CMakeLists.txt wraps IDF's (PLG-136); test_cap_python_dev.py links it too.
STOP_LINK = ["-Wl,--wrap=__assert_fail"]
# (case, what the C library's assert names when it aborts): the three phases stop and go on, the rest abort.
FAULTS = [("compile", None), ("top", None), ("handler", None), ("second", "micropython-py-"), ("held", "micropython-py-"),
          ("outside", "micropython-py-"), ("other-file", "test_cap_python.c"), ("other-task", "micropython-py-")]


def stop_flags(package: Path) -> list:
    """CMakeLists.txt's mark on MicroPython's py/ files, which the assert wrap looks for."""
    return [f"-fmacro-prefix-map={package}/py/=micropython-py-"]


def aborted_in_assert(run: subprocess.CompletedProcess, named: str) -> bool:
    """The C library's own assert, naming `named`, after every check before the "aborting:" line passed."""
    return run.returncode == -signal.SIGABRT and "aborting:" in run.stdout and "FAIL" not in run.stdout and named in run.stderr


def run_without_core(command: list, directory: Path) -> subprocess.CompletedProcess:
    """An aborting case leaves no core file; one that hangs instead is a failure, not a traceback."""
    try:
        return subprocess.run(command, capture_output=True, text=True, timeout=60, cwd=directory,
                              preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_CORE, (0, 0)))
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess(command, None, "", "no exit within 60 s")


def faults_hold(binary: Path) -> bool:
    """Each FAULTS case in its own process, since one boot recovers from one failed check."""
    good = True
    for case, named in FAULTS:
        run = run_without_core([str(binary), "--fault", case], binary.parent)
        print(run.stdout, end="")
        passed = aborted_in_assert(run, named) if named else run.returncode == 0 and run.stdout.rstrip().endswith(" 0 failed")
        if not passed:
            print(f"  FAIL  --fault {case}: exit {run.returncode}\n{run.stderr[-600:]}")
            good = False
    return good


def stalls_hold(binary: Path) -> bool:
    """One built-in call no budget reaches, from the top level, a timer and a tap, each in its own process: the caller
    is back inside 2 s with the script off, where it once waited for the call to end (PLG-140)."""
    good = True
    for where in ("start", "tick", "verb"):
        run = run_without_core([str(binary), "--stall", where], binary.parent)
        print(run.stdout, end="")
        if run.returncode != 0:
            print(f"  FAIL  --stall {where}: exit {run.returncode}\n{run.stderr[-600:]}")
            good = False
    return good


def third_party(package: Path) -> list:
    return sorted((package / "py").glob("*.c")) + [package / "shared/runtime/gchelper_generic.c", package / "port/mphalport.c"]


def compile_and_link(out: Path, ours: list, theirs: list, flags: list, name: str, link=(), libs=("-lm",),
                     threads: int | None = None) -> Path | None:
    """`theirs` (warnings off) and `ours` (-Werror) compiled side by side with `flags`, linked into out/name;
    None, the compiler's words printed, when either step fails. test_cap_python_dev.py builds with it too."""
    def compile_one(source: Path) -> tuple[Path, str]:
        obj = out / f"{source.parent.name}_{source.stem}.o"
        strict = ["-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror"] if source in ours else ["-w"]
        run = subprocess.run(["cc", *flags, *strict, "-c", str(source), "-o", str(obj)], capture_output=True, text=True)
        return obj, run.stderr if run.returncode else ""

    with concurrent.futures.ThreadPoolExecutor(threads or os.cpu_count() or 4) as pool:
        results = list(pool.map(compile_one, theirs + ours))
    errors = [text for _, text in results if text]
    if errors:
        print("".join(errors), file=sys.stderr)
        return None
    binary = out / name
    linked = subprocess.run(["cc", *sanitize(), *link, "-o", str(binary), *[str(obj) for obj, _ in results], *libs],
                            capture_output=True, text=True)
    if linked.returncode:
        print(linked.stderr, file=sys.stderr)
        return None
    return binary


def main() -> int:
    made = subprocess.run([sys.executable, str(CAP / "genembed.py")], capture_output=True, text=True)
    if made.returncode:
        print(f"test_cap_python: no embed package: {made.stderr.strip()}", file=sys.stderr)
        return 1
    package = Path(made.stdout.strip())
    address = ADDRESS_SANITIZER if sanitize() else []
    flags = ["-std=gnu99", "-O1", "-g", *sanitize(), *address, *stop_flags(package), f"-I{CAP / 'port'}", f"-I{package}",
             f"-I{CAP / 'include'}", f"-I{CAP}", f"-I{JSON_STREAM / 'include'}", f"-I{lwjson_include()}", *LUMILANG_INCLUDES]
    ours = [CAP / "cap_python.c", CAP / "python_vm.c", CAP / "python_json.c", CAP / "python_math.c", NUMBER_HOST,
            JSON_STREAM / "json_stream.c", ROOT / "plugin/test/test_cap_python.c"]
    with tempfile.TemporaryDirectory() as out:
        binary = compile_and_link(Path(out), ours, third_party(package), flags, "test_cap_python",
                                  link=(*address, COMPILE_WRAP, *STOP_LINK, "-Wl,--wrap=scope_new"))
        if not binary or subprocess.run([str(binary)], timeout=120).returncode:
            return 1
        flappy = Path(out) / "flappy.py"
        flappy.write_text((ROOT / "plugin/plugins/flappy/flappy.py").read_text())
        if subprocess.run([str(binary), str(flappy)], timeout=120).returncode:
            return 1
        return 0 if faults_hold(binary) and stalls_hold(binary) else 1


if __name__ == "__main__":
    sys.exit(main())
