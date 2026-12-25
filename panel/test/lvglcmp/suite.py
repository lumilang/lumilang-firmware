#!/usr/bin/env python3
"""The lvglcmp suite: one command, a stable output, and a ratchet.

    python3 panel/test/lvglcmp/suite.py run   <bindir> [--json OUT] [--no-ir]
    python3 panel/test/lvglcmp/suite.py check <bindir> [--baseline F] [--update [--raise-only | --lower-only]] [--no-ir]
    python3 panel/test/lvglcmp/suite.py record <results.json>

`run` measures every scenario in scenarios.json for every arm that scenario
names and prints one JSON document. `check` does the same and then holds the
result against the committed baseline, exiting non-zero when a figure has got
worse by more than its threshold - which is what makes this a suite rather
than a report. `record` renders a benchmarks/*.yml in the shape MEASURING.md
asks for.

`--no-ir` skips the one metric that needs valgrind. Everything CAP-3 actually
bounds - the framebuffer digest identity and ram_peak/ram_live/pool_used/
pool_max - comes from running the binary directly (see `measure()`) and never
touches valgrind; only `ir`, a separate instruction-count profile, does. CI's
`lvglcmp ratchet (CAP-3)` job (.github/workflows/build.yml) runs with this
flag because neither runner pool has valgrind installed (checked on the live
pods, 2026-09-07 - it is baked into the lab image, not into a CI runner or
ci/lib/pod.yml). This is a real, permanent narrowing of what that job
attests, not a placeholder: it does not check CAP-3's instruction-count
bounds, only its byte bounds and the digest identity. A full run, ir
included, still needs a lab - valgrind is just on `PATH` there.

WHAT IS MEASURED, AND THE BOUNDARY OF EACH FIGURE

  ir          instructions for the one operation, from callgrind with
              --toggle-collect on a named noinline wrapper. Exact,
              deterministic, and NOT a time: an x86-64 instruction is not an
              esp32 instruction and neither is a cycle. Host tier.
  ram_live    bytes this arm's own code holds when the operation is over.
              cmp_heap.c wraps the allocator, so this is counted rather than
              sampled. EXCLUDES LVGL's pool (a shared object, unwrapped) and
              the harness's own scratch (allocated outside the account).
  ram_peak    the high-water of the same, DURING the operation. Different from
              ram_live and it is the number that sizes a product: a render
              parses the incoming document before it releases the outgoing
              one, so the endpoint is not the maximum.
  ram_doc_live, ram_doc_peak
              the same two with what the harness held before the operation
              (its copy of the text) taken off: the document's own cost, the
              figure the docs' renderer reports for a streamed one
              (`tools/wasmsim/wasmsim.py ram`).
  pool_used   LVGL's pool when the operation is over, from lv_mem_monitor().
  pool_max    its high-water mark. Internal DRAM on the target, 96 KB.
  bss, data   the arm's own static internal DRAM, from `size -A` over its
              objects. Per arm, not per scenario.

THE WIDGET SCENARIOS (CAP-3)

  A scenario with `"arms": ["lumilang", "stock"]` and `pixels` draws one screen of arcs, bars, a slider, buttons or a mixed
  page twice: the lumilang arm as a document, the stock arm in C with LVGL's own lv_arc, lv_bar, lv_slider, lv_button and
  lv_label (the panel's LVGL links no widget class; the host's reference LVGL, plugin/host/harness.py SCALE_REFERENCE, does).
  The stock arm runs live here, unlike `raw`, which is read from NATIVE. Their ops: build, draw, redraw (a full invalidate),
  change (one value change and its frame), sweep (`iters` of them) and touch (`touch`, optionally after `touch_before`: a
  gesture of one pointer sample a 33 ms frame, then clock jumps past any transition until one frame flushes nothing; cmp_main.c has
  the grammar). Transitions are skipped, as the comparison prices a change from its arrival to its final picture: the lumilang
  arm's arcs opt out of the value ease (`motion` none), its pressed look snaps (`duration` 0), and the settle frames jump the clock
  (`eased` keeps 33 ms frames, for the flick, whose throw is motion and not a transition). Touch
  reaches the stock arm through an LVGL pointer indev and the lumilang arm through lumilang_input() in the same indev's read, as
  panel_input.c does. The arms draw different pixels: `diff_px` counts them, pictures.py draws them side by side.
  `check` prints each scenario's lumilang/stock figures, the ratio and every figure where lumilang is the larger.

THE SCALE GAPS (UI-124)

  A scenario with a `gap` block (scale41-*, knurl121-*) runs the lumilang arm's `scale` node against the raw arm's lv_scale,
  which the firmware no longer links: build.py gives both arms a reference LVGL with lv_scale on and patch 0015 over it.
  The arms draw different pixels, so `diff_px` (how many) is a figure of its own. Per figure the run prints the lumilang
  arm over lv_scale: the difference, the ratio, and for instructions the frames it is (one frame is 2.5 M, a C3 at 30
  fps; host instructions, so a proxy), with the reason and the PR the gap was accepted in. baseline.json's `gaps` hold
  each difference and `check` fails when one widens; `target_gaps` hold the QEMU esp32c3 and esp32s3 figures against
  the lv_scale that tree drew, which benchmarks/arc-scale/gaps.py checks in a lab.

WHAT IS NOT MEASURED HERE

  No wall-clock and no frame rate. Host instructions are not cycles; the seam
  for a QEMU cycle count is `--icount` at that tier and it is deliberately not
  built now. MEASURING.md's rule is that a figure carries what it counted, and
  a time taken here would carry a lie.

DETERMINISM

  All 164 figures were identical across four consecutive runs, including one
  after a full recompile and relink: zero movement, not "within noise". The
  thresholds below are therefore not a noise floor - they are how much a real
  change is allowed to cost before somebody has to argue for it. They carry an
  absolute floor as well as a relative one because allocator placement is the
  one thing that could move a byte figure on a different machine or libc, and
  it has not been observed to here.
"""
import argparse
import gzip
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent.parent
SCENARIOS = HERE / "scenarios.json"
BASELINE = HERE / "baseline.json"
# The raw arm, measured once on the last tree whose LVGL linked its objects with their patches (#4145), and never run again:
# its figures, and the frame buffers of the `gap` scenarios gzipped by digest.
NATIVE = ROOT / "benchmarks" / "lvglcmp-native.json"

