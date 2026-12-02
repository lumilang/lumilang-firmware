#!/usr/bin/env python3
"""Build and run the libFuzzer harness for the python capability under ASan+UBSan.

    python3 plugin/test/fuzz_python.py --time 300
    python3 plugin/test/fuzz_python.py --runs 100000 --corpus-dir DIR
    python3 plugin/test/fuzz_python.py --time 600 --keep-going FINDINGS   collect crashes there and go on
    python3 plugin/test/fuzz_python.py --bits 64

Also `python3 tools/fuzzcheck.py python`. MicroPython's compiler and VM and cap_python's `lumilang` module,
built 32-bit with setjmp as the chips are (`--bits 32`, the default, needs g++-multilib). UBSan covers our
files only. Needs clang with libFuzzer.
"""
import concurrent.futures
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "plugin" / "host"))
sys.path.insert(0, str(ROOT / "panel" / "test"))
import fuzz_seed  # noqa: E402
import harness  # noqa: E402
import test_luminode  # noqa: E402  - the parser the harness reads a script's writes back with

SEED_DIRECTORY = ROOT / "plugin" / "test" / "fuzz_python_seeds"
WORDS = ["lumilang", "get", "set", "on", "every", "emit", "uptime", "math", "import ", "def ", "lambda", "class ",
         "try:", "except", "finally:", "with ", "while ", "for ", " in ", "yield ", "await ", "async ", "del ",
         "global ", "raise ", "return ", "super()", "__init__", "__eq__", "__hash__", "__repr__", "append",
         "extend", "sort", "key=", "format", "join", "split", "range", "len", "str", "int", "float", "bytes",
         "list", "dict", "tuple", "slice", "print", "eval", "exec", "compile", "[:]", "*=", "**", "\\n    ",
         "0x3fffffff", "'%*s'", "{!r}", "tap"]


def build(work_directory: Path, bits: int) -> Path:
    compiler = shutil.which("clang")
    if not compiler:
        sys.exit("fuzz_python needs clang (libFuzzer): apt-get install -y clang llvm libclang-rt-18-dev")
    sources, includes, link, per_source = harness.python_real_parts(without_renderer=True)
    # MP_ASAN and the real stack, as MicroPython's own CI builds ASan.
    flags = [f"-m{bits}", "-g", "-O1", "-fsanitize-address-use-after-return=never", "-DMP_ASAN=1",
             *(["-DMICROPY_NLR_SETJMP=1", "-DMICROPY_GCREGS_SETJMP=1"] if bits == 32 else [])]
    flags += [f"-I{include}" for include in [*includes, *test_luminode.INCLUDES, harness.lwjson_dir()]]
    # The collector reads every stack word; clang skips MicroPython's own no_sanitize_address on that read.
    ignored = work_directory / "asan.ignore"
    ignored.write_text("[address]\nfun:gc_get_ptr\n")
    flags.append(f"-fsanitize-ignorelist={ignored}")
    strict = ["-fsanitize=fuzzer-no-link,address,undefined", "-fno-sanitize-recover=undefined", "-Wall"]
    ours = [ROOT / "plugin" / "test" / "fuzz_python.c", *(source for source in sources if source.name == "python_vm.c"),
            *test_luminode.LUMINODE_SOURCES]
    theirs = [source for source in sources if source.name not in ("cap_python.c", "python_vm.c")]

    def compile_one(source: Path):
        object_file = work_directory / f"{source.parent.name}_{source.stem}.o"
        mode = strict if source in ours else ["-fsanitize=fuzzer-no-link,address"]
        run = subprocess.run([compiler, *flags, *mode, *per_source.get(source, []), "-c", str(source),
                              "-o", str(object_file)], capture_output=True, text=True)
        return object_file, run.stderr if run.returncode else ""

    with concurrent.futures.ThreadPoolExecutor(min(os.cpu_count() or 4, 8)) as pool:
        results = list(pool.map(compile_one, theirs + ours))
    errors = [text for _, text in results if text]
    if errors:
        sys.exit("".join(errors) + f"fuzz_python: the {bits}-bit build failed (32-bit needs g++-multilib)")
    binary = work_directory / "fuzz_python"
    linked = subprocess.run([compiler, f"-m{bits}", "-fsanitize=fuzzer,address,undefined", "-o", str(binary),
                             *[str(object_file) for object_file, _ in results], *link, "-lpthread"])
    if linked.returncode:
        sys.exit(f"fuzz_python: the {bits}-bit link failed (32-bit needs g++-multilib)")
    return binary


def build_and_run(work_directory, budget, corpus_directory=None, bits=32, findings=None):
    """`budget` is libFuzzer's -runs/-max_total_time list; a `corpus_directory` keeps new finds across runs."""
    binary = build(work_directory, bits)
    scripts = sorted((ROOT / "plugin" / "plugins").glob("*/*.py"))
    scripts = [script for script in scripts if "import lumilang" in script.read_text(errors="replace")]
    scratch = fuzz_seed.prime_corpus(work_directory / "corpus", [SEED_DIRECTORY], scripts)
    print(f"corpus: {len(list(scratch.iterdir()))} seeds, {bits}-bit", flush=True)
    dictionary = work_directory / "python.dict"
    dictionary.write_text("".join('"' + word.replace("\\n", "\\x0a") + '"\n' for word in WORDS))
    arguments = [str(binary), *budget, "-max_len=4096", f"-dict={dictionary}"]
    if findings is not None:
        findings.mkdir(parents=True, exist_ok=True)
        arguments += ["-fork=4", "-ignore_crashes=1", "-ignore_timeouts=1", "-ignore_ooms=1",
                      f"-artifact_prefix={findings}/"]
    if corpus_directory is not None:
        corpus_directory.mkdir(parents=True, exist_ok=True)
        arguments.append(str(corpus_directory))
    arguments.append(str(scratch))
    environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:allocator_may_return_null=1")
    return subprocess.run(arguments, env=environment).returncode


def main():
    parser = fuzz_seed.argument_parser(__doc__, default_runs=100_000)
    parser.add_argument("--bits", type=int, choices=(32, 64), default=32)
    parser.add_argument("--keep-going", type=Path, metavar="FINDINGS", help="write crashes here and go on")
    arguments = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="fuzz-python-") as work_directory:
        return build_and_run(Path(work_directory), fuzz_seed.budget(arguments), arguments.corpus_dir, arguments.bits,
                             arguments.keep_going)


if __name__ == "__main__":
    sys.exit(main())
