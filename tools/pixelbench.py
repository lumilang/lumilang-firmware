#!/usr/bin/env python3
"""pixelbench - the fixed benchmark set of the pixel accelerators and its ledger: one row per merged step, each read against the one before. @req MEA-20

    pixelbench.py build TREE                         build TREE's psramtrace bench image (counters on) and print its directory
    pixelbench.py run TREE OUT [--set NAME...] [--size WxH...] [--band N] [--jobs 1]
                                                     boot the image on QEMU esp32s3 (-icount shift=3) per document and size: OUT/results.json
    pixelbench.py row OUT --id ID --note TEXT [--commit SHA] [--images DIR...] [--lvbase STORE/SHA] [--carried WHY]
                                                     append one row to benchmarks/pixel-ledger.jsonl (its per-document figures to benchmarks/pixel-ledger/ID.json)
    pixelbench.py carry RESULTS.json OUT [--band N]  step 1's lb.py results as OUT/results.json, for rows carried from an earlier measurement
    pixelbench.py chart                              write benchmarks/pixel-ledger.md: each row against the previous one, every slower row named
    pixelbench.py check                              the counters stay off in every shipped build, and the ledger is well formed
    pixelbench.py flushcheck TREE OUT                an empty screen's first draw at both sizes: under 1 instruction per extra flushed pixel
    pixelbench.py identical BASE.elf HEAD.elf        the two images' loaded sections hold the same bytes (the flag-off proof)
    pixelbench.py selftest                           break each rule and expect a refusal

Sets (benchmarks/pixel-set.json): blend (the 7 documents the blend kernels move), three_d (turntable_house_v2, instrument_radar, voxel_house,
kusama_house) and band (lvbase's band). Per document and size: instructions [QEMU esp32s3, ICOUNT] of build, first draw and step (the patch window
and its settle windows), the draw split by the counters (rows made, scalar mix, kernel body, kernel head and tail, set-up, row placement), the
frame hash, and the bench's own flush work (hashing and copying what it flushes, which no board does), left out of those instructions. A row also holds, when given, host callgrind Ir per phase (lvbase's band.json), LumiLang flash per chip (lvbase's chips.json) and each
image's flash and internal RAM (imagebudget.py measure); the heap after boot is the bench's internal free before the first document.
The counters exist only under CONFIG_PAINT_METER, set by tools/psramtrace/bench.sdkconfig alone. `run` looks each boot up in
tools/benchcache.py's store by the booted image's bytes and QEMU's own (`--no-cache` boots every one). @req MEA-21"""
import argparse
import hashlib
import json
import os
import re
import shutil
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

import benchnode

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import benchcache  # noqa: E402
LEDGER = ROOT / "benchmarks" / "pixel-ledger.jsonl"
DETAIL = ROOT / "benchmarks" / "pixel-ledger"
CHART = ROOT / "benchmarks" / "pixel-ledger.md"
SETS = ROOT / "benchmarks" / "pixel-set.json"
SIZES = ("480x480", "320x240")
SPLIT = ("rows_made", "rows_made_calls", "mix_scalar", "mix_scalar_calls", "mix_scalar_pixels", "kernel_body", "kernel_head_tail",
         "kernel_setup", "kernel_calls", "kernel_pixels", "kernel_groups", "place_row")   # paint_meter.h's enum, in order
FLAG = "CONFIG_PAINT_METER"
BENCH_FRAGMENT = "tools/psramtrace/bench.sdkconfig"


def fail(message):
    sys.exit(f"pixelbench: {message}")


def numeric_patches(state, steps):
    """The first `steps` numeric scalar keys of a document's state, each changed, as patches that accumulate."""
    out = []
    for key, value in state.items():
        if isinstance(value, bool) or not isinstance(value, (int, float)):
            continue
        out.append({key: value + 7 if isinstance(value, int) else round(value + 0.37, 3)})
        if len(out) == steps:
            break
    return out


QEMU_FLAGS = ["-nographic", "-M", "esp32s3", "-m", "8M", "-icount", "shift=3,sleep=off"]
CACHE = benchcache.Cache("pixelbench", enabled=False, quiet=True)