# How much worse a figure may get before `check` fails, per metric.
#
# Instructions are exact, so 2% is not noise - it is a real regression that is
# small. The byte figures move by tens of bytes on a relink (allocator
# placement), so their floor is absolute as well as relative: a change has to
# beat BOTH to count.
THRESHOLDS = {
    "ir":        {"rel": 0.02, "abs": 0},
    "ram_live":  {"rel": 0.02, "abs": 64},
    "ram_peak":  {"rel": 0.02, "abs": 64},
    "ram_doc_live": {"rel": 0.02, "abs": 64},
    "ram_doc_peak": {"rel": 0.02, "abs": 64},
    "pool_used": {"rel": 0.02, "abs": 128},
    "pool_max":  {"rel": 0.02, "abs": 128},
    "diff_px":   {"rel": 0.02, "abs": 50},
    "bss":       {"rel": 0.01, "abs": 16},
    "data":      {"rel": 0.01, "abs": 16},
}


# The scale scenarios (UI-124) hold two arms that draw different pixels: a `gap` block in scenarios.json says why, and
# the figures below are what the repeat-built scale costs against the lv_scale the firmware drew until it left.
GAP_METRICS = ("ir", "ram_live", "ram_peak", "pool_used", "pool_max")
FRAME_INSTRUCTIONS = 2_500_000   # one frame at 30 fps on a C3 at 160 MHz
INSTRUCTION_FIGURES = ("ir", "build", "first", "redraw", "sweep", "step")


def sh(argv):
    r = subprocess.run(argv, capture_output=True, text=True)
    return r.stdout, r.stderr, r.returncode


def at(lines, tag):
    out = []
    for ln in lines.splitlines():
        if ln.startswith("@@" + tag + " "):
            out.append(json.loads(ln[len(tag) + 3:]))
    return out


def refuse_the_mock(binary):
    """No figure below this line is taken until the binary is real LVGL.

    build.py refuses at compile and link time; this covers a binary somebody
    built by hand and dropped in the directory. A share against
    panel/test/lvmock has a denominator that does not exist - cJSON reads were
    3.3% against real LVGL and 28.5% against the mock, at the same absolute
    cost (when lumilang.c used it) - so this is an exit, not a warning.
    """
    out, _, rc = sh(["nm", "-C", str(binary)])
    if rc:
        sys.exit(f"{binary}: cannot read symbols; refusing to measure")
    if any("lvmock_" in ln for ln in out.splitlines()):
        sys.exit(f"{binary} is linked against panel/test/lvmock. Refusing to "
                 f"measure: the mock fakes away the layout and the style "
                 f"cascade, which are most of a render.")


SCALE_SCREENS = ("scale41", "knurl121")   # the dials, written as `scale` nodes, which a panel is sent lowered (UI-31)


def generated_document(scenario, binary, scratch):
    """The document the lumilang arm generates for `scenario`, as the arm wrote it: the arm's `--dump-doc`, a build and nothing else."""
    (Path(scratch) / "generated").mkdir(exist_ok=True)   # apart from the resolved copy, which libdoc writes under the same name
    path = Path(scratch) / "generated" / f"{scenario['id']}.lumi.json"
    done = subprocess.run([str(binary), "--screen", scenario["screen"], "--n", str(scenario.get("n", 1)), "--op", "build",
                           "--dump-doc", str(path)], capture_output=True, text=True)
    if done.returncode or not path.exists():
        sys.exit(f"{binary} wrote no document for {scenario['id']}: exit {done.returncode}\n{done.stderr[-300:]}")
    return path


def argv_for(sc, binary, tmp, fb=None):
    argv = [str(binary), "--screen", sc["screen"], "--n", str(sc.get("n", 1)),
         "--op", sc["op"]]
    if "scroll" in sc:
        argv += ["--scroll", str(sc["scroll"])]
    if "cycles" in sc:
        argv += ["--cycles", str(sc["cycles"])]
    for option in ("iters", "touch", "touch_before"):
        if option in sc:
            argv += ["--" + option.replace("_", "-"), str(sc[option])]
    if sc["op"] == "swap":
        argv += ["--swap-to", sc.get("swap_to", "grid"),
              "--swap-n", str(sc.get("swap_n", 24))]
    if sc.get("hoist"):
        argv += ["--hoist"]
    if sc.get("eased"):
        argv += ["--eased"]
    if "doc" in sc or sc["screen"] in SCALE_SCREENS:
        sys.path[:0] = [str(ROOT / "lumilang")]    # libdoc: a document's `use` inlined (FMT-5)
        import libdoc
        doc = ROOT / sc["doc"] if "doc" in sc else generated_document(sc, binary, tmp)
        argv += ["--doc", str(libdoc.resolved_path(doc, tmp))]
    if "doc" in sc and "state" in sc:
        state_path = Path(tmp) / (sc["id"] + ".state")
        state_path.write_text(sc["state"])
        argv += ["--state-file", str(state_path)]
    if fb:
        argv += ["--fb", fb]
    return argv


# One name per measured region. The two `sheet` ops are the only ones whose
# region is the DRAW rather than the arm's own work, so they toggle on a
# wrapper of their own - see cmp_main.c for why it may not share bench_draw().
TOGGLE = {"build": "bench_build", "update": "bench_update", "draw": "bench_first_draw", "redraw": "bench_redraw",
          "scroll": "bench_scroll", "swap": "bench_swap", "change": "bench_change", "sweep": "bench_sweep", "touch": "bench_touch",
          "cycle": "bench_build", "idle": "bench_idle", "sheet": "bench_overlay_draw",
          "sheet-covered": "bench_overlay_draw"}
CG = re.compile(r"^\s*([\d,]+)\s")


NEED = ("valgrind", "callgrind_annotate")


def need_valgrind():
    """Say what is missing, once, instead of dying in a traceback per scenario.

    valgrind is baked into the lab image (k8s/esp32-lab/Dockerfile.lab) and
    just on PATH since 2026-09-17 - a lab missing it is on a stale image, not
    a stale mount. This is the line that says so instead of a per-scenario
    traceback.

    Both halves are checked, not just the interpreter: `instructions()` runs
    the scenario under `valgrind --tool=callgrind` and then reads the profile
    back with `callgrind_annotate`. They are separate binaries, so one could
    in principle go missing without the other - and if this gate looked only
    at `valgrind`, the missing half would surface as a per-scenario failure
    with `ir` absent instead of the one clear message this function exists to
    print. Name whichever is actually missing.
    """
    missing = [t for t in NEED
               if subprocess.run(["sh", "-c", "command -v " + t],
                                 capture_output=True).returncode != 0]
    if not missing:
        return
    sys.exit(
        "lvglcmp needs valgrind and callgrind_annotate for the instruction "
        "counts; this lab is missing " + " and ".join(missing) + ".\n"
        "They ship baked into the lab image (k8s/esp32-lab/Dockerfile.lab); "
        "a lab\n"
        "missing them is most likely on a node holding a stale cached image "
        "- try\n"
        "a fresh lab, or `python3 tools/idfcheck.py check` to confirm which "
        "image\n"
        "this pod is actually running.")


