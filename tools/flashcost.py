#!/usr/bin/env python3
"""flashcost - what each change costs in flash: the panel image built for esp32s3 and esp32c3 (--targets adds esp32p4), commit by commit.

    flashcost.py BASE HEAD [--md]       build both, print the delta (and a PR-comment table with --md)
    flashcost.py measure [--commit REV]    rows for one commit, to stdout
    flashcost.py record  [--commit REV] [--pr N]   append them to benchmarks/flash-history.csv
    flashcost.py backfill --from REV [--step N]    coarse pass over commits touching a flash input, then bisect > 16 B changes
    flashcost.py bisect TARGET METRIC GOOD BAD     which commits moved text/data/bss/bin_bytes
    flashcost.py ledger [--out FILE]               per-commit flash cost table (the 'what did each fix cost' view)

The image is `plugc.py --target T build SET`, SET being the recorded history's set less the TV remote that left the tree
(rows are keyed by set; main's ship set has since added lumilang-remote). On demand only: nothing in CI runs it. text/data/bss are the ELF's (binutils size); bin_bytes is the app .bin, i.e. the flash the image takes.
Builds go into one worktree and are incremental; a commit that does not build, whose set does not resolve or is over budget is
a row with a status, never an abort. Shares its Store, bisect and ranking with tools/memhistory.py.

@req MEA-1
"""
import argparse
import csv
import glob
import os
import re
import shutil
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import memhistory as mh                                    # noqa: E402

ROOT = mh.ROOT
VERSION = "1"
CSV_PATH = ROOT / "benchmarks" / "flash-history.csv"
SET = "launcher plugin-manager calculator clock-faces mqtt-link"
TARGETS = ["esp32s3", "esp32c3"]
COLUMNS = ["commit", "commit_date", "subject", "pr", "content_key", "target", "set", "status",
           "text", "data", "bss", "bin_bytes", "flash_bytes", "build_seconds", "note", "tool_version"]
METRICS = ["text", "data", "bss", "bin_bytes", "flash_bytes"]
THRESHOLD = 16                                  # bytes: below this a step is not a cost worth a row in the ledger
INPUT_PATHS = ["panel", "plugin", "boards", "lumilang/schema", "lumilang/engine", "lumilang/include", "lumilang/ports", "tools/wasmsim",
               "plugin/targets.json"]
SIZE_TOOL = {"esp32s3": "xtensa-esp32s3-elf-size", "esp32c3": "riscv32-esp-elf-size", "esp32p4": "riscv32-esp-elf-size"}
SUBCOMMANDS = {"measure", "record", "backfill", "bisect", "ledger", "diff", "clean", "selftest"}


def key(r):
    return (r["commit"], r["target"], r["set"])


def size_tool(target):
    on_path = shutil.which(SIZE_TOOL[target])
    if on_path:
        return on_path
    tools = Path(os.environ.get("IDF_TOOLS_PATH", "/opt/esp")) / "tools"
    hits = sorted(glob.glob(str(tools / "*" / "*" / "*" / "bin" / SIZE_TOOL[target])))
    if not hits:
        raise RuntimeError(f"{SIZE_TOOL[target]} not found under {tools}")
    return hits[-1]


def elf_sizes(elf, target):
    """(text, data, bss) of an ELF, binutils Berkeley format."""
    out = mh.sh([size_tool(target), str(elf)], check=True).stdout.splitlines()
    return [int(x) for x in out[1].split()[:3]]


def flash_bytes(elf, target):
    """Sum of the .flash.* output sections (code and rodata that live in flash): unlike panel.bin it is not padded."""
    out = mh.sh([size_tool(target), "-A", str(elf)], check=True).stdout.splitlines()
    return sum(int(ln.split()[1]) for ln in out if ln.startswith(".flash.") and len(ln.split()) > 1)


