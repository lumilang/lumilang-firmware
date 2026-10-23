#!/usr/bin/env python3
"""test_cap_python - the `python` capability on the host: MicroPython's embed package (genembed.py),
cap_python.c and python_vm.c compiled with cc, run against test_cap_python.c's fake renderer;
then Flappy's script (plugin/plugins/flappy) played for 600 frames.

    python3 plugin/test/test_cap_python.py

UBSan only: the collector scans the C stack conservatively, which ASan reports as an overflow.
@req PLG-102
"""
import concurrent.futures
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CAP = ROOT / "plugin" / "caps" / "cap_python"


def sanitize() -> list:
    return ["-fsanitize=undefined", "-fno-sanitize-recover=undefined"] if os.environ.get("HOST_SANITIZE", "1") != "0" else []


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
    flags = ["-std=gnu99", "-O1", "-g", *sanitize(), f"-I{CAP / 'port'}", f"-I{package}", f"-I{CAP / 'include'}", f"-I{CAP}"]
    ours = [CAP / "cap_python.c", CAP / "python_vm.c", ROOT / "plugin/test/test_cap_python.c"]
    with tempfile.TemporaryDirectory() as out:
        binary = compile_and_link(Path(out), ours, third_party(package), flags, "test_cap_python")
        if not binary or subprocess.run([str(binary)]).returncode:
            return 1
        flappy = Path(out) / "flappy.py"
        flappy.write_text((ROOT / "plugin/plugins/flappy/flappy.py").read_text())
        return subprocess.run([str(binary), str(flappy)]).returncode


if __name__ == "__main__":
    sys.exit(main())