def instructions(sc, binary, tmp):
    outf = f"{tmp}/cg.out"
    argv = (["valgrind", "--tool=callgrind",
             f"--toggle-collect={TOGGLE[sc['op']]}",
             f"--callgrind-out-file={outf}", "--quiet"] +
            argv_for(sc, binary, tmp))
    _, _, rc = sh(argv)
    if rc:
        return None
    ann, _, rc = sh(["callgrind_annotate", "--threshold=0", outf])
    if rc:
        return None
    for ln in ann.splitlines():
        if "PROGRAM TOTALS" in ln:
            m = CG.match(ln)
            if m:
                return int(m.group(1).replace(",", ""))
    return None


def doc_cost(ram):
    """ram_live/ram_peak less what the harness held once "prepared"."""
    prep = next((r["live"] for r in ram if r.get("tag") == "prepared"), None)
    if prep is None:
        return {"ram_doc_live": None, "ram_doc_peak": None}
    return {"ram_doc_live": ram[-1]["live"] - prep,
            "ram_doc_peak": max(r["peak"] for r in ram) - prep}


def measure(sc, arm, bindir, tmp, no_ir=False):
    binary = bindir / f"cmp.{arm}.os"
    fb = f"{tmp}/{sc['id']}.{arm}.fb"
    out, err, rc = sh(argv_for(sc, binary, tmp, fb))
    if rc:
        return {"error": (err.strip()[-300:] or f"exit {rc}")}
    ram = at(out, "RAM")
    pool = at(out, "POOL")
    row = {
        "fb": hashlib.sha256(Path(fb).read_bytes()).hexdigest()[:16],
        "ram_live": ram[-1]["live"] if ram else None,
        "ram_peak": max(r["peak"] for r in ram) if ram else None,
        "allocs": ram[-1]["allocs"] if ram else None,
        "pool_used": pool[-1]["used"] if pool else None,
        "pool_max": max(p["max_used"] for p in pool) if pool else None,
        "pool_frag": pool[-1]["frag_pct"] if pool else None,
        "pool_biggest": pool[-1]["biggest"] if pool else None,
        "refused": bool(at(out, "REFUSED")),
    }
    row.update(doc_cost(ram))
    # None, not omitted: flatten() only keeps int values, so a skipped ir
    # simply does not appear in this run's figures. check() is what has to
    # know why - see its own no_ir argument - because a key baseline has and
    # this run does not is normally "no longer measured", the real regression
    # #269's own diagnosis is about, and --no-ir must not be misread as that.
    row["ir"] = None if no_ir else instructions(sc, binary, tmp)
    return row


def sections(bindir, arm):
    """Static internal DRAM, per arm, from the arm's own objects.

    `.data.rel.ro` is excluded: it exists only because the host build is
    position-independent, and those tables are const and land in flash on the
    target. Counting it would put a host artefact in a DRAM column.
    """
    objdir = bindir / f"obj.{arm}.os"
    own = {"bss": 0, "data": 0, "text": 0}
    # The widget screens' arm code is fixture, not renderer: its document text and statics grow with the scenario set (CAP-3).
    shared = {"cmp_main", "cmp_stub", "cmp_tree", "cmp_heap", "touch_pointer", "png_write", "widgets_lumilang", "widgets_native"}
    for o in sorted(objdir.glob("*.o")):
        if o.stem in shared or o.stem.startswith("hearth_") \
                or o.stem.startswith("icons_"):
            continue
        out, _, rc = sh(["size", "-A", str(o)])
        if rc:
            continue
        for ln in out.splitlines():
            p = ln.split()
            if len(p) < 2 or not p[0].startswith("."):
                continue
            try:
                n = int(p[1])
            except ValueError:
                continue
            if p[0] == ".bss":
                own["bss"] += n
            elif p[0] in (".data", ".data.rel"):
                own["data"] += n
            elif p[0] == ".text":
                own["text"] += n
    return own


def need_valgrind_unless_no_ir(no_ir):
    """The one branch --no-ir adds to run() - pulled out so run() itself
    stays at its baselined complexity (tools/complexity-baseline.json)."""
    if no_ir:
        sys.stderr.write(
            "lvglcmp: --no-ir set, instruction counts are not measured this "
            "run (no valgrind here) - digest identity and ram_peak/ram_live/"
            "pool_used/pool_max, which is what CAP-3 bounds, still are.\n")
    else:
        need_valgrind()


def record_identity(scenario, arms, measured, results):
    """The premise. Two or more arms drawing one screen must produce one
    framebuffer; a scenario that says otherwise says why, in data."""
    if len(arms) < 2 or not scenario.get("expect_identical", True):
        return
    seen = {}
    for arm in arms:
        framebuffer = measured[arm].get("fb")
        if framebuffer:
            seen.setdefault(framebuffer, []).append(arm)
    summary = (scenario["id"] + ": " +
               ", ".join(f"{'+'.join(names)}={digest}" for digest, names in seen.items()))
    if len(seen) > 1 and scenario.get("pending"):
        # Expected to differ until the named change lands. Reported,
        # never silent, and it does NOT fail the run - otherwise a
        # requirement resting on this check points at something red
        # for a reason everybody already knows.
        results["pending_diff"].append(f"{summary}  [pending {scenario['pending']}]")
    elif len(seen) > 1:
        results["identity"].append(summary)
    elif scenario.get("pending"):
        # The useful direction: the thing we were waiting for has
        # happened, and the marker is now a lie.
        results["pending_done"].append(
            f"{scenario['id']}: arms now agree — {scenario['pending']} has landed, "
            f"remove `pending` from scenarios.json so the assertion bites")


def record_pixels(scenario, results, scratch):
    """How many pixels a `gap` scenario's two arms differ in: they draw different screens, and by how much is a figure."""
    arms = results["scenarios"][scenario["id"]]["arms"]
    if scenario.get("pixels") and {"lumilang", "stock"} <= set(arms):
        results["scenarios"][scenario["id"]]["diff_px"] = pixel_difference(
            f"{scratch}/{scenario['id']}.lumilang.fb", f"{scratch}/{scenario['id']}.stock.fb")
    elif scenario.get("gap") and len(arms) > 1:
        native = NATIVE.with_name(NATIVE.stem) / f"{arms['raw'].get('fb')}.fb.gz"
        Path(f"{scratch}/{scenario['id']}.raw.fb").write_bytes(gzip.decompress(native.read_bytes()))
        results["scenarios"][scenario["id"]]["diff_px"] = pixel_difference(
            f"{scratch}/{scenario['id']}.lumilang.fb", f"{scratch}/{scenario['id']}.raw.fb")


