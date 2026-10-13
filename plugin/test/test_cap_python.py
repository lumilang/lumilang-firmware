#!/usr/bin/env python3
"""test_cap_python - the `python` capability on the host: MicroPython's embed package (genembed.py),
cap_python.c and python_vm.c compiled with cc, run against test_cap_python.c's fake renderer;
then flappy.py's script played for 600 frames.

    python3 plugin/test/test_cap_python.py

UBSan only: the collector scans the C stack conservatively, which ASan reports as an overflow.
@req PLG-102
"""
import concurrent.futures
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CAP = ROOT / "plugin" / "caps" / "cap_python"


def main() -> int:
    made = subprocess.run([sys.executable, str(CAP / "genembed.py")], capture_output=True, text=True)
    if made.returncode:
        print(f"test_cap_python: no embed package: {made.stderr.strip()}", file=sys.stderr)
        return 1
    package = Path(made.stdout.strip())
    sanitize = ["-fsanitize=undefined", "-fno-sanitize-recover=undefined"] if os.environ.get("HOST_SANITIZE", "1") != "0" else []
    flags = ["-std=gnu99", "-O1", "-g", *sanitize, f"-I{CAP / 'port'}", f"-I{package}", f"-I{CAP / 'include'}", f"-I{CAP}"]
    third_party = sorted((package / "py").glob("*.c")) + [package / "shared/runtime/gchelper_generic.c",
                                                          package / "port/mphalport.c"]
    ours = [CAP / "cap_python.c", CAP / "python_vm.c", ROOT / "plugin/test/test_cap_python.c"]
    with tempfile.TemporaryDirectory() as out:
        def compile_one(source: Path) -> tuple[Path, str]:
            obj = Path(out) / f"{source.parent.name}_{source.stem}.o"
            strict = ["-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror"] if source in ours else ["-w"]
            run = subprocess.run(["cc", *flags, *strict, "-c", str(source), "-o", str(obj)], capture_output=True, text=True)
            return obj, run.stderr if run.returncode else ""

        with concurrent.futures.ThreadPoolExecutor(os.cpu_count() or 4) as pool:
            results = list(pool.map(compile_one, third_party + ours))
        errors = [text for _, text in results if text]
        if errors:
            print("".join(errors), file=sys.stderr)
            return 1
        binary = Path(out) / "test_cap_python"
        linked = subprocess.run(["cc", *sanitize, "-o", str(binary), *[str(obj) for obj, _ in results], "-lm"],
                                capture_output=True, text=True)
        if linked.returncode:
            print(linked.stderr, file=sys.stderr)
            return 1
        if subprocess.run([str(binary)]).returncode:
            return 1
        flappy = Path(out) / "flappy.py"
        game = subprocess.run([sys.executable, str(CAP / "flappy.py")], capture_output=True, text=True, check=True)
        flappy.write_text(json.loads(game.stdout)["script"])
        return subprocess.run([str(binary), str(flappy)]).returncode


if __name__ == "__main__":
    sys.exit(main())
