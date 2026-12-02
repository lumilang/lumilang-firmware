#!/usr/bin/env python3
"""test_python_compatibility - the probes of python_compatibility_probes.txt, a few lines of CPython 3 each, on CPython and on the python capability.

    python3 plugin/test/test_python_compatibility.py [--bits 32] [--list]

A probe agrees when both run it to its end and print the same text. AGREE lists the probes that must: one that stops agreeing fails,
and so does one that starts to unlisted, so a switch in port/mpconfigport.h moves the list in the same change. A probe CPython itself ends
in an exception never agrees (50 and 55 call MicroPython's own names; 29 to 31 want json.JSONDecodeError). A chip's ints are 31-bit: the
default 64-bit build leaves out WORD_SIZE, and `--bits 32` (gcc-multilib; the tinylab image has none) runs them as a chip does. @req PLG-171
"""
import argparse
import concurrent.futures
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "plugin" / "host"))
import harness  # noqa: E402

PROBES = Path(__file__).with_name("python_compatibility_probes.txt")
RUNNER = Path(__file__).with_name("python_compatibility_runner.c")
AGREE = {"00", "01", "02", "03", "04", "05", "06", "08", "09", "10", "11", "13", "16", "19", "27", "28", "33", "44", "60", "61", "64"}   # on a 32-bit build, as a chip
WORD_SIZE = {"34"}   # struct.unpack("<I", ...) of 2^32-1: a 64-bit build holds it in a small int, a chip raises OverflowError


def read_probes() -> dict:
    probes, name = {}, None
    for line in PROBES.read_text().splitlines(keepends=True):
        if line.startswith("#### "):
            name = line[5:].strip()
            probes[name] = ""
        else:
            probes[name] += line
    return probes


def build(work: Path, bits: int) -> Path:
    sources, includes, link, per_source = harness.python_real_parts(without_renderer=True)
    flags = [f"-m{bits}", "-g", "-O1", *(["-DMICROPY_NLR_SETJMP=1", "-DMICROPY_GCREGS_SETJMP=1"] if bits == 32 else []),
             *(f"-I{include}" for include in includes)]

    def compile_one(source: Path) -> tuple[Path, str]:
        target = work / f"{source.parent.name}_{source.stem}.o"
        run = subprocess.run(["cc", *flags, *per_source.get(source, ["-Wall", "-Werror"]), "-c", str(source), "-o", str(target)],
                             capture_output=True, text=True)
        return target, run.stderr if run.returncode else ""

    with concurrent.futures.ThreadPoolExecutor(min(os.cpu_count() or 4, 8)) as pool:
        results = list(pool.map(compile_one, [*sources, RUNNER]))
    errors = [text for _, text in results if text]
    if errors:
        sys.exit("".join(errors) + f"test_python_compatibility: the {bits}-bit build failed")
    binary = work / "python_compatibility"
    linked = subprocess.run(["cc", f"-m{bits}", "-o", str(binary), *(str(target) for target, _ in results), *link], capture_output=True, text=True)
    if linked.returncode:
        sys.exit(linked.stderr + f"test_python_compatibility: the {bits}-bit link failed (32-bit needs gcc-multilib)")
    return binary


def agrees(binary: Path, work: Path, name: str, source: str) -> bool:
    script = work / f"{name}.py"
    script.write_text(source)
    reference = subprocess.run([sys.executable, "-I", str(script)], capture_output=True, timeout=20)
    panel = subprocess.run([str(binary), str(script)], capture_output=True, timeout=20)
    return reference.returncode == 0 and panel.returncode == 0 and reference.stdout == panel.stdout


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--bits", type=int, choices=(32, 64), default=64, help="word size of the build (32 needs gcc-multilib)")
    parser.add_argument("--list", action="store_true", help="print the probes that agree, as AGREE's literal")
    arguments = parser.parse_args()
    bits = arguments.bits
    probes = {name: text for name, text in read_probes().items() if bits == 32 or name not in WORD_SIZE}
    expected = AGREE if bits == 32 else AGREE - WORD_SIZE
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        binary = build(work, bits)
        with concurrent.futures.ThreadPoolExecutor(min(os.cpu_count() or 4, 8)) as pool:
            verdicts = dict(zip(probes, pool.map(lambda name: agrees(binary, work, name, probes[name]), probes)))
    same = {name for name, verdict in verdicts.items() if verdict}
    print(f"test_python_compatibility ({bits}-bit): {len(same)} of {len(probes)} probes print what CPython {sys.version_info[0]}.{sys.version_info[1]} prints")
    if arguments.list:
        print("AGREE =", sorted(same))
    for name in sorted(expected - same):
        print(f"  FAIL  probe {name} no longer agrees with CPython: {probes[name].strip()[:100]}")
    for name in sorted(same - expected):
        print(f"  FAIL  probe {name} agrees now: add it to AGREE")
    return int(same != expected)


if __name__ == "__main__":
    sys.exit(main())