def qemu_digest():
    """QEMU's executable and the esp32s3 ROM files beside it: what a boot runs besides the image."""
    found = shutil.which("qemu-system-xtensa")
    if not found:
        fail("qemu-system-xtensa is not on PATH (it is under /opt/esp/tools/qemu-xtensa/*/qemu/bin in a lab)")
    executable = Path(found).resolve()
    roms = sorted((executable.parent.parent / "share").rglob("esp32s3*"))
    files = [executable, *roms, *map(Path, benchcache.libraries(executable))]
    return benchcache.digest_text([benchcache.file_digest(path) for path in files if path.is_file()])


def boot(image, timeout):
    """The bench's serial text from one boot of IMAGE under QEMU esp32s3 (-icount shift=3,sleep=off), until it says done or faults."""
    process = subprocess.Popen(["qemu-system-xtensa", *QEMU_FLAGS, "-drive",
                                f"file={image},if=mtd,format=raw", "-serial", "mon:stdio"], stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, text=True, errors="replace")
    lines = []
    timer = threading.Timer(timeout, process.terminate)
    timer.start()
    try:
        for line in process.stdout:
            lines.append(line)
            if line.startswith("@@PSRT done") or re.search(r"Guru Meditation|abort\(\) was called|Backtrace:", line):
                break
    finally:
        timer.cancel()
        process.terminate()
        seconds = reaped(process)
    return "".join(lines), seconds


def reaped(process, grace=30):
    """The CPU seconds of `process` alone, reaped by wait4 and killed after `grace` seconds: RUSAGE_CHILDREN would mix the boots
    that threads (tools/vectorframes.py) run side by side."""
    deadline = time.monotonic() + grace
    while True:
        pid, status, usage = os.wait4(process.pid, os.WNOHANG)
        if pid:
            process.returncode = os.waitstatus_to_exitcode(status)
            if process.stdout:
                process.stdout.close()
            return usage.ru_utime + usage.ru_stime
        if time.monotonic() > deadline:
            process.kill()
            deadline = float("inf")
        time.sleep(0.05)


def booted(image, timeout):
    """One boot's result (done, windows, the bench's own lines), from the store when this image was booted on this QEMU before."""
    def measure(_):
        text, seconds = boot(image, timeout)
        benchcache.add_cost(seconds)
        return {"status": "ok" if "@@PSRT done ok" in text else "unfinished", "windows": parse(text),
                "psrt": [json.loads(line) for line in re.findall(r"^@@PSRT (\{.*\})\s*$", text, re.M)]}
    inputs = {"image": benchcache.file_digest(image), "qemu": qemu_digest(), "flags": QEMU_FLAGS, "tier": "QEMU esp32s3 icount",
              "scripts": benchcache.tool_digest(Path(__file__).resolve())}
    return CACHE.measured("qemu-boot", f"{image.name} boot", inputs, measure, declared=[image])


def parse(text):
    """The windows of a boot: instructions, flushes, the bench's own flush work and pixels (a bench from before it reported them has none), hashes and counters."""
    rows = {int(found[1]): {"n": int(found[1]), "kind": found[2], "idx": int(found[3]), "instructions": int(found[4]), "flushes": int(found[5]),
                            **({"flush_work": int(found[6]), "pixels": int(found[7])} if found[6] else {})}
            for found in re.finditer(r"^@@W (\d+) (\S+) (-?\d+) (\d+) (\d+) -?\d+(?: (\d+) (\d+))?", text, re.M)}
    for found in re.finditer(r"^@@H (\d+) \S+ -?\d+ flush=(\w+) frame=(\w+) bytes=(\d+)", text, re.M):
        if int(found[1]) in rows:
            rows[int(found[1])].update(flush=found[2], frame=found[3])
    for found in re.finditer(r"^@@M (\d+) \S+ -?\d+((?: \d+)+)$", text, re.M):
        if int(found[1]) in rows:
            rows[int(found[1])]["meter"] = [int(value) for value in found[2].split()]
    return [rows[number] for number in sorted(rows)]