def ladder(binary, plan):
    """Per screen, the arm's rows at growing N up to the first that fails or is refused: the largest N up is its ceiling."""
    rows = {}
    for screen, counts in plan.items():
        rows[screen] = []
        for count in counts:
            out, _, status = sh([str(binary), "--screen", screen, "--n", str(count), "--op", "build"])
            pool, refused = at(out, "POOL"), bool(at(out, "REFUSED"))
            rows[screen].append({"n": count, "rc": status, "refused": refused, "pool_max": max((row["max_used"] for row in pool), default=None)})
            if status or refused:
                break
    return rows


def ceiling(rows):
    """The largest N an arm put up, per screen."""
    return {screen: max((row["n"] for row in screen_rows if not row["rc"] and not row["refused"]), default=0)
            for screen, screen_rows in rows.items()}


def native_arm():
    """NATIVE's record: the raw arm's row per scenario, and its sections."""
    record = json.loads(NATIVE.read_text())
    return record["scenarios"], record["sections"], f"; the raw arm from {NATIVE.relative_to(ROOT)} ({record['commit'][:12]}, not re-run)"


def run(bindir, quick=False, no_ir=False):
    scratch = tempfile.TemporaryDirectory(prefix="lvglcmp-suite.")  # held: removed on return
    tmp = scratch.name
    plan = json.loads(SCENARIOS.read_text())["scenarios"]
    if quick:
        plan = plan[:4]

    need_valgrind_unless_no_ir(no_ir)
    have = [arm for arm in ("lumilang", "fastpath", "stock")
            if (bindir / f"cmp.{arm}.os").exists()]
    for arm in have:
        refuse_the_mock(bindir / f"cmp.{arm}.os")
    native, native_sections, native_note = native_arm()

    res = {
        "taken": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "tier": "host x86-64, real LVGL at the target's CONFIG_LV_* block "
                "(96 KB pool, LV_COLOR_DEPTH 16), -Os; lv_scale, lv_line and the widget classes on, with patch 0015, for the raw scale screens and the stock arm" + native_note,
        "arms": have + ["raw"],
        "sections": {**{arm: sections(bindir, arm) for arm in have}, "raw": native_sections},
        "scenarios": {},
        "identity": [],
        "pending_diff": [],
        "pending_done": [],
    }
    for sc in plan:
        arms = [a for a in sc["arms"] if a in res["arms"]]
        if not arms:
            continue
        row = {a: native.get(sc["id"], {"error": "not in the native record"}) if a == "raw" else measure(sc, a, bindir, tmp, no_ir)
               for a in arms}
        res["scenarios"][sc["id"]] = {"why": sc["why"], "arms": row}
        record_identity(sc, arms, row, res)
        record_pixels(sc, res, tmp)
        print(f"  {sc['id']}", file=sys.stderr)
    res["gaps"] = gap_rows(res, plan)
    steps = {screen: counts for screen, counts in json.loads(SCENARIOS.read_text())["ladder"].items() if screen != "why"}
    res["ladder"] = {"lumilang": ladder(bindir / "cmp.lumilang.os", steps), "raw": json.loads(NATIVE.read_text())["ladder"]}
    print(f"  ladder ceiling: lumilang {ceiling(res['ladder']['lumilang'])}, raw {ceiling(res['ladder']['raw'])}", file=sys.stderr)
    return res


def flatten(res):
    """One flat {key: number} view, which is what a ratchet can diff."""
    flat = {}
    for arm, sec in res["sections"].items():
        for k, v in sec.items():
            flat[f"section/{arm}/{k}"] = v
    for sid, sc in res["scenarios"].items():
        for arm, row in sc["arms"].items():
            for k in ("ir", "ram_live", "ram_peak", "ram_doc_live", "ram_doc_peak", "pool_used", "pool_max"):
                v = row.get(k)
                if isinstance(v, int):
                    flat[f"{sid}/{arm}/{k}"] = v
        if isinstance(sc.get("diff_px"), int):
            flat[f"{sid}/lumilang/diff_px"] = sc["diff_px"]
    return flat


def pixel_difference(first, second):
    """How many pixels two frame buffer dumps (RGB, three bytes a pixel) differ in."""
    one, two = Path(first).read_bytes(), Path(second).read_bytes()
    return sum(one[at:at + 3] != two[at:at + 3] for at in range(0, min(len(one), len(two)), 3)) \
        + abs(len(one) - len(two)) // 3


def gap_row(lumilang, native, gap):
    """What the lumilang arm costs over its native twin in one figure: the difference, the ratio, and why it is allowed."""
    return {"lumilang": lumilang, "native": native, "delta": lumilang - native,
            "ratio": round(lumilang / native, 3) if native else None, "reason": gap["reason"], "pr": gap["pr"]}


def gap_rows(results, plan):
    """{figure: gap_row} for every scenario with a `gap` and both arms, and for what each dial of an `extra_dial_of`
    scenario costs over the first one's (the difference of two builds over the dials the second has more)."""
    rows = {}
    for scenario in plan:
        arms = results["scenarios"].get(scenario["id"], {}).get("arms", {})
        if not scenario.get("gap") or not {"lumilang", "raw"} <= set(arms):
            continue
        for metric in GAP_METRICS:
            lumilang, native = arms["lumilang"].get(metric), arms["raw"].get(metric)
            if isinstance(lumilang, int) and isinstance(native, int):
                rows[f"{scenario['id']}/{metric}"] = gap_row(lumilang, native, scenario["gap"])
        first = results["scenarios"].get(scenario.get("extra_dial_of"), {}).get("arms")
        for metric in ("ram_live", "pool_used") if first else ():
            more = scenario["n"] - next(other["n"] for other in plan if other["id"] == scenario["extra_dial_of"])
            figures = [(arms[arm][metric] - first[arm][metric]) / more for arm in ("lumilang", "raw")]
            rows[f"{scenario['id']}/per_extra_dial/{metric}"] = gap_row(round(figures[0]), round(figures[1]), scenario["gap"])
    return rows


def gap_widened(now_row, old_row, key):
    """True when a gap is wider than the recorded one by more than the figure's threshold."""
    threshold = THRESHOLDS.get(key.rsplit("/", 1)[-1], {"rel": 0.02, "abs": 0})
    return now_row["delta"] > old_row["delta"] + max(old_row["lumilang"] * threshold["rel"], threshold["abs"])


def check_gaps(now, was, skip_instruction_counts=False):
    """(regressed, gone): a gap wider than the recorded one by more than the figure's threshold, a recorded one not
    measured now. The lumilang arm's own figures are held by check(); this holds how far it sits from the native one."""
    regressed, gone = [], []
    for key, old in was.items():
        if skip_instruction_counts and key.endswith("/ir"):
            continue
        if key not in now:
            gone.append(f"gap {key}")
            continue
        if gap_widened(now[key], old, key):
            regressed.append(f"gap {key}: lumilang over lv_scale {old['delta']:+,} -> {now[key]['delta']:+,} "
                             f"(lumilang {now[key]['lumilang']:,} against {now[key]['native']:,})")
    return regressed, gone