def row_from_build(builddir, target, meta, seconds=0, status="ok", note=""):
    row = {k: "" for k in COLUMNS}
    row.update(meta, target=target, set=SET, status=status, build_seconds=round(seconds),
               note=note, tool_version=VERSION)
    if status == "ok":
        bin_, elf = Path(builddir) / "panel.bin", Path(builddir) / "panel.elf"
        text, data, bss = elf_sizes(elf, target)
        row.update(text=text, data=data, bss=bss, bin_bytes=bin_.stat().st_size, flash_bytes=flash_bytes(elf, target))
    return row


def flash_meta(rev):
    m = mh.commit_meta(rev)
    m["content_key"] = mh.content_key(rev, paths=INPUT_PATHS)
    return m


def _run_idf_build(wt, target):
    """(status, builddir, seconds, reason) for one `plugc.py build` invocation. No staleness check:
    see build_image, which wraps this with the verification that makes its "ok" trustworthy."""
    t0 = time.time()
    r = mh.sh([sys.executable, "plugin/plugc.py", "--target", target, "build", *SET.split(), "--name", "flashcost"],
              cwd=wt, timeout=3600)
    secs = time.time() - t0
    m = re.search(r"built \S+ for \S+: .* -> (\S+\.bin)", r.stdout)
    if m:
        return "ok", Path(m.group(1)).parent, secs, ""
    lines = (r.stdout + r.stderr).splitlines()
    err = [ln for ln in lines if re.search(r"error:", ln)] or [ln for ln in lines if re.search(r"error|refused|FAILED", ln)]
    failed = "the build failed" in r.stderr or not r.stderr.startswith("refused")
    return ("build_failed" if failed else "refused"), None, secs, (err[0] if err else "")[:200]


def _elf_is_fresh(builddir, since):
    """False when panel.elf predates `since`: ninja decided this build had nothing to do, so the
    artefact on disk is still whichever commit was last linked here - not necessarily this one."""
    if not builddir:
        return False
    elf = Path(builddir) / "panel.elf"
    return elf.exists() and elf.stat().st_mtime > since


def build_image(wt, target):
    """(status, builddir, seconds, reason) for one target at the worktree's checkout.

    #3149: an incremental build that reports "ok" is not proof it rebuilt anything - the shared
    worktree carries over whatever `setdir/build` ninja left behind, and touch_changed's mtime bump
    is a heuristic, not a guarantee (a tie on a 1s-resolution filesystem, clock skew against
    whatever actually ran the build, a path touch_changed missed). When that heuristic misses, ninja
    silently relinks nothing and panel.elf is still the *previous* commit's - exactly the bug
    reported there: base and head "built" fine and reported identical figures because head was
    never actually rebuilt. So an "ok" here is checked against the wall-clock moment the build
    started: if panel.elf was not rewritten since, the build directory is wiped and rebuilt from a
    clean slate exactly once (slower, but a clean build cannot be stale). If panel.elf is *still*
    not fresh after that, this refuses to call it "ok" at all - the caller gets a status it must
    treat as not-comparable, never a row that looks like a real measurement.
    """
    t0 = time.time()
    status, bdir, secs, why = _run_idf_build(wt, target)
    if status == "ok" and not _elf_is_fresh(bdir, t0):
        shutil.rmtree(bdir, ignore_errors=True)
        status, bdir, secs2, why = _run_idf_build(wt, target)
        secs += secs2
        if status == "ok" and not _elf_is_fresh(bdir, t0):
            return "stale_build", None, secs, "panel.elf did not change even after a forced clean rebuild"
    return status, bdir, secs, why


def touch_changed(wt, old, new):
    """Make every file the checkout changed newer than anything built from the old tree: a stamp that
    ties or lags an object's is skipped by ninja. A speed optimisation, not a correctness guarantee -
    build_image verifies the result and forces a clean rebuild rather than trust it blindly (#3149)."""
    when = time.time() + 2
    for p in mh.git("diff", "--name-only", old, new, repo=wt).splitlines():
        if (wt / p).exists():
            os.utime(wt / p, (when, when))


