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

Needs clang (libFuzzer). cJSON is fetched at
plugin/plugins/samsung-proto/deps/cjson.json, as host_tests.sh does;
CJSON_DIR overrides it.
"""
import os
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
SOURCES = [
    HERE / "fuzz_samsung_proto.c",
    PLUGIN_DIR / "samsung_proto.c",
]
INCLUDES = [PLUGIN_DIR / "include"]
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


def cjson():
    if os.environ.get("CJSON_DIR"):
        c = Path(os.environ["CJSON_DIR"])
    else:
        r = subprocess.run([sys.executable, str(ROOT / "tools" / "fetchdep.py"),
                            str(PLUGIN_DIR / "deps" / "cjson.json")],
                           capture_output=True, text=True)
        if r.returncode:
            sys.exit(f"fuzz_samsung_proto: fetching cJSON failed:\n{r.stderr}")
        c = Path(r.stdout.strip())
    if (c / "cJSON.c").exists():
        return c
    sys.exit(f"fuzz_samsung_proto: no cJSON.c in {c}")


def main():
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        print(__doc__)
        return 0
    cc = clang()
    cj = cjson()
    if "--where" in args:
        print(f"clang   {cc}")
        print(f"cJSON   {cj}")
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

    with tempfile.TemporaryDirectory(prefix="fuzz-samsung-") as tmp:
        return build_and_run(Path(tmp), cj, budget, corpus_dir)


def build_and_run(tmp, cj, budget, corpus_dir=None):
    """`budget`, `corpus_dir`: see fuzz_luminode.py's build_and_run - the same
    conventions (a durable `corpus_dir` is where new finds persist across
    runs; omitted, a throwaway directory under `tmp` is used instead)."""
    out = tmp / "fuzz_samsung_proto"
    cc = clang()
    cmd = [cc, *WARN, *SANITIZE_FLAGS, "-g", "-O1", "-o", str(out)]
    cmd += [f"-I{p}" for p in INCLUDES] + [f"-I{cj}"]
    cmd += [str(s) for s in SOURCES] + [str(cj / "cJSON.c")]
    build = subprocess.run(cmd)
    if build.returncode:
        return build.returncode

    scratch = fuzz_seed.prime_corpus(tmp / "corpus", SEED_DIRS, [])
    print(f"corpus: {len(list(scratch.iterdir()))} hand-written adversarial "
          f"and reference-derived cases")

    corpus_args = [str(scratch)]
    if corpus_dir is not None:
        corpus_dir.mkdir(parents=True, exist_ok=True)
        print(f"durable corpus: {corpus_dir} "
              f"({len(list(corpus_dir.iterdir()))} files carried over)")
        corpus_args = [str(corpus_dir)] + corpus_args

    run = subprocess.run([str(out), *budget, "-max_len=8192", *corpus_args])
    return run.returncode


if __name__ == "__main__":
    sys.exit(main())
