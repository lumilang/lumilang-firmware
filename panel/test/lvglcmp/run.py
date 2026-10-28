#!/usr/bin/env python3
"""Run the whole comparison and print one JSON document.

    python3 panel/test/lvglcmp/run.py <bindir> [--quick]

Everything a figure in the report rests on is taken here, in one pass, so that
the numbers in a table were all taken from the same binaries on the same run.
What it collects, per screen and per arm:

  identity   the framebuffer's hash, for the rule the whole exercise rests
             on - if two arms' hashes differ they did not draw the same screen
             and no ratio off them means anything. **Checked, not recorded**:
             a mismatch is an exit, because a premise nothing enforces is a
             premise that holds until the one run where it does not
  ir         callgrind instruction counts for one build, one state change and
             one scroll step, with --toggle-collect pointed at the named
             noinline wrapper so the count is the operation and not a process
  pool       lv_mem_monitor() at every step, including ten build/teardown
             cycles, which is where a leak into the pool or a fragmentation
             trend shows
  heap       mallinfo2 at every step: the system heap, which on the target is
             ESP internal DRAM
  sections   size -A over each arm's own objects, split into what is the arm
             and what both arms carry

Tier: host, x86-64 Linux, real LVGL at the target's own CONFIG_LV_* block.
Instruction counts and byte counts travel between tiers; wall-clock does not,
and none is taken here.
"""
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

# The third arm is measured when it was built; see build.py's $LUMILANG_FASTPATH_DIR.
ARMS = ["lumilang", "raw"]
GRID_NS = [1, 4, 12, 24, 39, 60]
LIST_NS = [10, 20, 50, 100, 200]


MISMATCH = []
LAYOUT_OWED = []


def check_identity(key, row):
    """Every pair of arms must have drawn the same pixels, or nothing here
    means anything.

    Recorded-and-eyeballed was the acceptance bar until a reviewer pointed
    out that it is not a bar at all: three arms is three pairwise
    comparisons, and --quick makes it easier to read a table whose premise
    quietly failed. So it is checked here, on every operation that wrote a
    framebuffer, and a mismatch is collected and raised at the end - at the
    end rather than immediately so that one run says which screens disagree
    rather than only the first.

    An arm that crashed has no framebuffer and is not a mismatch: "the raw
    arm cannot render 200 rows" is one of the results this harness is for.
    """
    arms = [a for a in row if "error" not in row[a].get("build", {})]
    for op in ("build", "update", "scroll"):
        seen = {}
        for a in arms:
            fb = row[a].get(op, {}).get("fb")
            if fb:
                seen.setdefault(fb, []).append(a)
        if len(seen) > 1:
            MISMATCH.append(
                f"{key} [{op}]: " +
                ", ".join(f"{'+'.join(v)}={k}" for k, v in seen.items()))


def refuse_the_mock(binary):
    """Nothing here measures anything until the binary is real LVGL.

    build.py refuses at compile and link time; this is the half that also
    covers a binary somebody built by hand and dropped in the directory. A
    share against panel/test/lvmock has a denominator that does not exist -
    cJSON reads were 3.3% against real LVGL and 28.5% against the mock, same
    absolute cost (when lumilang.c used it) - so this is an exit, not a warning.
    """
    out = subprocess.run(["nm", "-C", str(binary)], capture_output=True,
                         text=True).stdout
    if any("lvmock_" in ln for ln in out.splitlines()):
        sys.exit(f"{binary} is linked against panel/test/lvmock. A benchmark "
                 f"against the mock has a fictional denominator; it fakes "
                 f"away the layout and the style cascade, which are most of a "
                 f"render. Refusing to measure.")
    if "lv_obj_update_layout" not in out and not subprocess.run(
            ["sh", "-c", f"ldd {binary} 2>/dev/null | grep -q lvgl"]).returncode == 0:
        sys.exit(f"{binary} does not reach real LVGL's layout pass "
                 f"(no lv_obj_update_layout, no liblvgl_host.so). Refusing to "
                 f"measure.")


def run(argv):
    r = subprocess.run(argv, capture_output=True, text=True)
    return r.stdout, r.stderr, r.returncode


def lines(out, tag):
    got = []
    for ln in out.splitlines():
        if ln.startswith("@@" + tag + " "):
            got.append(json.loads(ln[len(tag) + 3:]))
    return got


def digest(path):
    """The first 64 bits of the framebuffer's SHA-256.

    Truncated on purpose and said so: 64 bits is far past any accidental
    collision between two renders of the same screen, and a full 64-hex-digit
    hash in every row of every table is unreadable. Nothing adversarial is
    being defended against here.
    """
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()[:16]


