#!/usr/bin/env python3
"""Build and run the libFuzzer harness for samsung_proto.c under ASan+UBSan.

    python3 plugin/test/fuzz_samsung_proto.py
    python3 plugin/test/fuzz_samsung_proto.py --runs 3000000
    python3 plugin/test/fuzz_samsung_proto.py --time 300
    python3 plugin/test/fuzz_samsung_proto.py --where

Also runnable, and preferred, through `tools/fuzzcheck.py`, the one entry
point over this file and its two siblings - see that file for why.

`plugin/plugins/samsung-proto/samsung_proto.c` is the file the plugin's own
header calls out as parsing "bytes off a real network device" - a TV's
websocket hello, its HTTP device-info body, and its SOAP volume/mute
replies. It has a host correctness test (test_samsung_proto.c) but, before
this, no fuzz coverage: nothing had thrown adversarial or malformed bytes
at it under a sanitizer.

Needs clang (libFuzzer). samsung_proto.c reads JSON with json-stream, built
in with lwjson at lumilang/engine/deps/lwjson.json's pin, as host_tests.sh does.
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

PLUGIN_DIR = ROOT / "plugin" / "plugins" / "samsung-proto"
JSON_STREAM_DIRECTORY = ROOT / "panel" / "components" / "json_stream"
SOURCES = [
    HERE / "fuzz_samsung_proto.c",
    PLUGIN_DIR / "samsung_proto.c",
    JSON_STREAM_DIRECTORY / "json_stream.c",
]
INCLUDES = [PLUGIN_DIR / "include", JSON_STREAM_DIRECTORY / "include"]
SEED_DIRS = [HERE / "fuzz_samsung_proto_seeds"]

DEFAULT_RUNS = 3_000_000
SANITIZE_FLAGS = ["-fsanitize=fuzzer,address,undefined",
                  "-fno-sanitize-recover=undefined"]
WARN = ["-Wall", "-Wextra"]


def clang():
    cc = shutil.which("clang")
    if not cc:
        sys.exit(
            "fuzz_samsung_proto needs clang (libFuzzer). Install it in "
            "this lab with:\n    apt-get install -y clang llvm"
        )
    return cc


def lwjson_include():
    """lwjson's include directory at lumilang/engine/deps/lwjson.json's pin, which json_stream.c compiles in."""
    result = subprocess.run([sys.executable, str(ROOT / "tools" / "fetchdep.py"),
                             str(ROOT / "lumilang" / "engine" / "deps" / "lwjson.json")],
                            capture_output=True, text=True)
    if result.returncode:
        sys.exit(f"fuzz_samsung_proto: fetching lwjson failed:\n{result.stderr}")
    return Path(result.stdout.strip()) / "lwjson" / "src" / "include"


def main():
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        print(__doc__)
        return 0
    cc = clang()
    if "--where" in args:
        print(f"clang   {cc}")
        print(f"lwjson  {lwjson_include()}")
        for s in SOURCES:
            print(f"src     {s} ({'present' if s.exists() else 'MISSING'})")
        print(f"seeds   {SEED_DIRS[0]} ({len(list(SEED_DIRS[0].iterdir()))} files)")
        return 0

    budget, corpus_directory = fuzz_seed.run_options(args, DEFAULT_RUNS)
    with tempfile.TemporaryDirectory(prefix="fuzz-samsung-") as temporary:
        return build_and_run(Path(temporary), budget, corpus_directory)


def build_and_run(temporary, budget, corpus_directory=None):
    """`budget`, `corpus_directory`: see fuzz_luminode.py's build_and_run - the same
    conventions (a durable `corpus_directory` is where new finds persist across
    runs; omitted, a throwaway directory under `temporary` is used instead)."""
    out = temporary / "fuzz_samsung_proto"
    command = [clang(), *WARN, *SANITIZE_FLAGS, "-g", "-O1", "-o", str(out)]
    command += [f"-I{include}" for include in [*INCLUDES, lwjson_include()]]
    command += [str(source) for source in SOURCES]
    build = subprocess.run(command)
    if build.returncode:
        return build.returncode

    scratch = fuzz_seed.prime_corpus(temporary / "corpus", SEED_DIRS, [])
    print(f"corpus: {len(list(scratch.iterdir()))} hand-written adversarial "
          f"and reference-derived cases")

    corpus_args = [str(scratch)]
    if corpus_directory is not None:
        corpus_directory.mkdir(parents=True, exist_ok=True)
        print(f"durable corpus: {corpus_directory} "
              f"({len(list(corpus_directory.iterdir()))} files carried over)")
        corpus_args = [str(corpus_directory)] + corpus_args

    run = subprocess.run([str(out), *budget, "-max_len=8192", *corpus_args])
    return run.returncode


if __name__ == "__main__":
    sys.exit(main())