def phases(windows):
    """Build, first draw and step instructions, the draw's and the step's counters, and the frame hash after the last window that flushed."""
    def total(kinds):
        return sum(window["instructions"] for window in windows if window["kind"] in kinds)

    def split(kinds):
        sums = [0] * len(SPLIT)
        for window in windows:
            if window["kind"] in kinds and "meter" in window:
                sums = [total_so_far + part for total_so_far, part in zip(sums, window["meter"])]
        return dict(zip(SPLIT, sums))
    frames = [window["frame"] for window in windows if "frame" in window]
    digest = hashlib.sha256("".join(frames).encode()).hexdigest()[:16] if frames else None
    step = {"patch", "settle", "patch_err"}
    flush_work = {name: sum(window.get("flush_work", 0) for window in windows if window["kind"] in kinds) for name, kinds in (("draw", {"draw"}), ("step", step))}
    return {"build": total({"build"}), "draw": total({"draw"}), "step": total(step), "bench_flush_work": flush_work,
            "draw_split": split({"draw"}), "step_split": split(step), "frames": digest}


def documents(names):
    """Document paths of the named sets, once each, in set order."""
    sets = json.loads(SETS.read_text())
    seen, out = set(), []
    for name in names:
        if name not in sets:
            fail(f"no set {name!r} (sets: {', '.join(sets)})")
        for path in sets[name]["documents"]:
            if path not in seen:
                seen.add(path)
                out.append((name, path))
    return out


def measure(module, document, patches, size, settle, band, out, timeout, build=None):
    """The bench's serial text from one boot of DOCUMENT at SIZE with these patches, on BUILD's image (module.BUILD's by default)."""
    width, height = (int(part) for part in size.split("x"))
    module.WORK[Path(document).name.removesuffix(".lumi.json")] = {"patch": patches}
    namespace = argparse.Namespace(arm="A", cmin=0, w=width, h=height, dpi=150, band=band, idle=0, static=1,
                                   settle=settle, reserve=16384, track=False)
    _, blob = module.pair(str(document), namespace, out)
    image = out / "flash.pair.bin"
    shutil.copyfile(Path(build or module.BUILD) / "flash.bin", image)
    with open(image, "r+b") as handle:
        handle.seek(module.OTA1)
        handle.write(blob)
    return booted(image, timeout)


def run(arguments):
    global CACHE
    CACHE = benchcache.tool_cache("pixelbench", enabled=not arguments.no_cache)
    tree = Path(arguments.tree).resolve()
    module = psramtrace_of(tree)
    out = Path(arguments.out)
    out.mkdir(parents=True, exist_ok=True)
    results_file = out / "results.json"
    results = json.loads(results_file.read_text()) if results_file.exists() else {}
    sets = json.loads(SETS.read_text())
    for size in arguments.size:
        for set_name, path in documents(arguments.set):
            stem = Path(path).name.removesuffix(".lumi.json")
            key = f"{stem}.{size}"
            state_path = Path(tree / path).with_name(f"{stem}.state.json")
            state = json.loads(state_path.read_text()) if state_path.exists() else {}
            found = measure(module, tree / path, numeric_patches(state, sets[set_name]["steps"]), size, sets[set_name]["settle"],
                            arguments.band, out, arguments.timeout)
            results[key] = {"set": set_name, "done": found["status"] == "ok", "band": arguments.band, "windows": found["windows"],
                            "psrt": found["psrt"]}
            print(f"{key}: {'ok' if results[key]['done'] else 'UNFINISHED'} {len(found['windows'])} windows", flush=True)
            results_file.write_text(json.dumps(results, indent=1))


EMPTY_DOCUMENT = {"lumilang": 1, "id": "empty", "root": {"type": "box", "width": "fill", "height": "fill"}}