def worktree(rev, work):
    wt = work / "flash-wt"
    if not wt.exists():
        mh.git("worktree", "add", "--detach", str(wt), rev)
    else:
        old = mh.git("rev-parse", "HEAD", repo=wt).strip()
        mh.git("checkout", "-q", "-f", "--detach", rev, repo=wt)
        touch_changed(wt, old, "HEAD")
    mh.git("submodule", "update", "--init", "--recursive", "-q", repo=wt, check=False)
    mh.git("clean", "-qfd", repo=wt)
    return wt


def missing_plugins(rev):
    """Plugin ids of SET the commit does not have: the set cannot be built there."""
    return [p for p in SET.split() if mh.sh(["git", "cat-file", "-e", f"{rev}:plugin/plugins/{p}"], cwd=ROOT).returncode]


def measure_commit(rev, work, targets=TARGETS, log=print, here=False):
    meta = flash_meta(rev)
    gone = missing_plugins(rev)
    if gone:
        return [dict({k: "" for k in COLUMNS}, **meta, target=t, set=SET, status="missing", tool_version=VERSION)
                for t in targets]
    wt = ROOT if here else worktree(rev, work)
    rows = []
    for t in targets:
        log(f"build {meta['commit']} {t} ...")
        status, bdir, secs, why = build_image(wt, t)
        if status != "ok":
            log(f"  {status}: {why}")
        rows.append(row_from_build(bdir, t, meta, secs, status, why))
    return rows


class OutOfBudget(Exception):
    pass


class Session:
    def __init__(self, a):
        self.a = a
        self.deadline = time.time() + a.budget_minutes * 60 if getattr(a, "budget_minutes", 0) else 0
        self.work = mh.work_dir(a)
        self.store = mh.Store(a.csv, mh.mainline_rank(), COLUMNS, key)
        self.targets = a.targets.split(",") if a.targets else TARGETS
        self.builds = 0
        self.seconds = 0.0

    def log(self, m):
        print(m, file=sys.stderr, flush=True)

    def measure(self, rev):
        c = mh.sha12(rev)
        if self.store.has(c):
            return self.at(c)
        if self.deadline and time.time() > self.deadline:
            raise OutOfBudget
        rows = measure_commit(rev, self.work, self.targets, self.log)
        self.builds += len(rows)
        self.seconds += sum(float(r["build_seconds"] or 0) for r in rows)
        self.store.add(rows)
        self.store.save()
        return self.at(c)

    def at(self, c):
        return {(r["target"], "x"): r for r in self.store.rows if r["commit"] == c}


def differs(a, b, thr=THRESHOLD):
    for k in set(a) & set(b):
        x, y = a[k], b[k]
        if x["status"] != y["status"]:
            return True
        if x["status"] == "ok" and any(abs(int(x[m]) - int(y[m])) > thr for m in METRICS if x[m] != "" and y[m] != ""):
            return True
    return False


def resolve(s, cands):
    """Bisect every pair of measured neighbours whose flash differs, until adjacent."""
    def get(i):
        return s.at(cands[i]) if s.store.has(cands[i]) else None

    def ok(i):
        r = get(i)
        return bool(r) and all(x["status"] != "build_failed" for x in r.values())

    def step(i, j):
        return differs(get(i), get(j))

    def ensure(i, j):
        mid = (i + j) // 2
        for m in sorted(range(i + 1, j), key=lambda x: (abs(x - mid), x < mid)):
            s.measure(cands[m])
            if ok(m):
                return m
        return None

    out, measured = [], [i for i in range(len(cands)) if ok(i)]
    for i, j in zip(measured, measured[1:]):
        if step(i, j):
            mh.attribute(step, ensure, i, j, out)
    return out


def cmd_measure(a):
    s = Session(a)
    rows = measure_commit(a.commit, s.work, s.targets, s.log, a.here)
    w = csv.DictWriter(sys.stdout, COLUMNS, lineterminator="\n")
    w.writeheader()
    w.writerows(rows)
    return 0