def gap_lines(gaps):
    """The gaps for a report: each reason and pull request once, then a line a figure, so every run says how far the
    repeat-built scale sits from lv_scale and why."""
    reasons = list(dict.fromkeys(f"{row['pr']}: {row['reason']}" for row in gaps.values()))
    lines = [f"[{number}] {reason}" for number, reason in enumerate(reasons, 1)]
    for key, row in gaps.items():
        ratio = f"x{row['ratio']:.2f}" if row["ratio"] else "n/a"
        frames = f", {row['delta'] / FRAME_INSTRUCTIONS:+.2f} frame" if key.rsplit("/", 1)[-1] in INSTRUCTION_FIGURES else ""
        number = reasons.index(f"{row['pr']}: {row['reason']}") + 1
        lines.append(f"{key}: lumilang {row['lumilang']:,} against lv_scale {row['native']:,}: {row['delta']:+,} ({ratio}{frames}) [{number}]")
    return lines


WIDGET_FIGURES = ("ir", "ram_live", "ram_peak", "pool_used", "pool_max")


def widget_lines(results):
    """One line a widget scenario (arms lumilang and stock, drawn by hand in C with LVGL's widgets): each figure lumilang then stock,
    the ratio, and where the lumilang arm is the larger, its excess and the share of the stock arm's figure. @req CAP-3"""
    lines = []
    for scenario_id, scenario in results["scenarios"].items():
        if not {"lumilang", "stock"} <= set(scenario["arms"]):
            continue
        lumilang, stock = scenario["arms"]["lumilang"], scenario["arms"]["stock"]
        cells = []
        for figure in WIDGET_FIGURES:
            ours, theirs = lumilang.get(figure), stock.get(figure)
            if not (isinstance(ours, int) and isinstance(theirs, int)):
                continue
            ratio = f"x{ours / theirs:.2f}" if theirs else "n/a"
            larger = f" LARGER {ours - theirs:+,} ({100 * (ours - theirs) / theirs:+.1f}% of stock)" if ours > theirs and theirs else ""
            cells.append(f"{figure} {ours:,}/{theirs:,} {ratio}{larger}")
        lines.append(f"{scenario_id}: " + "; ".join(cells) + f"; diff_px {scenario.get('diff_px')}")
    return lines


def check(res, baseline, no_ir=False):
    """Worse by more than its threshold is a failure; better is reported.

    A missing key is reported and not failed - adding a scenario should not
    go red - but a key that used to exist and does not any more IS a failure,
    because that is how a suite quietly stops covering something.

    `no_ir` is the one deliberate exception: every `ir` key IS in the
    baseline and is NOT in this run, on purpose, because nothing measured it
    (see `run()`). Without this the two would be indistinguishable and every
    --no-ir run would fail on 24+ figures it was never asked to keep -
    exactly the "gone missing" signature #269 is about, produced by the
    wrong cause. The baseline itself is untouched; a run with valgrind still
    checks `ir` against the very same file.
    """
    now, was = flatten(res), baseline["figures"]
    if no_ir:
        was = {k: v for k, v in was.items() if not k.endswith("/ir")}
    regressed, improved, gone, new = [], [], [], []
    for k, old in was.items():
        if k not in now:
            gone.append(k)
            continue
        cur = now[k]
        metric = k.rsplit("/", 1)[-1]
        t = THRESHOLDS.get(metric, {"rel": 0.02, "abs": 0})
        slack = max(old * t["rel"], t["abs"])
        if cur > old + slack:
            regressed.append(f"{k}: {old:,} -> {cur:,} "
                             f"(+{cur - old:,}, +{100 * (cur - old) / max(old, 1):.1f}%)")
        elif cur < old - slack:
            improved.append(f"{k}: {old:,} -> {cur:,} "
                            f"({cur - old:,}, {100 * (cur - old) / max(old, 1):.1f}%)")
    for k in now:
        if k not in was:
            new.append(k)
    regressed += [f"{scenario_id}/{arm}: refused, so its figures price a refusal" for scenario_id, scenario in res.get("scenarios", {}).items()
                  for arm, row in scenario.get("arms", {}).items() if row.get("refused")]
    return regressed, improved, gone, new


def lowered_figures(res, baseline, no_ir=False):
    """The baseline's figures with every improved one lowered to this run's value.

    Never raises a figure and never drops or adds one: a ratchet that only
    tightens, so it can be committed by a bot after a merge without a human
    having to decide anything. Moving a number up stays a deliberate --update.
    """
    now, was = flatten(res), dict(baseline["figures"])
    _, improved, _, _ = check(res, baseline, no_ir)
    for row in improved:
        key = row.split(":", 1)[0]
        was[key] = now[key]
    return was


def raised_figures(measured, baseline, no_ir=False):
    """The baseline's figures with every regressed one raised to this run's value, every new one added and every one no
    longer measured dropped: what a change that grows a figure records. A saving and a move inside the threshold stay as
    recorded, and so do the `ir` figures of a --no-ir run."""
    now, was = flatten(measured), dict(baseline["figures"])
    regressed, _, gone, new = check(measured, baseline, no_ir)
    for row in regressed:
        key = row.split(":", 1)[0]
        was[key] = now[key]
    for key in gone:
        del was[key]
    for key in new:
        was[key] = now[key]
    return was


def raised_gaps(now, was, no_ir=False):
    """The recorded gaps to lv_scale with every widened one at this run's and every one no longer measured dropped."""
    kept = {}
    for key, old in was.items():
        if no_ir and key.endswith("/ir"):
            kept[key] = old
        elif key in now:
            kept[key] = now[key] if gap_widened(now[key], old, key) else old
    return kept


def update_baseline(a, res):
    """check --update: every measured figure as the baseline; --raise-only what grew, appeared or vanished (a change's own
    record); --lower-only the improved ones (the scheduled run's). The two partial records keep `taken` and `tier`, which
    would conflict between any two recordings, and may run with --no-ir: they never drop an `ir` figure nothing measured."""
    if not (a.lower_only or a.raise_only):
        refuse_update_with_no_ir(a.no_ir)
    base = json.loads(Path(a.baseline).read_text())
    if a.lower_only:
        document = dict(base, figures=lowered_figures(res, base, a.no_ir))
    elif a.raise_only:
        document = dict(base, figures=raised_figures(res, base, a.no_ir), gaps=raised_gaps(res["gaps"], base.get("gaps", {}), a.no_ir))
    else:
        document = {"taken": res["taken"], "tier": res["tier"], "figures": flatten(res), "gaps": res["gaps"],
                    "target_gaps": base.get("target_gaps", {})}
    Path(a.baseline).write_text(json.dumps(document, indent=1, sort_keys=True) + "\n")
    print(f"baseline written: {a.baseline}")
    return 0


