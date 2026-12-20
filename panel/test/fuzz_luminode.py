#!/usr/bin/env python3
"""Build and run the libFuzzer harness for luminode_parse() under ASan+UBSan.

    python3 panel/test/fuzz_luminode.py                 build and fuzz for the
                                                      default budget
    python3 panel/test/fuzz_luminode.py --runs 5000000  a specific iteration count
    python3 panel/test/fuzz_luminode.py --time 300      a wall-clock budget instead
    python3 panel/test/fuzz_luminode.py --corpus-dir /some/durable/dir
                                                      persist new finds there
                                                      across runs (see the
                                                      k8s/ci-runners/fuzz-runner.yml
                                                      comment for why this matters)
    python3 panel/test/fuzz_luminode.py --where         the compiler, the corpus,
                                                      the seed files - nothing built
    python3 panel/test/fuzz_luminode.py --no-gencheck   skip the staleness check on
                                                      lumilang/engine/generated/ (it
                                                      needs gperf installed)

Also runnable, and preferred, through `tools/fuzzcheck.py`, the one entry
point over this file and its two siblings - see that file for why.

Answers issue #258: is `luminode_parse()` - the lumilang document parser, reachable
today from the store and, per work landing alongside this, potentially from
anyone who can publish to a board's MQTT topics - safe against malformed
input under AddressSanitizer and UndefinedBehaviorSanitizer. In particular:
is a zero-length key span (`{"": 1}`) reachable as far as the gperf-generated
`memcmp(str + 1, s + 1, len - 1)` issue #258 names? See fuzz_luminode.c and this
file's REPORT below for how that question was actually answered - it is
answered by reading `lumilang/engine/generated/lumilang_words.c`'s `lookup()`
wrapper, which is why `--no-gencheck` still runs the fuzzer even when it
skips the schema-freshness check: the guard in question is in the FIXED
TEMPLATE half of the generator (tools/lumilanggen.py), not the schema-derived
half, so it does not depend on the schema at all.

This needs `clang` (libFuzzer's `-fsanitize=fuzzer` is a clang feature; this
tree's ordinary host tests use plain `cc`/gcc, which does not implement it).
On a tinylab:

    apt-get install -y clang llvm

Everything else fuzz_luminode.c needs (luminode.c, luminode_merge.c, the generated tables) is already
in the tree; nothing here needs cJSON.
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "plugin" / "host"))
sys.path.insert(0, str(ROOT / "tools"))
import fuzz_seed  # noqa: E402
import harness  # noqa: E402  - for LwJSON's source and directory

ENGINE = ROOT / "lumilang" / "engine"
# The parser, its tables and the shim's heap, shared with plugin/test/fuzz_python.py.
LUMINODE_SOURCES = [ENGINE / "luminode.c", ENGINE / "luminode_merge.c", ENGINE / "generated" / "lumilang_words.c",
                    ENGINE / "generated" / "lumilang_value.c", ROOT / "lumilang" / "ports" / "host" / "lumilang_port_host.c"]
SOURCES = [HERE / "fuzz_luminode.c", *LUMINODE_SOURCES, harness.lwjson_source()]   # luminode reads JSON through LwJSON
INCLUDES = [ROOT / "panel" / "main", ROOT / "lumilang" / "include", ENGINE, ENGINE / "generated",
            ROOT / "plugin" / "host" / "shim"]
SEED_DIRS = [HERE / "fuzz_luminode_seeds"]

# The tree's own lumilang documents - real input, per the brief. One of the
# smaller, well-formed ones is truncated at every offset (fuzz_seed's own
# rule for why not all 34: it would be ~170,000 near-duplicate files).
REAL_DOCS = fuzz_seed.real_docs(ROOT / "lumilang", ["*.lumi.json"]) \
    + fuzz_seed.real_docs(ROOT / "plugin" / "plugins", ["*.lumi.json"])
TRUNCATE_SAMPLE = [d for d in REAL_DOCS if d.name == "layers.lumi.json"][:1] \
    or REAL_DOCS[:1]

DEFAULT_RUNS = 3_000_000
# Untrusted documents cannot crash the parser. @req DEV-21
# Nor make it touch memory it does not own. @req DEV-23
SANITIZE_FLAGS = ["-fsanitize=fuzzer,address,undefined",
                  "-fno-sanitize-recover=undefined"]
WARN = ["-Wall", "-Wextra"]


def clang():
    cc = shutil.which("clang")
    if not cc:
        sys.exit(
            "fuzz_luminode needs clang (libFuzzer is a clang feature; this "
            "tree's plain-cc tests do not need it). Install it in this lab "
            "with:\n    apt-get install -y clang llvm"
        )
    return cc


def generated_is_current():
    """A stale table is a silent wrong answer: the fuzzer refuses generated output the schema has moved past."""
    checked = subprocess.run([sys.executable, str(ROOT / "tools" / "lumilanggen.py"), "--check"], capture_output=True, text=True)
    if checked.returncode:
        sys.stdout.write(checked.stdout)
        sys.stderr.write(checked.stderr)
        sys.exit("lumilang/engine/generated/ is stale - regenerate before fuzzing")


def main():
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        print(__doc__)
        return 0
    cc = clang()
    if "--where" in args:
        print(f"clang   {cc}")
        for source in SOURCES:
            print(f"src     {source} ({'present' if source.exists() else 'MISSING'})")
        print(f"seeds   {SEED_DIRS[0]} ({len(list(SEED_DIRS[0].iterdir()))} files)")
        print(f"real    {len(REAL_DOCS)} lumilang documents")
        print(f"trunc   {[str(p) for p in TRUNCATE_SAMPLE]}")
        return 0

    if "--no-gencheck" not in args:
        generated_is_current()

    if "--time" in args:
        budget = [f"-max_total_time={int(args[args.index('--time') + 1])}"]
    elif "--runs" in args:
        budget = [f"-runs={int(args[args.index('--runs') + 1])}"]
    else:
        budget = [f"-runs={DEFAULT_RUNS}"]

    corpus_dir = None
    if "--corpus-dir" in args:
        corpus_dir = Path(args[args.index("--corpus-dir") + 1])

    with tempfile.TemporaryDirectory(prefix="fuzz-luminode-") as tmp:
        return build_and_run(Path(tmp), budget, corpus_dir)


def build_and_run(tmp, budget, corpus_dir=None):
    """`budget` is a list of libFuzzer flags controlling how long it runs -
    typically one of `[f"-runs={n}"]` or `[f"-max_total_time={seconds}"]`.

    `corpus_dir`, when given, is a DURABLE directory - libFuzzer writes any
    new coverage-increasing input there, so pointing it at persistent storage
    (a mounted volume) is what makes a run's discoveries outlive the run,
    rather than every invocation starting over from the committed seeds. It
    is listed first, since libFuzzer only ever saves new finds into the
    first corpus directory it is given; the committed seeds and the tree's
    real documents are always merged in as a second, read-only source.
    Left `None` (the default, and what every local/CI run used until this
    flag existed), a throwaway directory under `tmp` is used instead - the
    same one-off behaviour as before.

    Returns the fuzz binary's exit code (0: clean; nonzero, printed by
    libFuzzer itself: a sanitizer finding or a build failure)."""
    out = tmp / "fuzz_luminode"
    cc = clang()
    command = [cc, *WARN, *SANITIZE_FLAGS, "-g", "-O1", "-o", str(out)]
    command += [f"-I{include}" for include in INCLUDES] + [f"-I{harness.lwjson_dir()}"]
    command += [str(source) for source in SOURCES]
    build = subprocess.run(command)
    if build.returncode:
        return build.returncode

    scratch = fuzz_seed.prime_corpus(
        tmp / "corpus", SEED_DIRS, REAL_DOCS, TRUNCATE_SAMPLE)
    n_seed = sum(1 for d in SEED_DIRS for _ in d.iterdir())
    print(f"corpus: {len(list(scratch.iterdir()))} files "
          f"({n_seed} hand-written adversarial, {len(REAL_DOCS)} real "
          f"documents, the rest truncations of "
          f"{[p.name for p in TRUNCATE_SAMPLE]})")

    corpus_args = [str(scratch)]
    if corpus_dir is not None:
        corpus_dir.mkdir(parents=True, exist_ok=True)
        print(f"durable corpus: {corpus_dir} "
              f"({len(list(corpus_dir.iterdir()))} files carried over)")
        corpus_args = [str(corpus_dir)] + corpus_args

    run = subprocess.run([str(out), *budget, "-max_len=65535", *corpus_args])
    return run.returncode


if __name__ == "__main__":
    sys.exit(main())
