#!/usr/bin/env python3
"""Build and run test_luminode.c: luminode parses what cJSON parses.

    python3 panel/test/test_luminode.py                 build and run
    python3 panel/test/test_luminode.py --help          this text
    python3 panel/test/test_luminode.py --where         the cc, the cJSON, the corpus
    python3 panel/test/test_luminode.py --keep          keep the binary, and say where
    python3 panel/test/test_luminode.py --no-gencheck   skip the staleness check on
                                                     lumilang/engine/generated/ (it
                                                     needs gperf installed)

`lumilang/engine/luminode.c` turns LwJSON's stream events into a flat array of typed
nodes, with every key and every closed-vocabulary value already an
integer, using the tables `tools/lumilanggen.py` generates from
`lumilang-tools/packages/lumilangcheck/lumilang.schema.json`. This test says it holds the same document cJSON
does, that it refuses what RFC 8259 and SEC-7 refuse (its own cases and
nst/JSONTestSuite, at panel/test/deps/jsontestsuite.json's pin), that hostile
shapes parse inside a CPU-time budget, and nothing about what it costs - a cost claim gets measured once, with
the suite, when there is one to make.

The oracle is cJSON on this tree's own documents, so the suite grows when the
tree does, and this is now the ONLY lumilang host test that links cJSON -
lumilang.c reads its document through luminode, so test_lumilang_dev3.py no
longer needs it. CI runs this in `os-e2e`, which is the
job that already fetches cJSON at the host tests' pin
(plugin/plugins/samsung-proto/deps/cjson.json), as the one step there that still links it.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "plugin" / "host"))
sys.path.insert(0, str(ROOT / "tools"))

import fetchdep  # noqa: E402
import harness  # noqa: E402  - for CJSON and CC only

LUMINODE_SOURCES = [   # the parser and its tables, shared with fuzz_luminode.py
    ROOT / "lumilang" / "engine" / "luminode.c",
    ROOT / "lumilang" / "engine" / "luminode_merge.c",
    ROOT / "lumilang" / "engine" / "generated" / "lumilang_words.c",
    ROOT / "lumilang" / "engine" / "generated" / "lumilang_value.c",
    ROOT / "lumilang" / "ports" / "host" / "lumilang_port_host.c",   # its memory: the shim's heap a test sizes
]
SOURCES = [HERE / "test_luminode.c", *LUMINODE_SOURCES]

INCLUDES = [
    ROOT / "panel" / "main",
    ROOT / "lumilang" / "include",
    ROOT / "lumilang" / "engine",
    ROOT / "lumilang" / "engine" / "generated",
    ROOT / "plugin" / "host" / "shim",   # esp_heap_caps.h: a heap a test sizes, PSRAM too
]

# Every root is passed to the binary, which sweeps each one and one level
# below it - enough for `lumilang/fixtures/` and `plugin/plugins/<id>/`, and not
# so much that it wanders into a build tree.
CORPUS = [
    ROOT / "lumilang",
    ROOT / "plugin" / "plugins",
]

WARN = ["-Wall", "-Wextra", "-Werror"]
# LeakSanitizer at exit, and a counting allocator in between: a refused
# document must hand back every byte it took (CAP-6).
# AddressSanitizer and UBSan over the parser: no out-of-bounds access or use after free. @req DEV-23
SANITIZE = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
# LeakSanitizer and the counting allocator: every parse hands back what it took. @req DEV-22
WRAP = ["-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free"]


def cjson():
    c = Path(harness.CJSON)
    if (c / "cJSON.c").exists():
        return c
    sys.exit(
        f"cJSON is not where harness.py resolves it ({c}).\n"
        "This test compares against cJSON, so it cannot be built without it.\n"
        "Point $CJSON_DIR at a checkout of DaveGamble/cJSON at the tag\n"
        "plugin/plugins/samsung-proto/deps/cjson.json pins (the firmware has none, PLG-133)."
    )


def generated_is_current(purpose="testing"):
    """A stale table is a silent wrong answer, not a build error: the parser
    would resolve a key the schema has since renamed. So the test refuses to
    run against generated output the schema has moved past."""
    r = subprocess.run(
        [sys.executable, str(ROOT / "tools" / "lumilanggen.py"), "--check"],
        capture_output=True, text=True)
    if r.returncode:
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
        sys.exit(f"lumilang/engine/generated/ is stale - regenerate before {purpose}")


def main():
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        print(__doc__)
        return 0
    cj = cjson()
    if "--where" in args:
        print(f"cc     {harness.CC}")
        print(f"cJSON  {cj}")
        for s in SOURCES:
            print(f"src    {s} ({'present' if s.exists() else 'MISSING'})")
        for c in CORPUS:
            print(f"docs   {c} ({'present' if c.exists() else 'MISSING'})")
        return 0

    if "--no-gencheck" not in args:
        generated_is_current()

    if "--keep" in args:
        return build_and_run(tempfile.mkdtemp(prefix="luminode-"), cj, keep=True)
    with tempfile.TemporaryDirectory(prefix="luminode-") as tmp:
        return build_and_run(tmp, cj, keep=False)


def build_and_run(tmp, cj, keep):
    out = Path(tmp) / "test_luminode"
    command = [harness.CC, *WARN, "-O1", *SANITIZE, *WRAP, "-o", str(out)]
    command += [f"-I{include}" for include in INCLUDES] + [f"-I{cj}", f"-I{harness.lwjson_dir()}"]
    command += [str(source) for source in SOURCES] + [str(harness.lwjson_source()), str(cj / "cJSON.c"), "-lm"]
    build = subprocess.run(command)
    if build.returncode:
        return build.returncode

    suite = fetchdep.source_dir(HERE / "deps" / "jsontestsuite.json") / "test_parsing"
    run = subprocess.run([str(out)] + [str(c) for c in CORPUS if c.exists()]
                         + ["--jsontestsuite", str(suite)])
    if keep:
        print(f"binary kept at {out}")
    return run.returncode


if __name__ == "__main__":
    sys.exit(main())