def one(binpath, tmp, screen, n, op, extra=()):
    fb = f"{tmp}/fb.bin"
    argv = [binpath, "--screen", screen, "--n", str(n), "--op", op,
            "--fb", fb] + list(extra)
    out, err, rc = run(argv)
    if rc == 6:
        LAYOUT_OWED.append(f"{screen}/{n} [{op}] {Path(binpath).name}: "
                           + (err.strip().splitlines() or ["layout owed"])[0])
        return {"error": err.strip()[-400:]}
    if rc:
        return {"error": err.strip()[-400:] or f"exit {rc}"}
    return {
        "fb": digest(fb),
        "pool": lines(out, "POOL"),
        "heap": lines(out, "HEAP"),
        "cycle": lines(out, "CYCLE"),
        "ladder": lines(out, "LADDER"),
        "nodes": (lines(out, "NODES") or [{"nodes": None}])[0]["nodes"],
        "doc": (lines(out, "DOC") or [{"bytes": 0}])[0]["bytes"],
        "refused": lines(out, "REFUSED"),
        "region": lines(out, "REGION"),
    }


CG = re.compile(r"^\s*([\d,]+)\s")


def callgrind(binpath, tmp, screen, n, op, toggle, extra=()):
    """Instructions for one operation, from callgrind.

    --toggle-collect names the wrapper in cmp_main.c, so what is counted is
    the operation and not the process that ran it. The totals line of
    callgrind_annotate is the answer; it is exact and it is the same on every
    run, which is why it is the backbone of the whole comparison.
    """
    outf = f"{tmp}/cg.out"
    argv = ["valgrind", "--tool=callgrind", f"--toggle-collect={toggle}",
            f"--callgrind-out-file={outf}", "--quiet", binpath,
            "--screen", screen, "--n", str(n), "--op", op] + list(extra)
    out, err, rc = run(argv)
    if rc:
        return None
    ann, _, rc2 = run(["callgrind_annotate", "--threshold=0", outf])
    if rc2:
        return None
    for ln in ann.splitlines():
        if "PROGRAM TOTALS" in ln:
            m = CG.match(ln)
            if m:
                return int(m.group(1).replace(",", ""))
    return None


def sections(bindir, arm):
    """.text / .data / .bss per object, for this arm's own objects.

    Per object rather than off the executable, because the question is what
    each arm's own code costs and the executable also carries the driver, the
    stub and the PNG writer - which both arms carry identically.
    """
    objdir = Path(bindir) / f"obj.{arm}.os"
    got = {}
    for o in sorted(objdir.glob("*.o")):
        out, _, rc = run(["size", "-A", str(o)])
        if rc:
            continue
        d = {}
        for ln in out.splitlines():
            p = ln.split()
            if len(p) >= 2 and p[0].startswith("."):
                try:
                    d[p[0]] = int(p[1])
                except ValueError:
                    pass
        got[o.stem] = {
            "text": d.get(".text", 0),
            "rodata": d.get(".rodata", 0) + d.get(".rodata.str1.1", 0)
                      + d.get(".rodata.str1.8", 0) + d.get(".rodata.cst8", 0)
                      + d.get(".rodata.cst16", 0),
            "data": d.get(".data", 0) + d.get(".data.rel.ro", 0)
                    + d.get(".data.rel.ro.local", 0),
            "bss": d.get(".bss", 0),
        }
    return got


def screen_row(binary, scratch, screen, item_count):
    """One arm's figures for one screen: framebuffer digests, then instruction counts."""
    row = {}
    row["build"] = one(binary, scratch, screen, item_count, "build")
    row["update"] = one(binary, scratch, screen, item_count, "update")
    if screen == "list":
        # The scrolled framebuffer is compared too. Identity at
        # rest says the two arms build the same screen; identity
        # after a scroll says they realise the same window, which
        # is a different claim and the one virtualisation is
        # actually about.
        row["scroll"] = one(binary, scratch, screen, item_count, "scroll",
                            ["--scroll", "120"])
    row["ir_build"] = callgrind(binary, scratch, screen, item_count, "build",
                                "bench_build")
    row["ir_update"] = callgrind(binary, scratch, screen, item_count, "update",
                                 "bench_update")
    row["ir_draw"] = callgrind(binary, scratch, screen, item_count, "build",
                               "bench_draw")
    if screen == "list":
        row["ir_scroll"] = callgrind(binary, scratch, screen, item_count, "scroll",
                                     "bench_scroll",
                                     ["--scroll", "120"])
    return row