def cmd_record(a):
    s = Session(a)
    meta = flash_meta(a.commit)
    if a.pr:
        meta["pr"] = a.pr
    if s.store.has(meta["commit"]) or s.store.has_content(meta["content_key"], None):
        print(f"{meta['commit']}: same flash inputs as a recorded commit, nothing appended")
        return 0
    rows = measure_commit(a.commit, s.work, s.targets, s.log, a.here)
    for r in rows:
        r["pr"] = meta["pr"]
    s.store.add(rows)
    s.store.save()
    print(f"{meta['commit']}: {len(rows)} rows appended")
    return 0


def cmd_backfill(a):
    s = Session(a)
    cands = list(dict.fromkeys(([mh.sha12(a.start)] if a.include_start else []) + mh.candidates(a.start, a.to, paths=INPUT_PATHS)))
    pick = {0, len(cands) - 1} | set(range(0, len(cands), a.step))
    s.log(f"{len(cands)} candidates, coarse pass builds {len(pick)} x {len(s.targets)} targets")
    try:
        for i in sorted(pick):
            s.measure(cands[i])
        resolve(s, cands)
    except OutOfBudget:
        s.log("time budget used up: rerun the same command to continue where it stopped")
    s.log(f"image builds: {s.builds}, {s.seconds:.0f}s ({s.seconds / max(s.builds, 1):.0f}s each)")
    return 0