def publish_failure(regressed, gone, identity, update_command):
    """The failing figures where a reader of the check sees them first: one
    annotation each, a step-summary table and the command that moves them.

    The report above this lists improvements too, 22 of them beside the one
    that failed, so the failing figure used to be found by reading the log.
    """
    rows = [("regressed", r) for r in regressed] + [("no longer measured", g) for g in gone] \
        + [("framebuffers differ", i) for i in identity]
    for kind, row in rows:
        print(f"::error::lvglcmp {kind}: {row}")
    target = os.environ.get("GITHUB_STEP_SUMMARY")
    if rows and target:
        with open(target, "a") as fh:
            fh.write("### lvglcmp ratchet (CAP-3): what failed\n\n| kind | figure |\n|---|---|\n"
                     + "".join(f"| {k} | {r} |\n" for k, r in rows)
                     + f"\nIf the growth is intended, record it in this change: `{update_command}`\n")


def refuse_update_with_no_ir(no_ir):
    """The one branch --no-ir adds to main() - pulled out for the same
    reason as need_valgrind_unless_no_ir: main() stays at its baselined
    complexity. --update with --no-ir would write a baseline missing every
    ir figure, silently deleting them for anyone who runs with valgrind."""
    if no_ir:
        sys.exit("--update with --no-ir would write a baseline missing "
                  "every ir figure, silently deleting them for anyone "
                  "who runs with valgrind. Record from a run that has "
                  "valgrind, not from CI's --no-ir run.")


def build_argparser():
    """Pulled out of main() so an added flag's help text is not, itself, a
    line count main() has to spend against tools/complexity-baseline.json."""
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("mode", choices=("run", "check", "record", "markdown"))
    ap.add_argument("arg", help="the build directory, or for `record` a "
                                "results JSON")
    ap.add_argument("--json", help="write the results here as well as stdout")
    ap.add_argument("--baseline", default=str(BASELINE))
    ap.add_argument("--update", action="store_true",
                    help="check: write the measured figures back as the new "
                         "baseline. A deliberate act with a diff, which is "
                         "what makes moving a number reviewable.")
    only = ap.add_mutually_exclusive_group()
    only.add_argument("--lower-only", action="store_true",
                      help="check --update: write back only the figures that "
                           "improved, never a raised, dropped or added one")
    only.add_argument("--raise-only", action="store_true",
                      help="check --update: write back only the figures that "
                           "grew past their threshold, appeared or vanished; "
                           "a saving and the provenance stay as recorded")
    ap.add_argument("--out", help="markdown: write here instead of stdout")
    ap.add_argument("--note", help="markdown: a file of prose to place under "
                                   "the header — what this run is comparable "
                                   "with, and what it is not")
    ap.add_argument("--sha", help="run: the commit this was taken at, for the "
                                  "results file's header")
    ap.add_argument("--quick", action="store_true",
                    help="the first four scenarios only")
    ap.add_argument("--no-ir", action="store_true",
                    help="run/check: skip the valgrind-dependent instruction "
                         "count. Everything CAP-3 bounds - the digest "
                         "identity and the byte figures - does not need "
                         "valgrind; see the module docstring.")
    return ap


def _print_markdown(arguments):
    text = markdown(json.loads(Path(arguments.arg).read_text()),
                    Path(arguments.note).read_text() if arguments.note else None)
    if arguments.out:
        Path(arguments.out).write_text(text)
        # stderr, not stdout: --out says "write here instead of stdout",
        # and a status line on stdout would contradict that and corrupt
        # any caller piping the markdown.
        print(f"wrote {arguments.out}", file=sys.stderr)
    else:
        print(text)


def _print_run(results):
    """`run`'s one JSON document, its pending notes on stderr; the exit code."""
    print(json.dumps(results, indent=1))
    for row in results.get("pending_diff", []):
        sys.stderr.write(f"pending: {row}\n")
    for row in results.get("pending_done", []):
        sys.stderr.write(f"PENDING NOW PASSES: {row}\n")
    if results["identity"]:
        sys.stderr.write("\nFRAMEBUFFERS DIFFER where the scenario said "
                         "they must not:\n  " +
                         "\n  ".join(results["identity"]) + "\n")
        return 1
    return 1 if results.get("pending_done") else 0


def _print_check_report(results, regressed, improved, gone, new):
    for label, rows in (("REGRESSED", regressed), ("improved", improved),
                        ("no longer measured", gone), ("new", new)):
        if rows:
            print(f"\n{label}:")
            for row in rows:
                print(f"  {row}")
    if results.get("pending_diff"):
        print("\npending (expected to differ until the named change lands):")
        for row in results["pending_diff"]:
            print(f"  {row}")
    if results.get("pending_done"):
        print("\nPENDING NOW PASSES — the marker is stale:")
        for row in results["pending_done"]:
            print(f"  {row}")
    if results["identity"]:
        print("\nFRAMEBUFFERS DIFFER:")
        for row in results["identity"]:
            print(f"  {row}")


def _check_against_baseline(arguments, results):
    base = json.loads(Path(arguments.baseline).read_text())
    regressed, improved, gone, new = check(results, base, arguments.no_ir)
    gap_regressed, gap_gone = check_gaps(results["gaps"], base.get("gaps", {}), arguments.no_ir)
    regressed, gone = regressed + gap_regressed, gone + gap_gone
    _print_check_report(results, regressed, improved, gone, new)
    print("\nWidget scenarios, lumilang/stock per figure (host x86-64; the arms draw different pixels):")
    print("\n".join(f"  {line}" for line in widget_lines(results)))
    print("\nKnown gaps against lv_scale, measured this run (host x86-64):")
    print("\n".join(f"  {line}" for line in gap_lines(results["gaps"])))
    print("\nKnown gaps against lv_scale, recorded (QEMU -icount, not re-measured here):")
    print("\n".join(f"  {line}" for line in gap_lines(base.get("target_gaps", {}))))
    bad = bool(regressed or gone or results["identity"] or results.get("pending_done"))
    publish_failure(regressed, gone, results["identity"], "python3 panel/test/lvglcmp/suite.py check <build dir> --update --raise-only")
    print(f"\n{len(flatten(results))} figures, {len(regressed)} regressed, "
          f"{len(improved)} improved, {len(gone)} no longer measured — "
          f"{'FAIL' if bad else 'ok'}")
    return 1 if bad else 0