def measure_screens(binary_directory, scratch, results, quick):
    grid_ns = GRID_NS[:3] if quick else GRID_NS
    list_ns = LIST_NS[:3] if quick else LIST_NS
    plan = [("value", [1])] + [("grid", grid_ns), ("list", list_ns)]
    for screen, ns in plan:
        for item_count in ns:
            key = f"{screen}/{item_count}"
            results["screens"][key] = {}
            for arm in ARMS:
                results["screens"][key][arm] = screen_row(str(binary_directory / f"cmp.{arm}.os"), scratch, screen, item_count)
            check_identity(key, results["screens"][key])
            print(f"done {key}", file=sys.stderr)


def measure_cycles(binary_directory, scratch, results):
    """Ten build/teardown cycles: does the pool come back, and does the free space stay contiguous?"""
    for screen, item_count in (("value", 1), ("grid", 24), ("list", 50)):
        key = f"{screen}/{item_count}"
        results["cycles"][key] = {}
        for arm in ARMS:
            results["cycles"][key][arm] = one(str(binary_directory / f"cmp.{arm}.os"), scratch, screen, item_count, "cycle",
                                              ["--cycles", "10"])
        print(f"done cycles {key}", file=sys.stderr)


def ladder_rows(binary, screen, candidates):
    rows = []
    for item_count in candidates:
        stdout_text, stderr_text, exit_code = run([binary, "--screen", screen, "--n", str(item_count),
                                                   "--op", "build"])
        refused = lines(stdout_text, "REFUSED")
        pool_lines = lines(stdout_text, "POOL")
        rows.append({"n": item_count, "rc": exit_code, "refused": bool(refused),
                     "used": pool_lines[-1]["used"] if pool_lines else None,
                     "max_used": pool_lines[-1]["max_used"] if pool_lines else None,
                     "tail": (stderr_text.strip()[-160:] if exit_code else "")})
        if exit_code or refused:
            break
    return rows


def measure_ladder(binary_directory, results):
    """The practical ceiling: the largest N each arm can still put up, and
    whether the refusal past it is clean or a crash. One process per N,
    because a crash is one of the two answers and a single process that
    aborted would take the whole ladder with it."""
    for screen, candidates in (("grid", [12, 24, 39, 60, 80, 100, 120, 150, 200, 260]),
                               ("list", [10, 50, 100, 200, 300, 400, 500])):
        results["ladder"][screen] = {}
        for arm in ARMS:
            results["ladder"][screen][arm] = ladder_rows(str(binary_directory / f"cmp.{arm}.os"), screen, candidates)
        print(f"done ladder {screen}", file=sys.stderr)


def report_failures():
    """The exit code: 1 when a region left layout owing or the framebuffers differ."""
    if LAYOUT_OWED:
        sys.stderr.write(
            "\nA MEASURED REGION LEFT LAYOUT OWING — the arms did not stop in "
            "the same place, so the instruction counts above are counts of "
            "different operations and no ratio between them means anything. "
            "This is the failure that made an earlier report say lumilang costs "
            "+37% to build when end to end it costs less; see "
            "region_settled() in cmp_main.c:\n  " +
            "\n  ".join(LAYOUT_OWED) + "\n")
        return 1
    if MISMATCH:
        sys.stderr.write(
            "\nFRAMEBUFFERS DIFFER — the arms did not draw the same screen, "
            "so no ratio above means anything:\n  " +
            "\n  ".join(MISMATCH) + "\n")
        return 1
    return 0


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    bindir = Path(sys.argv[1])
    quick = "--quick" in sys.argv
    tmp = "/tmp/lvglcmp"
    Path(tmp).mkdir(parents=True, exist_ok=True)
    res = {"tier": "host x86-64, real LVGL (CONFIG_LV_MEM_SIZE=98304, 96 KiB)",
           "screens": {}, "sections": {}, "cycles": {}, "ladder": {}}

    if (bindir / "cmp.fastpath.os").exists() and "fastpath" not in ARMS:
        ARMS.append("fastpath")
    for arm in ARMS:
        refuse_the_mock(bindir / f"cmp.{arm}.os")
    res["arms"] = list(ARMS)

    measure_screens(bindir, tmp, res, quick)
    measure_cycles(bindir, tmp, res)
    measure_ladder(bindir, res)
    for arm in ARMS:
        res["sections"][arm] = sections(bindir, arm)

    print(json.dumps(res, indent=1))
    return report_failures()


if __name__ == "__main__":
    sys.exit(main())