def flushcheck(arguments):
    """An empty screen's first draw at both sizes grows by under one instruction per extra flushed pixel, and the flush work left out is reported."""
    module = psramtrace_of(Path(arguments.tree).resolve())
    out = Path(arguments.out)
    out.mkdir(parents=True, exist_ok=True)
    document = out / "empty.lumi.json"
    document.write_text(json.dumps(EMPTY_DOCUMENT))
    draws = {}
    for size in SIZES:
        draws[size] = next((window for window in measure(module, document, [], size, 0, arguments.band, out, arguments.timeout)["windows"]
                            if window["kind"] == "draw" and window["flushes"]), None)
        if not draws[size]:
            fail(f"flushcheck: the empty document's first draw at {size} flushed nothing")
    large, small = draws["480x480"], draws["320x240"]
    pixels = large.get("pixels", 480 * 480) - small.get("pixels", 320 * 240)   # no figure: an older bench, whose first draw flushes the glass
    growth = (large["instructions"] - small["instructions"]) / pixels
    work = large.get("flush_work", 0) / large.get("pixels", 480 * 480)
    print(f"flushcheck [QEMU esp32s3]: empty first draw 320x240 {small['instructions']:,} -> 480x480 {large['instructions']:,} instructions, "
          f"{growth:.2f} a pixel more over {pixels:,} more pixels; bench flush work {work:.2f} a pixel, left out")
    if growth >= 1:
        fail(f"flushcheck: the empty first draw grows {growth:.2f} instructions a flushed pixel: the bench counts its own flush work")
    if work < 1:
        fail("flushcheck: the bench reports no flush work: it no longer hashes what it flushes, or no longer says so")


def psramtrace_of(tree):
    """psramtrace.py of TREE (its own constants name its own build directory)."""
    sys.path[:0] = [str(tree / "tools"), str(tree / "lumilang")]
    import importlib
    return importlib.import_module("psramtrace")


def build(arguments):
    module = psramtrace_of(Path(arguments.tree).resolve())
    module.build()
    print(module.BUILD)


def carry(arguments):
    """Step 1's lb.py results (icount per window, no counters) as pixelbench's results.json, for the ledger's first rows."""
    raw = json.loads(Path(arguments.results).read_text())
    out = {}
    for key, entry in raw.items():
        stem, _label, size = key.split(".")
        windows = [{**{name: window[name] for name in ("n", "kind", "idx", "flushes", "flush", "frame") if name in window}, "instructions": window["icount"]} for window in entry["windows"]]
        out[f"{stem}.{size}"] = {"set": "blend", "done": entry["done"], "band": arguments.band, "windows": windows, "psrt": entry.get("psrt", [])}
    target = Path(arguments.out)
    target.mkdir(parents=True, exist_ok=True)
    (target / "results.json").write_text(json.dumps(out, indent=1))
    print(f"carried {len(out)} document-sizes into {target}")


def image_figures(directories):
    """Flash and internal RAM of each built image: imagebudget.py's records, by chip."""
    out = {}
    for directory in directories:
        text = subprocess.run([sys.executable, str(ROOT / "tools/imagebudget.py"), "measure", directory, "--format", "json"],
                              capture_output=True, text=True, check=True).stdout
        for record in json.loads(text):
            if record.get("metric") in ("flash", "flash_code", "flash_rodata", "dram_static", "iram_code", "image_bytes") and "part" not in record:
                out.setdefault(record["chip"], {})[record["metric"]] = record["head"]
    return out


def size_totals(per, size):
    """One size's totals over its documents: the phases, the draw's and the step's counters, and how many documents."""
    keys = [key for key in per if key.endswith("." + size)]
    totals = {name: sum(per[key][name] for key in keys) for name in ("build", "draw", "step")}
    totals["bench_flush_work"] = {phase: sum(per[key]["bench_flush_work"][phase] for key in keys) for phase in ("draw", "step")}
    for part in ("draw_split", "step_split"):
        totals[part] = {name: sum(per[key][part][name] for key in keys) for name in SPLIT}
    return {**totals, "documents": len(keys)}