def main():
    a = build_argparser().parse_args()

    if a.mode == "record":
        print(record(json.loads(Path(a.arg).read_text())))
        return 0

    if a.mode == "markdown":
        _print_markdown(a)
        return 0

    res = run(Path(a.arg), a.quick, a.no_ir)
    if a.sha:
        res["sha"] = a.sha
    if a.json:
        Path(a.json).write_text(json.dumps(res, indent=1) + "\n")

    if a.mode == "run":
        return _print_run(res)

    if a.update:
        return update_baseline(a, res)

    return _check_against_baseline(a, res)


def record(res):
    """The results, in the shape MEASURING.md asks a committed record to take.

    Rendered rather than hand-written so that the figures in the record and
    the figures in the run cannot drift apart - which is the failure that file
    spends its first case on.
    """
    f = flatten(res)
    return RECORD.format(
        taken=res["taken"][:10],
        keypad_ir=f.get("keypad-build/lumilang/ir", 0),
        keypad_raw=f.get("keypad-build/raw/ir", 0),
        swap_peak=f.get("screen-swap/lumilang/ram_peak", 0),
        swap_live=f.get("screen-swap/lumilang/ram_live", 0),
        bss=f.get("section/lumilang/bss", 0),
        n=len(f))


def _markdown_header(results, note):
    arms = results["arms"]
    lines = [
        f"# lvglcmp results — `{results.get('sha', 'unknown')}`",
        "",
        f"- **commit** `{results.get('sha', 'unknown')}`",
        f"- **taken** {results['taken']}",
        f"- **tier** {results['tier']}",
        f"- **arms** {', '.join(arms)}",
        "",
        "Generated by `suite.py markdown`; do not edit. Every figure here "
        "is one the ratchet tracks, so a diff between two of these files "
        "is a diff of what a change cost.",
        "",
    ]
    if note:
        # Prose only, injected from a file: it cannot touch a figure, and a results file that needs a
        # paragraph on what it is comparable with should carry it.
        lines += [note.rstrip(), ""]
    lines += [
        "**Tiers.** Every number below is **host tier** — x86-64, real "
        "LVGL at the target's own `CONFIG_LV_*` block, `-Os`. "
        "Instructions are callgrind `Ir` for the named operation and are "
        "**not** cycles, times or frames per second. Bytes are counted, "
        "not sampled. Nothing here is a target measurement.",
        "",
    ]
    return lines


def _markdown_static(results):
    lines = [
        "## Static, per arm (internal DRAM and flash)",
        "",
        "| arm | `.bss` | `.data` | `.text` |",
        "|---|---:|---:|---:|",
    ]
    for arm in results["arms"]:
        sizes = results["sections"][arm]
        lines.append(f"| {arm} | {sizes['bss']:,} | {sizes['data']:,} | {sizes['text']:,} |")
    lines += [
        "",
        "`.data` excludes `.data.rel.ro`, which exists only because the "
        "host build is position-independent and is `const`, "
        "flash-resident, on the target.",
        "",
    ]
    return lines


# (metric, heading, what the figure is): one table of each, a row per scenario.
MARKDOWN_METRICS = (
    ("ir", "Instructions per operation",
     "callgrind `Ir`, host tier. Not a time."),
    ("ram_live", "Internal DRAM held after the operation (bytes)",
     "counted by a wrapped allocator; excludes LVGL's pool and the "
     "harness's own scratch."),
    ("ram_peak", "Internal DRAM peak DURING the operation (bytes)",
     "the number that sizes a product — a render parses the incoming "
     "document before releasing the outgoing one."),
    ("pool_used", "LVGL pool after the operation (bytes)",
     "`lv_mem_monitor()`; 96 KB pool."),
    ("pool_max", "LVGL pool high-water (bytes)", "`lv_mem_monitor()`."),
)


def _markdown_cell(result, metric):
    if not result:
        return "—"
    if "error" in result:
        return "**crashed**"
    if isinstance(result.get(metric), int):
        return f"{result[metric]:,}"
    return "—"


def _markdown_table(results, metric, title, note):
    arms = results["arms"]
    lines = [
        f"## {title}",
        "",
        f"*{note}*",
        "",
        "| scenario | " + " | ".join(arms) + " |",
        "|---" * (len(arms) + 1) + "|",
    ]
    for scenario_id, scenario in results["scenarios"].items():
        cells = [_markdown_cell(scenario["arms"].get(arm), metric) for arm in arms]
        lines.append(f"| `{scenario_id}` | " + " | ".join(cells) + " |")
    lines.append("")
    return lines


def _markdown_identity(results):
    lines = ["## Framebuffer identity", ""]
    if results.get("pending_diff"):
        lines += [
            "**Expected to differ until the named change lands** — the "
            "scenario says so in `scenarios.json`, with the reason:",
            "",
            *[f"- {row}" for row in results["pending_diff"]],
            "",
            "Figures for those scenarios describe a different screen per "
            "arm. They are recorded rather than omitted because the "
            "identity is the acceptance bar and its failure is evidence; "
            "they are not a comparison.",
            "",
        ]
    if results.get("pending_done"):
        lines += [
            "**A pending marker is now stale** — the arms agree, so the "
            "marker should come out of `scenarios.json` and let the "
            "assertion bite:",
            "",
            *[f"- {row}" for row in results["pending_done"]],
            "",
        ]
    if results["identity"]:
        lines += [
            "**The arms did not draw the same screen in these "
            "scenarios.** Where a scenario says that is expected, the "
            "reason is in `scenarios.json`; where it does not, no ratio "
            "taken off it means anything.",
            "",
            *[f"- {row}" for row in results["identity"]],
            "",
            "**Read every figure for those scenarios as describing a "
            "different screen per arm.** They are recorded rather than "
            "omitted because the identity is the acceptance bar and its "
            "failure is evidence; they are not a comparison.",
        ]
    else:
        lines.append("Every scenario that asserts it: all arms byte-identical.")
    lines.append("")
    return lines


def _markdown_scenarios(results):
    lines = ["## What each scenario is", ""]
    lines += [f"- **`{scenario_id}`** — {scenario['why']}" for scenario_id, scenario in results["scenarios"].items()]
    lines.append("")
    return lines


def gap_markdown(results):
    """The section of `markdown` on how far the repeat-built scale sits from lv_scale; empty with no gap scenario."""
    if not results.get("gaps"):
        return []
    return ["## LumiLang's scale against lv_scale", "",
            "Host instructions and bytes, the lumilang arm over the raw arm's lv_scale; the arms draw different pixels, "
            "`diff_px` says how many.", ""] + [f"- {line}" for line in gap_lines(results["gaps"])] + [""]


def _markdown_widgets(results):
    lines = widget_lines(results)
    return ["## Widget scenarios, lumilang against stock LVGL", ""] + [f"- {line}" for line in lines] + [""] if lines else []


