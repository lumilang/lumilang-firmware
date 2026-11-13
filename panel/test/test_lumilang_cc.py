#!/usr/bin/env python3
"""lumilang_cc's object cache: a hit reuses, a change rebuilds, a warning fails and is never kept.

    python3 panel/test/test_lumilang_cc.py

@req CI-19
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

os.environ["LUMILANG_CC_CACHE"] = tempfile.mkdtemp(prefix="lumilang-cc-test-")
import lumilang_cc  # noqa: E402  - after the cache is pointed at a scratch directory

tmp = Path(tempfile.mkdtemp(prefix="lumilang-cc-src-"))
(tmp / "h.h").write_text("#define ANSWER 1\n")
src = tmp / "a.c"
src.write_text('#include "h.h"\nint answer(void) { return ANSWER; }\n')
flags = [*lumilang_cc.WARN, "-O1", f"-I{tmp}"]
bad = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    if not ok:
        bad.append(what)


first = lumilang_cc._object(src, flags)
stamp = first.stat().st_mtime_ns
check(lumilang_cc._object(src, flags).stat().st_mtime_ns == stamp, "an unchanged source and header are not compiled again")
(tmp / "h.h").write_text("#define ANSWER 2\n")
check(lumilang_cc._object(src, flags).stat().st_mtime_ns != stamp, "a changed header rebuilds the object")
stamp = first.stat().st_mtime_ns
src.write_text('#include "h.h"\nint answer(void) { return ANSWER + 1; }\n')
check(lumilang_cc._object(src, flags).stat().st_mtime_ns != stamp, "a changed source rebuilds the object")
check(lumilang_cc._object(src, [*flags, "-DEXTRA"]) != first, "other flags are another object")
first.unlink()
check(lumilang_cc._object(src, flags).exists(), "an object gone from the cache is built again")

warns = tmp / "warns.c"
warns.write_text("static int unused(void) { return 0; }\nint answer(void) { return 1; }\n")
held = sorted(os.listdir(lumilang_cc._cache()))
try:
    lumilang_cc._object(warns, flags)
    check(False, "-Werror refuses a warning")
except subprocess.CalledProcessError:
    check(True, "-Werror refuses a warning")
check(sorted(os.listdir(lumilang_cc._cache())) == held, "and leaves nothing in the cache")
warns.write_text("int answer(void) { return 1; }\n")
check(lumilang_cc._object(warns, flags).exists(), "the fixed source then builds and is kept")
wrap = ["-Wl,--wrap=malloc"]
check(lumilang_cc.object_flags(wrap) == lumilang_cc.object_flags([]), "a link-only flag compiles the same object")
check(lumilang_cc.object_flags(["-DX", *wrap]) != lumilang_cc.object_flags(wrap), "a compile flag is another object")
check(lumilang_cc.object_flags([], records=True) != lumilang_cc.object_flags([]), "the records build is another object")
unoptimised = lumilang_cc.object_flags(["-O0"])
check(unoptimised.index("-O0") > unoptimised.index("-O1"), "a caller's -O comes after -O1, so it wins")

private = ["-DTEST_ONLY=2"]
plain = tmp / "plain.c"
plain.write_text("int plain(void) { return 1; }\n")
check(lumilang_cc._shared_object(plain, [*flags, *private], private) == lumilang_cc._object(plain, flags),
      "a source naming none of a test's macros is one object for every test")
reads = tmp / "reads.c"
reads.write_text("#ifdef TEST_ONLY\nint reads(void) { return TEST_ONLY; }\n#endif\n")
check(lumilang_cc._shared_object(reads, [*flags, *private], private) == lumilang_cc._object(reads, [*flags, *private]),
      "a source naming one is built with the test's flags")

lumilang_cc.DEPRECATED = tmp / "deprecated.tsv"
header = "file\tfunction\tcall\tcount\tobject_build\n"
lumilang_cc.DEPRECATED.write_text(header)
old = tmp / "old.c"
old.write_text("__attribute__((deprecated)) int lv_old(void);\nint answer(void) { return lv_old(); }\n")
listed = [*flags, lumilang_cc.LISTED]


def refused(source, what):
    try:
        lumilang_cc._object(source, listed)
        check(False, what)
    except subprocess.CalledProcessError:
        check(True, what)


refused(old, "a deprecated LVGL call no row lists fails")
lumilang_cc.DEPRECATED.write_text(f"{header}{lumilang_cc._relative(old)}\tanswer\tlv_old\t1\tno\n")
check(lumilang_cc._object(old, listed).exists(), "a listed one builds and is kept")
old.write_text("int answer(void) { return 1; }\n")
refused(old, "a row whose call is gone fails")
shutil.rmtree(tmp)
shutil.rmtree(os.environ["LUMILANG_CC_CACHE"])
print(f"lumilang_cc: {len(bad)} failed")
sys.exit(int(bool(bad)))