def row(arguments):
    results = json.loads((Path(arguments.out) / "results.json").read_text())
    per = {}
    for key, entry in sorted(results.items()):
        if not entry["done"]:
            fail(f"{key} did not finish: no row from a partial run")
        per[key] = {**phases(entry["windows"]), "set": entry["set"], "band": entry["band"]}
    heap = [entry["psrt"][0]["int_free"] for entry in results.values() if entry["psrt"] and "int_free" in entry["psrt"][0]]
    new = {"id": arguments.id, "date": time.strftime("%Y-%m-%d"), "commit": arguments.commit, "note": arguments.note,
           "carried": arguments.carried, "bands": sorted({item["band"] for item in per.values()}),
           "qemu": {size: size_totals(per, size) for size in SIZES if any(key.endswith("." + size) for key in per)},
           "heap_internal_free_after_boot_median": int(statistics.median(heap)) if heap else None}
    if arguments.images:
        new["images"] = image_figures(arguments.images)
    if arguments.lvbase:
        new["host"] = host_figures(Path(arguments.lvbase))
    DETAIL.mkdir(parents=True, exist_ok=True)
    (DETAIL / f"{arguments.id}.json").write_text(json.dumps(per, indent=1, sort_keys=True) + "\n")
    if any(existing["id"] == arguments.id for existing in ledger()):
        fail(f"the ledger has a row {arguments.id} already")
    with LEDGER.open("a") as handle:
        handle.write(json.dumps(new, sort_keys=True) + "\n")
    print(f"row {arguments.id}: {len(per)} document-sizes")


def host_figures(store):
    """Callgrind Ir per phase summed over lvbase's band rows, and LumiLang's compiled-alone text per chip, from lvbase's stored files."""
    out = {}
    if (store / "band.json").exists():
        sums = {}
        for item in json.loads((store / "band.json").read_text()).values():
            for phase, value in (item.get("ir") or item).items():
                if phase.startswith("ph_") and isinstance(value, (int, float)):
                    sums[phase] = sums.get(phase, 0) + int(value)
        out["callgrind_ir_summed_over_band"] = sums
    if (store / "chips.json").exists():
        out["lumilang_objects"] = json.loads((store / "chips.json").read_text())
    return out


def ledger():
    return [json.loads(line) for line in LEDGER.read_text().splitlines() if line.strip()] if LEDGER.exists() else []


def percent(after, before):
    return f"{(after - before) / before * 100:+.2f} %" if before else "n/a"


def size_table(rows, size):
    """One size's table: each row's draw and step over the documents it and the row before it measured, and the change against that row."""
    lines = [f"## {size}", "", "| row | note | docs | draw | draw vs before | step | step vs before |", "|---|---|---|---|---|---|---|"]
    before = None
    for row_of in rows:
        mine = {key: figures for key, figures in detail(row_of["id"]).items() if key.endswith("." + size)}
        if not mine:
            continue
        common = sorted(set(mine) & set(before)) if before else list(mine)
        draw, step = (sum(mine[key][phase] for key in common) for phase in ("draw", "step"))
        moved = [percent(draw, sum(before[key]["draw"] for key in common)), percent(step, sum(before[key]["step"] for key in common))] if before else ["first row"] * 2
        carried = f" (carried: {row_of['carried']})" if row_of.get("carried") else ""
        lines.append(f"| {row_of['id']} | {row_of['note']}{carried} | {len(common)} of {len(mine)} | {draw:,} | {moved[0]} | {step:,} | {moved[1]} |")
        before = mine
    return lines + [""]


def slower_lines(rows):
    """Every document, size and phase that got slower against the row before it."""
    lines = ["## Slower rows against the row before (one document, one size, one phase)", ""]
    for earlier, later in zip(rows, rows[1:]):
        earlier_rows, later_rows = detail(earlier["id"]), detail(later["id"])
        slower = [(key, phase, earlier_rows[key][phase], later_rows[key][phase]) for key in sorted(set(earlier_rows) & set(later_rows)) for phase in ("build", "draw", "step") if earlier_rows[key][phase] and later_rows[key][phase] > earlier_rows[key][phase]]
        lines.append(f"- {earlier['id']} -> {later['id']}: " + ("none" if not slower else "; ".join(
            f"{key} {phase} {before:,} -> {after:,} ({percent(after, before)} of that row)" for key, phase, before, after in slower)))
    return lines