def cmd_bisect(a):
    s = Session(a)
    lo, hi = mh.sha12(a.good), mh.sha12(a.bad)
    cands = list(dict.fromkeys([lo] + mh.candidates(lo, hi, paths=INPUT_PATHS) + [hi]))
    s.targets = [a.target]
    s.measure(lo)
    s.measure(hi)

    def val(i):
        r = s.at(cands[i]).get((a.target, "x"))
        return r if r and r["status"] == "ok" else None

    def d(i, j):
        x, y = val(i), val(j)
        return bool(x and y and abs(int(x[a.metric]) - int(y[a.metric])) > a.threshold)

    def ensure(i, j):
        for m in sorted(range(i + 1, j), key=lambda m: abs(m - (i + j) // 2)):
            s.measure(cands[m])
            if val(m):
                return m
        return None

    out = []
    if d(0, len(cands) - 1):
        mh.attribute(d, ensure, 0, len(cands) - 1, out)
    for i, j in out:
        m = mh.commit_meta(cands[j])
        print(f"{m['commit']} {m['commit_date'][:10]} {a.metric} {val(i)[a.metric]} -> {val(j)[a.metric]}  {m['subject']}")
    return 0


def deltas(rows):
    """{commit: {"row": r, target: {"prev": commit, metric: delta}}} for steps between ok rows of a target over THRESHOLD."""
    by_t = {}
    for r in rows:
        if r["status"] == "ok":
            by_t.setdefault(r["target"], []).append(r)
    out = {}
    for t, rs in by_t.items():
        for x, y in zip(rs, rs[1:]):
            d = {m: int(y[m]) - int(x[m]) if x[m] != "" and y[m] != "" else 0 for m in METRICS}
            if any(abs(v) > THRESHOLD for v in d.values()):
                out.setdefault(y["commit"], {"row": y})[t] = dict(d, prev=x["commit"])
    return out


def ledger(rows, span=None):
    """span(prev, commit) -> flash-input commits that step covers; over 1 the cell is a range, not one commit's cost."""
    head = ["| commit | date | PR | title | s3 text | s3 data | s3 bin | c3 text | c3 data | c3 bin |", "|---|---|---|---|---|---|---|---|---|---|"]
    out = []
    for c, v in deltas(rows).items():
        r, cells, size = v["row"], [], 0
        for t in TARGETS:
            d = v.get(t)
            n = span(d["prev"], c) if d and span else 1
            mark = "" if n <= 1 else f" (of {n})"
            cells += [f"{d[m]:+d}{mark}" if d else "" for m in ("text", "data", "bin_bytes")]
            size = max([size] + [abs(d[m]) for m in METRICS] if d else [size])
        out.append((size, f"| {c} | {r['commit_date'][:10]} | {('#' + r['pr']) if r['pr'] else ''} "
                    f"| {r['subject'].replace('|', '/')} | " + " | ".join(cells) + " |"))
    return "\n".join(head + [line for _, line in sorted(out, key=lambda t: -t[0])]) + "\n"


def cmd_ledger(a):
    text = ledger(mh.Store(a.csv, mh.mainline_rank(), COLUMNS, key).rows,
                  lambda p, c: len(mh.candidates(p, c, paths=INPUT_PATHS)))
    Path(a.out).write_text(text) if a.out else print(text)
    return 0


def table(base, head, rows_b, rows_h):
    out = ["| target | metric | " + base + " | " + head + " | delta |", "|---|---|---|---|---|"]
    for t in TARGETS:
        b, h = rows_b.get(t), rows_h.get(t)
        if not b or not h or b["status"] != "ok" or h["status"] != "ok":
            out.append(f"| {t} | | {b['status'] if b else '-'} | {h['status'] if h else '-'} | not comparable |")
            continue
        for m in METRICS:
            if b[m] != "" and h[m] != "":
                out.append(f"| {t} | {m} | {int(b[m]):,} | {int(h[m]):,} | {int(h[m]) - int(b[m]):+,} |")
    return "\n".join(out) + "\n"


def refuse_all_zero(base, head, rows_b, rows_h, changed):
    """An all-zero table for revisions whose flash inputs differ is a stale build, not a free change: say so.

    Needs at least one metric both sides actually measured "ok": `all()` over no pairs at all (both
    sides build_failed, or build_image gave up with "stale_build") is vacuously True, which would
    raise the same "identical figures" message for a pair that was never comparable in the first
    place - table() already says that more accurately as "not comparable" per target.
    """
    pairs = [(rows_b[t][m], rows_h[t][m]) for t in rows_b if t in rows_h for m in METRICS
             if rows_b[t]["status"] == "ok" == rows_h[t]["status"] and rows_b[t][m] != "" != rows_h[t][m]]
    zero = bool(pairs) and all(x == y for x, y in pairs)
    if changed and zero:
        raise SystemExit(f"flashcost: {base}..{head} change flash inputs ({changed.splitlines()[-1].strip()}) but every figure is identical - "
                         f"a stale build or the same tree twice. Not printing a table. Delete {{work}}/flash-wt and retry, or --allow-zero.")


def cmd_diff(a):
    s = Session(a)
    rows = {}
    for rev in (a.base, a.head):
        c = mh.sha12(rev)
        have = {r["target"]: r for r in s.store.rows if r["commit"] == c and r.get("flash_bytes")}
        if not all(t in have for t in s.targets):
            have = {r["target"]: r for r in measure_commit(rev, s.work, s.targets, s.log)}
        rows[rev] = have
    changed = mh.sh(["git", "diff", "--stat", a.base, a.head, "--", *INPUT_PATHS], cwd=ROOT).stdout
    if not a.allow_zero:
        refuse_all_zero(a.base, a.head, rows[a.base], rows[a.head], changed)
    md = table(a.base, a.head, rows[a.base], rows[a.head])
    print(f"flash cost of {a.head} against {a.base}, set: {SET}\n")
    print(md)
    if a.md:
        print("<!-- flashcost -->\n**Flash cost** (`tools/flashcost.py`, bytes; image `" + SET + "`)\n\n" + md)
    return 0


def cmd_selftest(a):
    """Known delta end to end: a 1 KB const array added to luminode.c must show up as +1 KB of flash on a real build."""
    s = Session(a)
    base = mh.sha12(a.commit)
    wt = worktree(base, s.work)
    src = wt / "lumilang" / "engine" / "luminode.c"
    src.write_text(src.read_text() + "\nstatic const unsigned char flashcost_probe[1024] = {1, 2, 3};\nvolatile unsigned char flashcost_sink;\n"
                              "__attribute__((constructor)) static void flashcost_probe_use(void) { flashcost_sink = ((volatile const unsigned char *) flashcost_probe)[flashcost_sink]; }\n")
    for c in (["add", "lumilang/engine/luminode.c"], ["-c", "user.name=a", "-c", "user.email=a@b", "commit", "-qm", "flashcost probe"]):
        mh.git(*c, repo=wt)
    head = mh.git("rev-parse", "HEAD", repo=wt).strip()
    rows = {r: {x["target"]: x for x in measure_commit(r, s.work, s.targets, s.log)} for r in (base, head)}
    bad = [t for t in s.targets if not 1000 <= int(rows[head][t]["flash_bytes"]) - int(rows[base][t]["flash_bytes"]) <= 1200]
    for t in s.targets:
        print(t, "flash_bytes", rows[base][t]["flash_bytes"], "->", rows[head][t]["flash_bytes"])
    print("selftest:", "FAILED for " + ",".join(bad) if bad else "ok, +1 KB shows")
    return 1 if bad else 0


def cmd_clean(a):
    mh.sh(["git", "worktree", "remove", "--force", str(mh.work_dir(a) / "flash-wt")], cwd=ROOT)
    print("flash worktree removed")
    return 0


def normalise(argv):
    """`flashcost.py [--csv F ...] BASE HEAD [options]` is `... diff BASE HEAD [options]`."""
    i = 0
    while i < len(argv) and argv[i].startswith("-") and argv[i] in ("--csv", "--work", "--targets"):
        i += 2
    if i < len(argv) and not argv[i].startswith("-") and argv[i] not in SUBCOMMANDS:
        return argv[:i] + ["diff"] + argv[i:]
    return argv


def main(argv=None):
    argv = normalise(list(sys.argv[1:] if argv is None else argv))
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--csv", default=str(CSV_PATH))
    ap.add_argument("--work", help="work directory (default $MEMHISTORY_WORK or ~/.cache/memhistory)")
    ap.add_argument("--targets", help=",".join(TARGETS))
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("diff")
    p.add_argument("base")
    p.add_argument("head")
    p.add_argument("--md", action="store_true", help="also print the PR-comment markdown")
    p.add_argument("--allow-zero", action="store_true", help="print an all-zero table even though the flash inputs differ")
    p.set_defaults(fn=cmd_diff)
    for n, fn in (("measure", cmd_measure), ("record", cmd_record)):
        p = sub.add_parser(n)
        p.add_argument("--commit", default="HEAD")
        p.add_argument("--here", action="store_true")
        p.add_argument("--pr")
        p.set_defaults(fn=fn)
    p = sub.add_parser("backfill")
    p.add_argument("--from", dest="start", required=True)
    p.add_argument("--to", default="HEAD")
    p.add_argument("--step", type=int, default=16)
    p.add_argument("--include-start", action="store_true")
    p.add_argument("--budget-minutes", type=int, default=0, help="stop starting builds after this long; the CSV keeps what was done")
    p.set_defaults(fn=cmd_backfill)
    p = sub.add_parser("bisect")
    p.add_argument("target", choices=TARGETS)
    p.add_argument("metric", choices=METRICS)
    p.add_argument("good")
    p.add_argument("bad")
    p.add_argument("--threshold", type=int, default=THRESHOLD, help="bytes; a larger value finds only the big steps, in fewer builds")
    p.set_defaults(fn=cmd_bisect)
    p = sub.add_parser("ledger")
    p.add_argument("--out")
    p.set_defaults(fn=cmd_ledger)
    sub.add_parser("clean").set_defaults(fn=cmd_clean)
    p = sub.add_parser("selftest", help="a 1 KB const array must show as +1 KB (two real builds)")
    p.add_argument("--commit", default="HEAD")
    p.set_defaults(fn=cmd_selftest)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