def markdown(results, note=None):
    """The whole run as one committable table.

    Emitted rather than written by hand for the reason MEASURING.md spends its
    first case on: a figure and the run that produced it drift apart the
    moment a person retypes one. Two of these files sitting side by side is
    the before/after of a change, and `diff` is the tool.
    """
    parts = [_markdown_header(results, note), _markdown_static(results)]
    parts += [_markdown_table(results, *metric) for metric in MARKDOWN_METRICS]
    parts += [_markdown_identity(results), gap_markdown(results), _markdown_widgets(results), _markdown_scenarios(results)]
    return "\n".join(line for part in parts for line in part)


RECORD = """# GENERATED by `python3 panel/test/lvglcmp/suite.py record <results.json>`.
# Edit the template in suite.py, not this file: a hand edit here is reverted,
# silently, by the next person who regenerates it - which nearly happened to
# the CAP-3 header and citation below.
#
# The figures CAP-3 bounds. The suite that took them is the check that
# keeps them true: `suite.py check` is CAP-3's ratchet, and this record is
# the committed statement of what it measured and under what premise.
#
# @req CAP-3

id: lvglcmp-suite
title: What a LumiLang document costs against the same screen written by hand
taken: {taken}
by: the lvglcmp suite (panel/test/lvglcmp/suite.py), for the lumilang cost question

why: >
  Whether a screen should be sent as a document or compiled in is a per-screen
  decision nobody could make with a number, because no number existed. This is
  that number, per screen and per operation, on the two scarce resources -
  internal DRAM and the LVGL pool - plus instructions as the deterministic
  backbone. The decision waiting on it is which screens stay hand-written.

measured: >
  Per scenario and per arm: instructions for one operation; bytes of system
  heap held and peak during it; LVGL pool used and high-water. And per arm,
  once rather than per scenario: static .bss and .data, which are internal
  DRAM on the target, and .text, which is flash. All three are recorded and
  all three are in the figure count. {n} figures.
unit: instructions, and bytes

boundary: >
  Instructions are callgrind Ir for the named operation only, via
  --toggle-collect on a noinline wrapper - not a process. Heap is counted, not
  sampled: cmp_heap.c wraps malloc/free/realloc/calloc/strdup, so it is every
  allocation in the objects the binary links - lumilang.c, luminode.c and its
  generated tables, the theme, the arm - and it EXCLUDES LVGL, which is a
  shared object and unwrapped, and the harness's own scratch, which is
  allocated outside the account. LVGL's 96 KB
  pool is reported separately from lv_mem_monitor(). .data excludes
  .data.rel.ro, which exists only because the host build is
  position-independent and is const, flash-resident, on the target. No time
  and no frame rate is measured: host instructions are not cycles.

outcome: measured
value: >
  keypad build {keypad_ir} Ir against {keypad_raw} hand-written; a screen swap
  peaks at {swap_peak} bytes of heap against {swap_live} resting; {bss} bytes
  of static .bss for the renderer. The full table is in the artifacts.
unmeasurable_because: n/a

baseline: >
  Each figure's other end is the `raw` arm in the same scenario - the same
  screen written by hand, drawing a byte-identical framebuffer. That identity
  is asserted by the suite, not assumed: a scenario whose arms disagree fails
  the run.

where:
  host: a tinylab (esp32-lab-*), host tier - no QEMU, no board
  target: host x86-64, standing in for the panel; see doubt.error_sources
  toolchain: cc (Ubuntu 13.3.0), LVGL 9.6.0 from panel/managed_components
  tree: see artifacts; the suite records its own commit in the results JSON
  config: plugin/host/lv_target_config.h - the target's own CONFIG_LV_* block,
    96 KB pool, LV_COLOR_DEPTH 16 - compiled -Os; with lv_scale, lv_line, lv_flex and the
    arc, bar, slider, button and label classes on, and LVGL patch 0015 over them (harness.SCALE_REFERENCE), which the firmware no
    longer links, so the raw arm can draw the scale it drew until UI-124
  asserted: the LVGL configuration is read out of the generated header the
    firmware's sdkconfig produced, not from flags, and differs from it by those
    options alone; the binary is checked for lvmock symbols before any
    figure is taken

how: |
  python3 panel/test/lvglcmp/build.py /prof/bin os
  python3 panel/test/lvglcmp/suite.py run /prof/bin

negative_control: >
  Three, and each was run in both directions. Pointing -I at panel/test/lvmock
  produces a compile error rather than a plausible number; a binary carrying
  lvmock symbols is refused before measurement; and a scenario whose arms draw
  different pixels fails the run - which it did, catching a real virt_resync()
  bug rather than reporting a ratio off two different screens. The suite has
  been seen red.

doubt:
  confidence: medium — exact and bit-reproducible, but host figures informing a decision about a 32-bit target
  assumed: >
    That instruction counts and byte counts carry between tiers where times do
    not; and that the raw arm is what a competent person would write, which is
    one person's judgement and the softest thing here.
  not_controlled: >
    Allocator placement, which can move byte figures by tens of bytes on a
    relink - measured at zero movement across four runs including a full
    rebuild, but not guaranteed on another machine or libc. And the host's
    64-bit pointers, which inflate every heap figure against the target.
  error_sources: >
    The heap figures are 64-bit, and the direction of the error is known but
    its size is not re-measured. When the renderer parsed with cJSON the same
    documents measured 7.9-8.1 bytes of heap per document byte on the target
    against 12-14 here, because sizeof(cJSON) is 40 rather than 64. That
    ratio does not carry over: an luminode value is 8 bytes on BOTH, since it
    holds 16-bit indices and a 4-byte payload rather than pointers, so
    the host figure is expected to be much closer to the target's than it was
    - and no board has been asked, so this stays an argument from the struct
    and not a measurement.

    A measured region that stops in a different place in
    two arms silently biases every ratio - that happened once already, with
    LVGL's layout pass inside one arm's region and outside the other's, and it
    is why the region now carries a postcondition. And the raw arm is one
    person's idea of hand-written code; a better one would narrow every gap.

invalidated_by: >
  Any change to lumilang/engine/lumilang.c, to LVGL, to CONFIG_LV_MEM_SIZE,
  or to the optimisation level. The suite is the re-derivation, so the answer
  to all of these is to run it.

rederived_by: >
  python3 panel/test/lvglcmp/suite.py check /prof/bin - which also fails when
  a figure has got worse by more than its stated threshold.

committed_because: >
  The per-screen hand-write-or-send decision rests on these numbers and will
  be argued about later; and the ratchet needs a committed baseline to be a
  ratchet at all.

cites: [DEV-3, CAP-1, UI-15, CAP-3]

artifacts: >
  the bench suite report and the results JSON beside it;
  panel/test/lvglcmp/baseline.json is the committed baseline the ratchet reads.
"""


if __name__ == "__main__":
    sys.exit(main())