def chart(_arguments=None):
    rows = ledger()
    lines = ["# Accelerator ledger", "",
             "One row per merged step. QEMU esp32s3 instructions (ICOUNT, -icount shift=3) of first draw and step, summed over the documents a row and the row before it both measured "
             "(the `docs` column), at each size, read against the row before. Generated by `tools/pixelbench.py chart`.", ""]
    for size in SIZES:
        lines += size_table(rows, size)
    CHART.write_text("\n".join(lines + slower_lines(rows)) + "\n")
    print("wrote", CHART)


def detail(identifier):
    path = DETAIL / f"{identifier}.json"
    return json.loads(path.read_text()) if path.exists() else {}


def sections(path):
    """The bytes of every allocated, loaded section of an ELF32 image, by name, less the application descriptor."""
    data = Path(path).read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        fail(f"{path} is not a little-endian ELF32")
    table_offset, = struct.unpack_from("<I", data, 0x20)
    entry_size, entry_count, names_index = struct.unpack_from("<HHH", data, 0x2E)
    headers = [struct.unpack_from("<IIIIIIIIII", data, table_offset + index * entry_size) for index in range(entry_count)]
    names = headers[names_index]
    out = {}
    for name, kind, flags, _address, offset, size, *_ in headers:
        label = data[names[4] + name:data.index(b"\0", names[4] + name)].decode()
        if flags & 2 and kind == 1 and label != ".flash.appdesc":
            out[label] = hashlib.sha256(data[offset:offset + size]).hexdigest()
    return out


def identical(arguments):
    base, head = sections(arguments.base), sections(arguments.head)
    differ = sorted(name for name in set(base) | set(head) if base.get(name) != head.get(name))
    if differ:
        fail(f"the images differ in {', '.join(differ)}")
    print(f"identical: {len(base)} loaded sections of {arguments.base} and {arguments.head} hold the same bytes")


def meter_leaks(root):
    """Files other than the bench's fragment that switch the counters on: an sdkconfig, a CMake or an environment line."""
    found = []
    for path in root.rglob("*"):
        if not path.is_file() or any(part in path.parts for part in (".git", ".tmp", "node_modules", "build", "managed_components", "arms", ".claude")):
            continue
        if path.suffix in (".py", ".md", ".h", ".c", ".inc", ".json", ".jsonl", ".png", ".svg", ".bin", ".js", ".ts", ".html"):
            continue
        relative = path.relative_to(root).as_posix()
        if relative in (BENCH_FRAGMENT, "panel/main/Kconfig.projbuild"):
            continue
        try:
            text = path.read_text()
        except (UnicodeDecodeError, OSError):
            continue
        if re.search(rf"^\s*(?:{FLAG}\s*=\s*y|set\s*\(\s*{FLAG}|-D\s*{FLAG}\b|{FLAG}=)", text, re.M):
            found.append(relative)
    return found


def check(arguments):
    problems = [f"{leak} switches {FLAG} on: only {BENCH_FRAGMENT} may" for leak in meter_leaks(ROOT)]
    fragment = (ROOT / BENCH_FRAGMENT).read_text()
    if f"{FLAG}=y" not in fragment:
        problems.append(f"{BENCH_FRAGMENT} no longer sets {FLAG}, so the bench counts nothing")
    kconfig = (ROOT / "panel/main/Kconfig.projbuild").read_text()
    block = kconfig[kconfig.find("config PAINT_METER"):].split("\nconfig ", 2)[0] if "config PAINT_METER" in kconfig else ""
    if "default n" not in block:
        problems.append("panel/main/Kconfig.projbuild: PAINT_METER_METER is not `default n`")
    for line in ledger() if LEDGER.exists() else []:
        if not (DETAIL / f"{line['id']}.json").exists():
            problems.append(f"ledger row {line['id']} has no per-document file in benchmarks/pixel-ledger/")
    if problems:
        fail("\n".join(problems))
    print(f"pixelbench: {FLAG} is on only in {BENCH_FRAGMENT}; {len(ledger())} ledger rows")


