#!/usr/bin/env python3
"""Build and run the libFuzzer harness for panel/components/json_stream under ASan+UBSan.

    python3 plugin/test/fuzz_json_stream.py --time 300
    python3 plugin/test/fuzz_json_stream.py --runs 3000000 --corpus-dir DIR

Also `python3 tools/fuzzcheck.py json_stream`. Seeds: fuzz_json_stream_seeds/
(the display-fleet#922 input) and the JSONTestSuite corpus at
panel/test/deps/jsontestsuite.json's pin. Needs clang with libFuzzer.
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "plugin" / "host"))
import fuzz_seed  # noqa: E402

COMPONENT_DIRECTORY = ROOT / "panel" / "components" / "json_stream"
SOURCES = [ROOT / "plugin" / "test" / "fuzz_json_stream.c", COMPONENT_DIRECTORY / "json_stream.c"]
SEED_DIRECTORY = ROOT / "plugin" / "test" / "fuzz_json_stream_seeds"
DEPENDENCIES = {"lwjson": ROOT / "lumilang" / "engine" / "deps" / "lwjson.json",
                "jsontestsuite": ROOT / "panel" / "test" / "deps" / "jsontestsuite.json"}
SANITIZER_FLAGS = ["-fsanitize=fuzzer,address,undefined", "-fno-sanitize-recover=undefined"]


def fetched(name):
    """The checkout of one pinned dependency (tools/fetchdep.py)."""
    result = subprocess.run([sys.executable, str(ROOT / "tools" / "fetchdep.py"), str(DEPENDENCIES[name])],
                            capture_output=True, text=True)
    if result.returncode:
        sys.exit(f"fuzz_json_stream: fetching {name} failed:\n{result.stderr}")
    return Path(result.stdout.strip())


def build_and_run(work_directory, budget, corpus_directory=None):
    """`budget` is libFuzzer's -runs/-max_total_time list; a `corpus_directory` keeps new finds across runs."""
    compiler = shutil.which("clang")
    if not compiler:
        sys.exit("fuzz_json_stream needs clang (libFuzzer): apt-get install -y clang llvm libclang-rt-18-dev")
    binary = work_directory / "fuzz_json_stream"
    build = subprocess.run([compiler, "-Wall", "-Wextra", *SANITIZER_FLAGS, "-g", "-O1", "-o", str(binary),
                            f"-I{COMPONENT_DIRECTORY / 'include'}", f"-I{fetched('lwjson') / 'lwjson' / 'src' / 'include'}",
                            *map(str, SOURCES)])
    if build.returncode:
        return build.returncode
    suite = sorted((fetched("jsontestsuite") / "test_parsing").glob("*.json"))
    scratch = fuzz_seed.prime_corpus(work_directory / "corpus", [SEED_DIRECTORY], suite)
    print(f"corpus: {len(list(scratch.iterdir()))} seeds ({len(suite)} from JSONTestSuite)", flush=True)
    corpus_arguments = [str(scratch)]
    if corpus_directory is not None:
        corpus_directory.mkdir(parents=True, exist_ok=True)
        corpus_arguments.insert(0, str(corpus_directory))
    return subprocess.run([str(binary), *budget, "-max_len=8192", *corpus_arguments]).returncode


def main():
    arguments = fuzz_seed.argument_parser(__doc__, default_runs=3_000_000).parse_args()
    with tempfile.TemporaryDirectory(prefix="fuzz-json-stream-") as work_directory:
        return build_and_run(Path(work_directory), fuzz_seed.budget(arguments), arguments.corpus_dir)


if __name__ == "__main__":
    sys.exit(main())
