#!/usr/bin/env python3
"""Build and run test_fval.c: fval parses what cJSON parses, and holds less.

    python3 panel/test/test_fval.py            build and run
    python3 panel/test/test_fval.py --keep     ...and keep the binary
    python3 panel/test/test_fval.py --where    the cc, the cJSON and the corpus
    python3 panel/test/test_fval.py --help     this text

Exits non-zero if the build fails or any check does.

`panel/main/fval.c` is the flat, offset-indexed representation that is meant
to replace cJSON inside `lumilang.c` - 3.45x smaller across the documents in this
tree, on the target's block sizes. Nothing calls it yet. It lands ahead of the
migration because the migration rewrites ~260 call sites in one file and this
half can be reviewed and measured without touching that file at all;
`~/research/reports/lumilang-parser.md` carries the costing.

The oracle is cJSON itself, on this tree's own documents, so the suite grows
when the tree does rather than when somebody remembers to extend it. That is
the same shape as `lumilang/test_layout.py`'s recorded dumps and the opposite of
a table of constants.

Same build shape and the same cJSON resolution as `test_lumilang_algo.py` next to
it - deliberately, because that is the file a reader will compare this one
against, and because `plugin/host/harness.py` already resolves cJSON in one
place with the reasoning written down (PLAB-20). It links no LVGL, real or
faked: fval has no dependency on the renderer, and building it without one is
how that stays true.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "plugin" / "host"))

import harness  # noqa: E402  - for CJSON and CC only; see the docstring

SOURCES = [
    HERE / "test_fval.c",
    ROOT / "panel" / "main" / "fval.c",
]

INCLUDES = [ROOT / "panel" / "main"]

# Where the documents are. Every root is passed to the binary, which sweeps
# each one and one level below it - enough for `lumilang/fixtures/` and for
# `plugin/plugins/<id>/`, and not so much that it wanders into a build tree.
# `lumilang/` alone reaches `lumilang/fixtures/`, `lumilang/test_trees/` and the rest,
# because the binary descends one level from each root it is given. Naming
# `lumilang/fixtures` here as well would count every fixture twice - which is
# exactly what it did until the totals were read against the report's.
CORPUS = [
    ROOT / "lumilang",
    ROOT / "plugin" / "plugins",
]

WARN = ["-Wall", "-Wextra", "-Werror"]


def cjson():
    c = Path(harness.CJSON)
    if (c / "cJSON.c").exists():
        return c
    sys.exit(
        f"cJSON is not where harness.py resolves it ({c}).\n"
        "This test compares against cJSON, so it cannot be built without it.\n"
        "Either compose a plugin set in this lab (which fetches\n"
        "espressif/cjson into panel/managed_components/), or point $CJSON_DIR\n"
        "at a checkout of DaveGamble/cJSON - and note that espressif/cjson\n"
        "1.7.19~2 is upstream *master*, not the v1.7.19 tag: the tag's\n"
        "cJSON.c has a different md5."
    )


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
            print(f"src    {s}")
        for c in CORPUS:
            print(f"docs   {c} ({'present' if c.exists() else 'MISSING'})")
        return 0

    if "--keep" in args:
        # Deliberately leaked, because that is what --keep means. It prints
        # where, so the person who asked for it can find it and delete it.
        return build_and_run(tempfile.mkdtemp(prefix="fval-"), cj, keep=True)
    # TemporaryDirectory and not mkdtemp: the directory has to go when the
    # BUILD fails too, and the hand-rolled cleanup only ran on the success
    # path - which left an fval-* directory behind in CI and in a lab on
    # exactly the runs somebody would be re-running.
    with tempfile.TemporaryDirectory(prefix="fval-") as tmp:
        return build_and_run(tmp, cj, keep=False)


def build_and_run(tmp, cj, keep):
    out = Path(tmp) / "test_fval"
    cmd = [harness.CC, *WARN, "-O1", "-o", str(out)]
    cmd += [f"-I{p}" for p in INCLUDES] + [f"-I{cj}"]
    cmd += [str(s) for s in SOURCES] + [str(cj / "cJSON.c"), "-lm"]
    build = subprocess.run(cmd)
    if build.returncode:
        return build.returncode

    run = subprocess.run([str(out)] + [str(c) for c in CORPUS if c.exists()])
    if keep:
        print(f"binary kept at {out}")
    return run.returncode


if __name__ == "__main__":
    sys.exit(main())