def selftest(_arguments=None):
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        (root / "panel/sets/esp32s3/launcher").mkdir(parents=True)
        (root / "panel/sets/esp32s3/launcher/sdkconfig.defaults").write_text("CONFIG_FOO=y\n")
        assert not meter_leaks(root), "a clean tree reads as a leak"
        (root / "panel/sets/esp32s3/launcher/sdkconfig.defaults").write_text(f"CONFIG_FOO=y\n{FLAG}=y\n")
        assert meter_leaks(root) == ["panel/sets/esp32s3/launcher/sdkconfig.defaults"], "a shipped sdkconfig switching the counters on goes unseen"
        (root / "CMakeLists.txt").write_text(f"set({FLAG} ON)\n")
        assert "CMakeLists.txt" in meter_leaks(root), "a CMake switch for the counters goes unseen"
    for text, expect in (("@@W 1 draw 0 100 2 5\n@@M 1 draw 0 " + " ".join(["3"] * 32) + "\n", 100),):
        windows = parse(text)
        assert windows[0]["instructions"] == expect and windows[0]["meter"][0] == 3, "the window parser misreads a counter line"
        assert "flush_work" not in windows[0], "an older bench's window reads as one that left its flush work out"
    window = parse("@@W 4 draw 0 100 2 5 2073600 230400\n")[0]
    assert (window["flush_work"], window["pixels"]) == (2073600, 230400), "the window parser drops the flush work or the pixels"
    assert phases([window])["bench_flush_work"] == {"draw": 2073600, "step": 0}, "the draw's flush work is not summed on its own"
    busy = subprocess.Popen([sys.executable, "-c", "import signal, time\nsignal.signal(signal.SIGTERM, signal.SIG_IGN)\n"
                             "end = time.process_time() + 0.2\nwhile time.process_time() < end: pass\nprint(flush=True)\ntime.sleep(60)"],
                            stdout=subprocess.PIPE)
    busy.stdout.readline()   # its 0.2 s are spent: a loaded runner otherwise kills it mid-loop
    busy.terminate()
    seconds = reaped(busy, grace=0.3)
    assert busy.returncode is not None and 0.15 < seconds < 5, f"a boot's own CPU reads {seconds:.2f} s, or one that ignores SIGTERM is not killed"
    print("pixelbench selftest: ok")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("build").add_argument("tree")
    command = sub.add_parser("run")
    command.add_argument("tree"), command.add_argument("out")
    command.add_argument("--set", nargs="+", default=["blend", "three_d", "band"])
    command.add_argument("--size", nargs="+", default=list(SIZES))
    command.add_argument("--band", type=int, default=51)
    command.add_argument("--timeout", type=int, default=900)
    command.add_argument("--no-cache", action="store_true", help="boot every document and size fresh and store nothing (benchcache.py)")
    command = sub.add_parser("row")
    command.add_argument("out"), command.add_argument("--id", required=True), command.add_argument("--note", required=True)
    command.add_argument("--commit", default="")
    command.add_argument("--images", nargs="*", default=[])
    command.add_argument("--lvbase")
    command.add_argument("--carried")
    sub.add_parser("chart")
    command = sub.add_parser("carry")
    command.add_argument("results"), command.add_argument("out"), command.add_argument("--band", type=int, default=51)
    sub.add_parser("check")
    command = sub.add_parser("flushcheck")
    command.add_argument("tree"), command.add_argument("out")
    command.add_argument("--band", type=int, default=51), command.add_argument("--timeout", type=int, default=900)
    command = sub.add_parser("identical")
    command.add_argument("base"), command.add_argument("head")
    sub.add_parser("selftest")
    arguments = parser.parse_args(benchnode.refuse_off_bench_node(sys.argv[1:], ("build", "run", "flushcheck"), "pixelbench"))
    {"build": build, "run": run, "row": row, "chart": chart, "carry": carry, "check": check, "flushcheck": flushcheck, "identical": identical, "selftest": selftest}[arguments.command](arguments)


if __name__ == "__main__":
    main()
