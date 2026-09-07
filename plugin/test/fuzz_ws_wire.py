#!/usr/bin/env python3
"""Build and run the libFuzzer harness for ws_wire.c under ASan+UBSan.

    python3 plugin/test/fuzz_ws_wire.py
    python3 plugin/test/fuzz_ws_wire.py --runs 3000000
    python3 plugin/test/fuzz_ws_wire.py --time 300
    python3 plugin/test/fuzz_ws_wire.py --where

Also runnable, and preferred, through `tools/fuzzcheck.py`, the one entry
point over this file and its two siblings - see that file for why.

`plugin/caps/cap_ws/ws_wire.c` is the file plugin/test/test_ws_wire.c's own
header says is "the websocket capability's decisions about bytes, and about
trust": the RFC 6455 frame layout, the incoming-header read, the extended
length, unmasking, and the certificate pin. test_ws_wire.c asks it a fixed
set of hand-written questions; this asks it everything libFuzzer can think
of, under a sanitizer, and needs only clang - no cJSON, no ESP-IDF.
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "plugin" / "host"))

import fuzz_seed  # noqa: E402

CAP_DIR = ROOT / "plugin" / "caps" / "cap_ws"
SOURCES = [
    HERE / "fuzz_ws_wire.c",
    CAP_DIR / "ws_wire.c",
]
INCLUDES = [CAP_DIR]
SEED_DIRS = [HERE / "fuzz_ws_wire_seeds"]

DEFAULT_RUNS = 3_000_000
SANITIZE_FLAGS = ["-fsanitize=fuzzer,address,undefined",
                  "-fno-sanitize-recover=undefined"]
WARN = ["-Wall", "-Wextra"]


def clang():
    cc = shutil.which("clang")
    if not cc:
        sys.exit(
            "fuzz_ws_wire needs clang (libFuzzer). Install it in this lab "
            "with:\n    apt-get install -y clang llvm"
        )
    return cc


def main():
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        print(__doc__)
        return 0
    cc = clang()
    if "--where" in args:
        print(f"clang   {cc}")
        for s in SOURCES:
            print(f"src     {s} ({'present' if s.exists() else 'MISSING'})")
        print(f"seeds   {SEED_DIRS[0]} ({len(list(SEED_DIRS[0].iterdir()))} files)")
        return 0

    if "--time" in args:
        budget = [f"-max_total_time={int(args[args.index('--time') + 1])}"]
    elif "--runs" in args:
        budget = [f"-runs={int(args[args.index('--runs') + 1])}"]
    else:
        budget = [f"-runs={DEFAULT_RUNS}"]

    corpus_dir = None
    if "--corpus-dir" in args:
        corpus_dir = Path(args[args.index("--corpus-dir") + 1])

    with tempfile.TemporaryDirectory(prefix="fuzz-wswire-") as tmp:
        return build_and_run(Path(tmp), budget, corpus_dir)


def build_and_run(tmp, budget, corpus_dir=None):
    """`budget`, `corpus_dir`: see fuzz_luminode.py's build_and_run - the same
    conventions (a durable `corpus_dir` is where new finds persist across
    runs; omitted, a throwaway directory under `tmp` is used instead)."""
    out = tmp / "fuzz_ws_wire"
    cc = clang()
    cmd = [cc, *WARN, *SANITIZE_FLAGS, "-g", "-O1", "-o", str(out)]
    cmd += [f"-I{p}" for p in INCLUDES]
    cmd += [str(s) for s in SOURCES]
    build = subprocess.run(cmd)
    if build.returncode:
        return build.returncode

    scratch = fuzz_seed.prime_corpus(tmp / "corpus", SEED_DIRS, [])
    print(f"corpus: {len(list(scratch.iterdir()))} hand-written cases, "
          "one per frame/pin scenario named in this harness's header")

    corpus_args = [str(scratch)]
    if corpus_dir is not None:
        corpus_dir.mkdir(parents=True, exist_ok=True)
        print(f"durable corpus: {corpus_dir} "
              f"({len(list(corpus_dir.iterdir()))} files carried over)")
        corpus_args = [str(corpus_dir)] + corpus_args

    run = subprocess.run([str(out), *budget, "-max_len=4200", *corpus_args])
    return run.returncode


if __name__ == "__main__":
    sys.exit(main())
