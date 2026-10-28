#!/usr/bin/env python3
"""lumilangcompare - two or more LumiLang document variants, the same state and the same events, in one table.

    lumilangcompare.py run VARIANT... --state S.json --event EVENT... [--board 480x480] [--tiers host,c3]
                [--box X,Y,W,H] [--json OUT] [--md OUT]
    lumilangcompare.py image                         build (or find) the QEMU c3 bench image only
    lumilangcompare.py selftest [--tiers host]       two tiny documents with a known difference

VARIANT is a document (`arc.lumi.json`), `LABEL=path`, or a generator: `gen.py ARGS` (quote it) prints the document
to stdout, or writes it to the path that replaces `{out}` in the command. `use` is inlined (FMT-5) and every variant
is measured as the same minified bytes that its `wire B` column counts. The first variant is the reference: each
other figure is followed by its ratio to it, and pixels are diffed against its frames.

--state is a JSON file (or inline JSON). An EVENT is a state patch, cumulative over the ones before it:
`[NAME:]KEY=VALUE[,KEY=VALUE]` (VALUE JSON, else a string), `[NAME:]{"key":value}` or `[NAME:]@file.json`;
`--event sweep:v0=100 --event step:v0=95` opens at --state, moves v0 to 100, then to 95. A touch is an event too,
in screen px: `[NAME:]tap@X,Y` (two frames down, the lift), `[NAME:]drag@X0,Y0,X1,Y1,N` (down, N frames moving, the
lift) and `[NAME:]press@X,Y,N` (a finger held still N frames); what it writes stays in the device's local state.
A touch has no host Ir figure (rendercost's phases are patches): its host tier is frames and pixels only.

--board is `480x480`, `800x480-round` or `240-round` (240x240, round); the draw band follows panel_display.c's
budget (23,040 B at 240 wide, else 98,304 B; --band-lines overrides). --box is the area the "redraw" column
invalidates, and the box the 2 % rule is taken in (default: the whole screen, and for a pixel diff the box
of the changed pixels).

Every figure is labelled with the tier that produced it; the tiers are never added or ratioed across:
  host x86 Ir      callgrind inclusive Ir of rendercost's phases (host_render.c --phases): parse, build, first draw,
                   and each event's patch with its 30 settle frames, from the state before it.        [meas, host]
  host wasm32 B    LVGL pool and LumiLang heap in target-sized pointers (memhistory's measure)            [meas, wasm32]
  host frames      invalidated pixels (union of the joined areas, summed over the event's refreshes) against the
                   pixels the event changed on screen (the panel before against after), per event
                   (host_render.c --inval-script, invalscan's INVEV rows), and the final frame of each step [meas, host]
  c3 instr         retired instructions under QEMU `-icount shift=3,sleep=off` (minstret) on the real esp32c3
                   image at -Os: build (lumilang_load), first draw, an idle timer pass, a box redraw, and each event
                   (the patch plus every 33 ms frame until nothing animates and nothing is owed), with LVGL pool,
                   heap and objects after the build, each variant on the same empty document.        [meas, QEMU]
`--tiers host` (default) needs `python3 tools/wasmsim/wasmsim.py build` once. `--tiers host,c3` also builds the bench
image once (plugc, debug modules `tools/lumilangcompare/`, a few minutes; later runs relink only) and boots it once; one
QEMU at a time (a lock). The bundle goes into raw flash past the QEMU table, so a new variant never rebuilds the
image. The c3 table's "changed px" is the host tier's (QEMU keeps no frame), and its header says so.

The pixel diff is host only: changed pixels, their box, their share of it; a share of at most 2 % is the 2 % box
rule's edge-level difference (UI-124), a larger one is a visible change for the designer.

Reproduce a past result: arc native against 51 polygons, QEMU c3, 480x480
    lumilangcompare.py run arc=arc_ease-480.lumi.json p51=p51_ease-480.lumi.json --state '{"v0":0}' \\
        --event sweep:v0=100 --event step:v0=95 --board 480x480 --box 40,40,400,400 --tiers host,c3

The bench image is a debug image (PANEL_DEBUG_MODULES, plugc's PLUG_DEBUG_COMPONENTS): no release build links
tools/lumilangcompare/. It measures the tree it sits in; to compare two commits, run it in each.

@req MEA-3
"""
import argparse
import fcntl
import hashlib
import json
import os
import re
import shlex
import struct
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import rendercost  # noqa: E402  (also puts lumilang/ and tools/wasmsim on the path)
import memhistory  # noqa: E402
import libdoc  # noqa: E402  a `use` of lumilang/lib/ inlined, as every renderer caller does (FMT-5)

VERSION = "1"
BENCH = ROOT / "tools" / "lumilangcompare" / "compare_bench.c"
WRAP = ROOT / "tools" / "lumilangcompare" / "wrap"
BUILD = ROOT / "tools" / "wasmsim" / "build"
BOX_RULE = 0.02   # UI-124: a change of at most 2 % of its box is an edge, more is a visible change
TARGETS = {   # bundle offset: past the QEMU table's `storage` (panel/partitions.qemu.csv), as compare_bench.c's
    "c3": {"chip": "esp32c3", "offset": 0x250000, "machine": ["esp32c3"], "watchdog": "esp32c3", "flash": "4MB", "env": {}},
    # QEMU's quad PSRAM (the octal part only glass has), so `cache` is on; a 16 MB flash, the bundle past partitions.csv's storage
    "s3": {"chip": "esp32s3", "offset": 0x800000, "machine": ["esp32s3", "-m", "8M"], "watchdog": "esp32s3", "flash": "16MB",
           "env": {"PANEL_PSRAM": "quad", "PANEL_DEBUG_DUMP": "1"}},
}
QEMU_TIERS = tuple(TARGETS)
QEMU_LOCK = Path(tempfile.gettempdir()) / "lumilangcompare-qemu.lock"


def fail(message):
    raise SystemExit(f"lumilangcompare: {message}")


# ------------------------------------------------------------------------------------------------ inputs
def parse_board(text, band_lines=None):
    """`480x480`, `800x480-round`, `240-round`: width, height, round, the draw band's lines (panel_display.c's budget)."""
    found = re.fullmatch(r"(\d+)(?:x(\d+))?(?:-(round|rect))?", text)
    if not found:
        fail(f"--board {text!r}: expected 480x480, 800x480-round or 240-round")
    width = int(found[1])
    height = int(found[2] or width)
    shape = found[3] or "rect"
    budget = 23040 if width <= 240 else 98304
    buffers = budget // (2 * width * 2) * 10 >= height and 2 or 1
    lines = band_lines or budget // (buffers * width * 2)
    return {"name": text, "width": width, "height": height, "round": shape == "round", "band_lines": lines}


def board_args(board):
    """host_render.c's flags for this board, as rendercost builds them."""
    return ["--shape", "round"] if board["round"] else []


def minified(text):
    return json.dumps(json.loads(text), separators=(",", ":"), ensure_ascii=False)


def read_variant(argument, work, index):
    """(label, minified document text) for `path`, `LABEL=path` or a generator command (`gen.py ARGS`)."""
    label = None
    found = re.match(r"^([A-Za-z][\w#-]*)=(.+)$", argument, re.S)
    if found:
        label, argument = found[1], found[2]
    words = shlex.split(argument)
    if not words:
        fail(f"variant {argument!r} is empty")
    if words[0].endswith(".py"):
        out = work / f"generated-{index}.json"
        done = subprocess.run([sys.executable, *[word.replace("{out}", str(out)) for word in words]], capture_output=True, text=True)
        if done.returncode:
            fail(f"generator {argument!r} exited {done.returncode}:\n{(done.stdout + done.stderr)[-800:]}")
        text = out.read_text() if out.exists() else done.stdout
        label = label or " ".join([Path(words[0]).stem, *words[1:]])
    else:
        path = Path(words[0])
        if not path.is_file():
            fail(f"variant {argument!r}: no such file")
        text = Path(libdoc.resolved_path(path, work)).read_text()
        label = label or path.name.removesuffix(".json").removesuffix(".lumilang")
    try:
        return label, minified(text)
    except ValueError as why:
        fail(f"variant {label!r} is not a JSON document: {why}")


def load_variants(arguments, work):
    variants, seen = [], {}
    for index, argument in enumerate(arguments):
        label, text = read_variant(argument, work, index)
        seen[label] = seen.get(label, 0) + 1
        if seen[label] > 1:
            label = f"{label} #{seen[label]}"
        path = work / f"variant-{index}.lumi.json"
        path.write_text(text)
        variants.append({"label": label, "path": path, "text": text, "wire_bytes": len(text.encode())})
    return variants


def parse_state(text):
    raw = text if text.lstrip().startswith("{") else Path(text).read_text()
    try:
        state = json.loads(raw)
    except ValueError as why:
        fail(f"--state is not a JSON file or object: {why}")
    if not isinstance(state, dict):
        fail("--state must be a JSON object")
    return state


TOUCH_FORMS = {"tap": 2, "drag": 5, "press": 3}


class Touch(str):
    """An event's touch, host_inval.inc's script step: no state patch, so a state key named `touch` stays a patch."""


def parse_touch(text):
    """`tap@X,Y`, `drag@X0,Y0,X1,Y1,N` or `press@X,Y,N` as host_inval.inc's script step, else None."""
    found = re.fullmatch(r"(tap|drag|press)@(-?\d+(?:,-?\d+)*)", text.strip())
    if not found:
        return None
    numbers = [int(number) for number in found[2].split(",")]
    if len(numbers) != TOUCH_FORMS[found[1]]:
        fail(f"--event {text!r}: {found[1]}@ takes {TOUCH_FORMS[found[1]]} numbers")
    if found[1] != "tap" and numbers[-1] < 1:
        fail(f"--event {text!r}: a {found[1]} moves or holds for at least one frame")
    if found[1] == "press":
        x, y, frames = numbers
        return Touch(f"drag {x} {y} {x} {y} {frames}")
    return Touch(" ".join([found[1], *map(str, numbers)]))


def parse_event(text, index):
    """(name, patch) for `[NAME:]KEY=VALUE,...`, `[NAME:]{json}` or `[NAME:]@file`; a touch's patch is its Touch."""
    name = f"event {index + 1}"
    found = re.match(r"^(\w[\w -]*):(?!//)(.*)$", text, re.S)
    if found and not found[1].startswith("{"):
        name, text = found[1], found[2]
    touch = parse_touch(text)
    if touch:
        return name, touch
    if text.startswith("@"):
        patch = json.loads(Path(text[1:]).read_text())
    elif text.startswith("{"):
        patch = json.loads(text)
    else:
        patch = {}
        for pair in text.split(","):
            key, equals, value = pair.partition("=")
            if not equals or not key.strip():
                fail(f"--event {text!r}: expected KEY=VALUE")
            try:
                patch[key.strip()] = json.loads(value)
            except ValueError:
                patch[key.strip()] = value
    if not isinstance(patch, dict) or not patch:
        fail(f"--event {text!r}: a patch is a non-empty JSON object")
    return name, patch


def event_states(state, events):
    """The state before each event and after it: events apply one on another; a touch leaves the server's state."""
    steps, current = [], dict(state)
    for name, patch in events:
        touch = patch if isinstance(patch, Touch) else None
        after = current if touch else {**current, **patch}
        steps.append({"name": name, "patch": patch, "before": current, "after": after, "touch": touch})
        current = after
    return steps


def parse_box(text):
    if text is None:
        return None
    try:
        x, y, width, height = (int(number) for number in text.split(","))
    except ValueError:
        fail("--box is X,Y,W,H in pixels")
    return {"x": x, "y": y, "width": width, "height": height}


# --------------------------------------------------------------------------------------------- host tier
def host_ready():
    if not (BUILD / "render.wasm").exists():
        fail(f"no {BUILD / 'render.wasm'}: run `python3 tools/wasmsim/wasmsim.py build` once")
    import metercal  # noqa: E402  builds rendercost's native render from this tree, incrementally: never a stale binary
    metercal.build_native()


def host_phases(variant, board, steps, state, frames):
    """Ir of rendercost's phases: the open from the first event's before-state, each event from its own."""
    instructions = {"events": []}
    runs = steps or [{"name": None, "before": state, "after": None}]
    for number, step in enumerate(runs):
        change = ["--again-state", json.dumps(step["after"])] if step["after"] is not None else []
        args = rendercost.custom_args(f"{board['width']}x{board['height']}", step["before"], change, board_args(board))
        phases = rendercost.tier_callgrind(variant["path"], args, argparse.Namespace(frames=frames))
        if number == 0:
            instructions.update({key: phases[key] for key in ("parse", "build", "draw")})
            instructions["open"] = instructions["parse"] + instructions["build"] + instructions["draw"]
            instructions["steady_frame"] = round(phases.get("steady_per_frame", 0))
        if step["name"] is not None:
            instructions["events"].append({"name": step["name"], "patch": phases["patch"], "settle": phases["settle"],
                                 "total": phases["patch"] + phases["settle"]})
    return instructions


def host_instructions(variant, board, steps, state, frames):
    """host_phases over the patches; a touch's row says it has no Ir figure."""
    measured = host_phases(variant, board, [step for step in steps if not step["touch"]], state, frames)
    by_name = iter(measured["events"])
    measured["events"] = [{"name": step["name"], "total": None} if step["touch"] else next(by_name) for step in steps]
    return measured


def host_memory(variant, board, state):
    """LVGL pool and LumiLang heap in wasm32 sizes (memhistory's counters) and the widget count, of the document alone."""
    wasm = BUILD / "render.wasm"
    size = f"{board['width']}x{board['height']}"
    extra = ["--dpi", "150", "--partial", *board_args(board), "--state", json.dumps(state)]
    done = memhistory.sh([str(BUILD / "wasmrun"), "--dir", str(variant["path"].parent), "--dir", str(ROOT), "--dir", str(BUILD),
                          "--", str(wasm), "--size", size, *extra, "--doc", str(variant["path"])], timeout=300)
    status, numbers = memhistory.row_from_output(done.stdout, done.stderr)
    if status not in memhistory.MEASURED:
        return {"status": status}
    memory, _, _ = memhistory.parse_output(done.stdout)
    boot = memory.get("boot", {}).get("used", 0)
    return {"status": status, "pool": numbers["pool_used"] - boot, "pool_high_water": numbers["pool_high_water"],
            "heap": numbers.get("heap_live"), "heap_peak": numbers.get("heap_peak"), "nodes": numbers["nodes"],
            "widgets": numbers["widgets"]}


def read_frames(directory, count):
    return [(Path(directory) / f"{number}.rgb").read_bytes() for number in range(count)]


def host_frames(variant, board, steps, state, work):
    """Per event: refreshes, invalidated px (union of joined areas), changed px; and the panel each step leaves."""
    frames = work / f"frames-{variant['path'].stem}"
    frames.mkdir(exist_ok=True)
    script = work / f"script-{variant['path'].stem}.txt"
    script.write_text("\n".join(["frames 1", *(step["touch"] or f"patch {json.dumps(step['after'])}" for step in steps)]) + "\n")
    size = f"{board['width']}x{board['height']}"
    args = ["--size", size, "--dpi", "150", "--partial", "--no-tree", *board_args(board), "--doc", str(variant["path"]),
            "--state", json.dumps(state), "--phases", "2", "--inval-script", str(script)]
    done = rendercost.run([str(rendercost.NATIVE), *args], env={**rendercost.ENV, "INVAL_FINAL": str(frames)})
    rows = [json.loads(line) for line in re.findall(r"^@@INVEV (\{.*\})$", done.stderr, re.M)]
    if len(rows) != len(steps) + 1:
        fail(f"{variant['label']}: host_render reported {len(rows)} steps of {len(steps) + 1}")
    events = [{"name": step["name"], "refreshes": row["drew"], "frames": row["frames"], "invalidated_px": row["union_px"],
               "changed_frame_sum_px": row["changed_px"], "stale_px": row["stale_off_edge"]}
              for step, row in zip(steps, rows[1:])]
    return {"events": events, "panels": read_frames(frames, len(rows)), "screen_px": rows[0]["screen_px"]}


def diff_panels(first, other, width, height):
    """Differing pixels between two RGB888 panels, their bounding box, the largest channel step."""
    changed, box, largest = 0, [width, height, -1, -1], 0
    stride = width * 3
    for row in range(height):
        first_row, other_row = first[row * stride:(row + 1) * stride], other[row * stride:(row + 1) * stride]
        if first_row == other_row:
            continue
        for column in range(width):
            pixel = column * 3
            if first_row[pixel:pixel + 3] != other_row[pixel:pixel + 3]:
                changed += 1
                box = [min(box[0], column), min(box[1], row), max(box[2], column), max(box[3], row)]
                largest = max(largest, max(abs(first_row[pixel + channel] - other_row[pixel + channel]) for channel in range(3)))
    return {"changed_px": changed, "box": box if changed else None, "largest_step": largest}


def box_verdict(diff, fixed_box):
    """identical / edge (within the 2 % box rule) / visible, and the share of the box that changed."""
    if not diff["changed_px"]:
        return "identical", 0.0
    if fixed_box:
        area = fixed_box["width"] * fixed_box["height"]
    else:
        x1, y1, x2, y2 = diff["box"]
        area = (x2 - x1 + 1) * (y2 - y1 + 1)
    share = diff["changed_px"] / max(1, area)
    return ("edge" if share <= BOX_RULE else "visible"), share


# ------------------------------------------------------------------------------------------ QEMU tier
@contextmanager
def qemu_lock():
    """One QEMU at a time on a shared node."""
    with open(QEMU_LOCK, "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        yield


def git_state():
    commit = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--short=9", "HEAD"], capture_output=True, text=True, check=True)
    dirty = subprocess.run(["git", "-C", str(ROOT), "status", "--porcelain", "--untracked-files=no"], capture_output=True, text=True, check=True)
    return {"commit": commit.stdout.strip() or "?", "dirty": bool(dirty.stdout.strip())}


def build_image(tier):
    """The bench image of this tree (plugc: the launcher set with the debug module and its app_main wrap); (flash image, elf)."""
    target = TARGETS[tier]
    environment = dict(os.environ, PANEL_DEBUG_MODULES=str(BENCH.relative_to(ROOT)), PLUG_DEBUG_COMPONENTS=str(WRAP.relative_to(ROOT)),
                       CCACHE_DISABLE="1", CMAKE_BUILD_PARALLEL_LEVEL="4", IDF_PY_BUILD_JOBS="4", MAKEFLAGS="-j4", **target["env"])
    done = subprocess.run([sys.executable, str(ROOT / "plugin" / "plugc.py"), "--target", target["chip"], "build", "launcher",
                           "--name", "lumilangcompare"], env=environment, cwd=ROOT, capture_output=True, text=True)
    if done.returncode:
        fail(f"the {tier} bench image did not build:\n{(done.stdout + done.stderr)[-1500:]}")
    setdir = ROOT / "panel" / "sets" / target["chip"] / "lumilangcompare"
    image = setdir / "build" / "flash_image.bin"
    elf = setdir / "build" / "panel.elf"
    if not image.exists():
        fail(f"{image} was not written by the build")
    if target["flash"] != "4MB":   # plugc merges 4 MB; the bundle lies past that on a chip with a bigger flash
        wide = image.with_name(f"flash_image_{target['flash']}.bin")
        wide.write_bytes(image.read_bytes().ljust(int(target["flash"][:-2]) << 20, b"\xff"))
        image = wide
    return image, elf


def bundle(board, variants, steps, box, warm=True):
    """The flash bundle compare_bench.c reads: a length word, then NUL-terminated fields."""
    area = box or {"x": 0, "y": 0, "width": board["width"], "height": board["height"]}
    parts = ["FCMP1", f"w={board['width']} h={board['height']} round={int(board['round'])} band={board['band_lines']} warm={int(warm)}",
             str(len(variants)), f"{area['x']},{area['y']},{area['width']},{area['height']}"]
    for variant in variants:
        parts += [variant["label"].replace('"', "'"), variant["text"], json.dumps(steps[0]["before"] if steps else {}, separators=(",", ":")),
                  str(len(steps))]
        for step in steps:
            parts += [step["name"].replace('"', "'"), f"@T {step['touch']}" if step["touch"] else json.dumps(step["after"], separators=(",", ":"))]
    body = b"".join(part.encode() + b"\0" for part in parts)
    return struct.pack("<I", len(body)) + body


def qemu_command(tier, flash):
    target = TARGETS[tier]
    return [str(qemu_binary(tier)), "-nographic", "-M", *target["machine"], "-icount", "shift=3,sleep=off", "-no-reboot",
            "-drive", f"file={flash},if=mtd,format=raw", "-serial", "mon:stdio",
            "-global", f"driver=timer.{target['watchdog']}.timg,property=wdt_disable,value=true"]


def qemu_binary(tier):
    """The emulator for the tier's instruction set: riscv32 for the c3 (espsim finds it), xtensa for the s3."""
    if tier == "c3":
        sys.path.insert(0, str(ROOT / "panel" / "tools"))
        import espsim   # finds the emulator the way every other lab command does
        return espsim.qemu_bin()
    found = sorted(Path(os.environ.get("IDF_TOOLS_PATH", "/opt/esp")).glob("tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa"))
    if not found:
        fail("no qemu-system-xtensa under the IDF tools: the s3 tier needs it")
    return found[-1]


def qemu_run(tier, image, payload, timeout):
    """Boot `image` with `payload` in raw flash past the table; the bench's console lines, until DONE."""
    target = TARGETS[tier]
    data = bytearray(image.read_bytes())
    if target["offset"] + len(payload) > len(data):
        fail(f"the bundle ({len(payload):,} B) does not fit the {tier} flash past 0x{target['offset']:x}")
    data[target["offset"]:target["offset"] + len(payload)] = payload
    with tempfile.TemporaryDirectory(prefix="lumilangcompare-qemu-") as temporary:
        flash = Path(temporary) / "flash.bin"
        flash.write_bytes(data)
        log = Path(temporary) / "console.txt"
        with qemu_lock(), open(log, "wb") as out:
            process = subprocess.Popen(qemu_command(tier, flash), stdout=out, stderr=subprocess.STDOUT, stdin=subprocess.PIPE)
            finish_qemu(process, log, timeout)
        text = log.read_text(errors="replace")
    return text


def finish_qemu(process, log, timeout):
    """Wait for the bench to end the emulator itself (-no-reboot, esp_restart); after DONE or the deadline ask it to quit
    through the monitor (Ctrl-A x): a signal may not be deliverable in a lab, and a QEMU left running spins a core."""
    deadline = time.time() + timeout
    done_at = None
    while process.poll() is None:
        now = time.time()
        if done_at is None and "@@FCMP DONE" in log.read_text(errors="replace"):
            done_at = now
        if now > deadline or (done_at and now > done_at + 20):
            process.stdin.write(b"\x01x")
            process.stdin.flush()
            try:
                process.wait(timeout=15)
            except subprocess.TimeoutExpired:
                fail(f"QEMU pid {process.pid} did not quit and is still running: end it (or its lab) by hand")
            if not done_at:
                fail(f"the bench did not finish in {timeout} s; console tail:\n{log.read_text(errors='replace')[-600:]}")
            return
        time.sleep(1)


def parse_console(text):
    """{label: {open, steady, events: [...], after}} and the BAND line, from `@@FCMP KIND {json}` lines."""
    variants, band = {}, None
    for kind, body in re.findall(r"^@@FCMP (\w+) (\{.*\})$", text, re.M):
        data = json.loads(body)
        if kind == "BAND":
            band = data
        elif kind == "FATAL":
            fail(f"the bench refused: {data.get('why')}")
        elif kind in ("OPEN", "STEADY", "AFTER", "EVENT"):
            entry = variants.setdefault(data["variant"], {"events": []})
            if kind == "EVENT":
                entry["events"].append(data)
            else:
                entry[kind.lower()] = data
    if band is None:
        crash = re.search(r"(Guru Meditation.*|abort\(\).*|assert failed.*)", text)
        fail("the bench printed no BAND line" + (f": {crash[1]}" if crash else f"; console tail:\n{text[-600:]}"))
    return variants, band


def qemu_tier(tier, board, variants, steps, box, timeout, warm=True):
    image, elf = build_image(tier)
    payload = bundle(board, variants, steps, box, warm)
    text = qemu_run(tier, image, payload, timeout)
    measured, band = parse_console(text)
    for variant in variants:
        if variant["label"].replace('"', "'") not in measured:
            fail(f"the bench measured no {variant['label']!r}; console tail:\n{text[-600:]}")
    for entry in measured.values():
        if "steady" not in entry:   # the document did not open on this chip: a row of dashes, `err` in its open record
            entry["steady"] = {"idle": None, "redraw": None, "redraw_px": None}
            entry["events"] = [{"event": step["name"], "instr": None, "refreshes": 0, "flushed_px": 0} for step in steps]
    return {"image": str(image.relative_to(ROOT)), "image_sha": hashlib.sha256(image.read_bytes()).hexdigest()[:12],
            "band": band, "variants": [measured[variant["label"].replace('"', "'")] for variant in variants]}


# ----------------------------------------------------------------------------------------------- tables
def count(value, unit=""):
    if value is None:
        return "-"
    if unit == "M":
        return f"{value / 1e6:.2f} M" if abs(value) >= 1e5 else f"{value / 1e3:.1f} k" if abs(value) >= 1e3 else f"{value}"
    return f"{value:,}"


def ratio_cell(value, reference, text=None):
    """`text` (or the count) and the ratio of `value` to the first variant's `reference`."""
    shown = text if text is not None else count(value)
    if reference is None or value is None or not reference:
        return shown
    return f"{shown} ({value / reference:.2f}x)"


def table(header, rows):
    lines = ["| " + " | ".join(header) + " |", "|" + "|".join("---" if index == 0 else "---:" for index in range(len(header))) + "|"]
    return "\n".join(lines + ["| " + " | ".join(str(cell) for cell in row) + " |" for row in rows])


def column(rows, getter, unit="", first_plain=True):
    """One column of cells: the first row plain, the others with their ratio to it."""
    values = [getter(row) for row in rows]
    cells = []
    for number, value in enumerate(values):
        text = count(value, unit)
        cells.append(text if number == 0 and first_plain else ratio_cell(value, values[0], text))
    return cells


def host_tables(result):
    rows = result["variants"]
    events = [event["name"] for event in rows[0]["host"]["ir"]["events"]] if rows else []
    instructions = [row["host"]["ir"] for row in rows]
    header = ["variant", "wire B", "parse", "build", "first draw", *[f"{name}: patch+settle" for name in events], "steady frame"]
    columns = [[row["label"] for row in rows], column(rows, lambda row: row["wire_bytes"]),
               column(instructions, lambda row: row["parse"], "M"), column(instructions, lambda row: row["build"], "M"),
               column(instructions, lambda row: row["draw"], "M")]
    for number in range(len(events)):
        columns.append(column(instructions, lambda row, event=number: row["events"][event]["total"], "M"))
    columns.append(column(instructions, lambda row: row["steady_frame"], "M"))
    out = [f"### host x86-64 callgrind Ir (millions) [meas, host] - {result['board']['name']}, "
           f"{result['frames']} steady frames, 33 ms\n", table(header, list(zip(*columns)))]

    memory = [row["host"]["memory"] for row in rows]
    header = ["variant", "pool B", "heap B", "heap peak B", "nodes", "widgets"]
    columns = [[row["label"] for row in rows], column(memory, lambda row: row.get("pool")), column(memory, lambda row: row.get("heap")),
               column(memory, lambda row: row.get("heap_peak")), column(memory, lambda row: row.get("nodes")),
               column(memory, lambda row: row.get("widgets"))]
    out += ["\n### host wasm32 LVGL pool and LumiLang heap, bytes of the document alone [meas, wasm32 = target pointer sizes; not board RAM]\n",
            table(header, list(zip(*columns)))]

    frames = [row["host"]["frames"] for row in rows]
    header = ["variant", *[f"{name}: refreshes, invalidated / net changed px" for name in events]]
    columns = [[row["label"] for row in rows]]
    for number in range(len(events)):
        cells = []
        for row in frames:
            event = row["events"][number]
            waste = event["invalidated_px"] / max(1, event["net_changed_px"])
            cells.append(f"{event['refreshes']}, {event['invalidated_px']:,} / {event['net_changed_px']:,} ({waste:.1f}x)")
        columns.append(cells)
    out += ["\n### host frames: invalidated against changed pixels [meas, host x86 frames]\n", table(header, list(zip(*columns)))]

    out += ["\n### host pixels against the first variant [meas, host frames], 2 % box rule\n", pixel_table(result)]
    return "\n".join(out)


def pixel_table(result):
    steps = ["open", *[event["name"] for event in result["variants"][0]["host"]["frames"]["events"]]]
    rows = []
    for variant in result["variants"][1:]:
        cells = [variant["label"]]
        for diff in variant["host"]["pixels"]:
            if diff["verdict"] == "identical":
                cells.append("identical")
            else:
                x1, y1, x2, y2 = diff["box"]
                cells.append(f"{diff['changed_px']:,} px in {x2 - x1 + 1}x{y2 - y1 + 1} at ({x1},{y1}): {100 * diff['share']:.2f} % of box, "
                             f"{diff['verdict']} (largest step {diff['largest_step']})")
        rows.append(cells)
    return table(["vs " + result["variants"][0]["label"], *steps], rows) if rows else "(one variant: nothing to diff)"


def qemu_tables(result, tier):
    data = result["tiers"][tier]
    rows = result["variants"]
    steps = [event["event"] for event in data["variants"][0]["events"]]
    opens = [entry["open"] for entry in data["variants"]]
    steadys = [entry["steady"] for entry in data["variants"]]
    unit = tier
    header = ["variant", "wire B", f"build [{unit}]", f"first draw [{unit}]", f"idle frame [{unit}]", f"box redraw [{unit}]"]
    labels = [row["label"] + (" (refused)" if entry["open"].get("err") else "") for row, entry in zip(rows, data["variants"])]
    columns = [labels, column(rows, lambda row: row["wire_bytes"]), column(opens, lambda row: row["build"], "M"),
               column(opens, lambda row: row["first"], "M"), column(steadys, lambda row: row["idle"], "M"),
               column(steadys, lambda row: row["redraw"], "M")]
    for number, name in enumerate(steps):
        header.append(f"{name} [{unit}]")
        columns.append(column(data["variants"], lambda row, event=number: row["events"][event]["instr"], "M"))
    out = [f"### {tier} QEMU retired instructions (millions) [meas, QEMU {TARGETS[tier]['chip']} -icount shift=3,sleep=off] - "
           f"{result['board']['name']}, band {data['band']['lines']} lines, image {data['image_sha']} of {result['git']['commit']}"
           f"{'+dirty' if result['git']['dirty'] else ''}\n", table(header, list(zip(*columns)))]

    header = ["variant", f"pool built B [{unit}]", f"heap built B [{unit}]", f"objects [{unit}]", f"nodes [{unit}]",
              *[f"{name}: refreshes, flushed px [{unit}] / changed px [host]" for name in steps]]
    columns = [labels, column(opens, lambda row: row["pool_built"]), column(opens, lambda row: row["heap_built"]),
               column(opens, lambda row: row["objects"]), column(opens, lambda row: row["nodes"])]
    for number in range(len(steps)):
        cells = []
        for index, entry in enumerate(data["variants"]):
            event = entry["events"][number]
            changed = rows[index].get("host", {}).get("frames", {}).get("events", [{}] * (number + 1))[number].get("net_changed_px")
            cells.append(f"{event['refreshes']}, {event['flushed_px']:,} / {count(changed)}")
        columns.append(cells)
    out += ["\n### " + f"{tier} QEMU memory and pixels [meas, QEMU]; changed px are the host tier's, QEMU keeping no frame\n",
            table(header, list(zip(*columns)))]
    return "\n".join(out)


def render_markdown(result):
    git = result["git"]
    head = [f"lumilangcompare {VERSION}: {len(result['variants'])} variants, state {json.dumps(result['state'], separators=(',', ':'))[:80]}, "
            f"events {', '.join(event for event in result['events'])}; tree {git['commit']}{'+dirty' if git['dirty'] else ''}\n"]
    parts = []
    if "host" in result["tiers"]:
        parts.append(host_tables(result))
    for tier in QEMU_TIERS:
        if tier in result["tiers"]:
            parts.append(qemu_tables(result, tier))
    return "\n".join(head + parts) + "\n"


# --------------------------------------------------------------------------------------------- the run
def measure_host(result, variants, board, steps, state, tiers, frames, box, work):
    """Fills each row's host tier: Ir, wasm32 memory, frames and the pixel diff against the first variant."""
    for variant, row in zip(variants, result["variants"]):   # the c3 table's changed px and the pixel diff come from here
        row["host"] = {"ir": host_instructions(variant, board, steps, state, frames) if "host" in tiers else {},
                       "memory": host_memory(variant, board, state), "frames": host_frames(variant, board, steps, state, work)}
    panels = [row["host"]["frames"].pop("panels") for row in result["variants"]]
    for row, own in zip(result["variants"], panels):
        for number, event in enumerate(row["host"]["frames"]["events"]):   # what the event left on screen against what was there
            event["net_changed_px"] = diff_panels(own[number], own[number + 1], board["width"], board["height"])["changed_px"]
        row["host"]["pixels"] = []
        if own is panels[0]:
            continue
        for reference, other in zip(panels[0], own):
            diff = diff_panels(reference, other, board["width"], board["height"])
            diff["verdict"], diff["share"] = box_verdict(diff, box)
            row["host"]["pixels"].append(diff)
    if "host" in tiers:
        result["tiers"]["host"] = {"ir": True}


def measure(arguments, work):
    board = parse_board(arguments.board, arguments.band_lines)
    variants = load_variants(arguments.variants, work)
    if len(variants) < 2 and arguments.command == "run":
        fail("compare at least two variants")
    state = parse_state(arguments.state) if arguments.state else {}
    steps = event_states(state, [parse_event(text, number) for number, text in enumerate(arguments.event or [])])
    tiers = [tier for tier in arguments.tiers.split(",") if tier]
    unknown = set(tiers) - {"host", *QEMU_TIERS}
    if unknown or not tiers:
        fail(f"--tiers: host or c3 (not {', '.join(sorted(unknown)) or 'nothing'})")
    box = parse_box(arguments.box)
    result = {"tool_version": VERSION, "git": git_state(), "board": board, "state": state, "events": [step["name"] for step in steps],
              "frames": arguments.frames, "box": box, "tiers": {}, "variants": [dict(label=variant["label"], wire_bytes=variant["wire_bytes"]) for variant in variants]}
    host_ready()
    measure_host(result, variants, board, steps, state, tiers, arguments.frames, box, work)
    for tier in tiers:
        if tier in QEMU_TIERS:
            result["tiers"][tier] = qemu_tier(tier, board, variants, steps, box, arguments.timeout, not arguments.cold)
    return result


def command_run(arguments):
    with tempfile.TemporaryDirectory(prefix="lumilangcompare-") as temporary:
        result = measure(arguments, Path(temporary))
    text = render_markdown(result)
    if arguments.json:
        Path(arguments.json).write_text(json.dumps(result, indent=1))
    if arguments.md:
        Path(arguments.md).write_text(text)
    print(text)
    stale = [(row["label"], event["name"]) for row in result["variants"] if "host" in row for event in row["host"]["frames"]["events"]
             if event["stale_px"]]
    for label, name in stale:
        print(f"lumilangcompare: {label}: {name} left pixels no invalidation reached", file=sys.stderr)
    return 1 if stale else 0


def command_image(arguments):
    image, elf = build_image("c3")
    print(f"lumilangcompare: {image} (elf {elf})")
    return 0


# ------------------------------------------------------------------------------------------- selftest
SELFTEST_STATE = {"pct": 20}


def selftest_document(colour, spare=0, spaced=False):
    """A 40x40 box of `colour`, a bar bound to `pct`, `spare` empty boxes more; `spaced` only changes whitespace."""
    children = [{"type": "box", "id": "swatch", "width": 40, "height": 40, "style": {"background_color": colour}},
                {"type": "bar", "id": "bar", "width": "fill", "height": 12, "value": {"$": "pct", "min": 0, "max": 100}}]
    children += [{"type": "box", "id": f"spare{number}", "width": 1, "height": 1} for number in range(spare)]
    document = {"lumilang": 1, "id": "lumilangcompare_selftest", "root": {"type": "col", "width": "fill", "height": "fill", "padding": 8,
                                                                  "gap": 8, "children": children}}
    return json.dumps(document, indent=2 if spaced else None)


def command_selftest(arguments):
    """Two tiny documents with a known difference: one swatch colour (exactly 40x40 px), ten spare nodes, extra whitespace."""
    with tempfile.TemporaryDirectory(prefix="lumilangcompare-selftest-") as temporary:
        work = Path(temporary)
        files = []
        for name, text in (("red", selftest_document("#c0392b")), ("red-spaced", selftest_document("#c0392b", spaced=True)),
                           ("blue-plus-ten", selftest_document("#2980b9", spare=10))):
            (work / f"{name}.lumi.json").write_text(text)
            files.append(str(work / f"{name}.lumi.json"))
        args = argparse.Namespace(command="selftest", variants=files, state=json.dumps(SELFTEST_STATE), event=["fill:pct=80"], board="320x240",
                                  band_lines=None, tiers=arguments.tiers, frames=10, box=None, cold=False, timeout=arguments.timeout, json=None, md=None)
        result = measure(args, work)
    red, spaced, blue = result["variants"]
    checks = [
        ("whitespace is not wire: the spaced twin has the same minified bytes", red["wire_bytes"] == spaced["wire_bytes"]),
        ("ten spare nodes are ten nodes", blue["host"]["memory"]["nodes"] - red["host"]["memory"]["nodes"] == 10),
        ("the same document with other whitespace draws identical pixels", all(diff["verdict"] == "identical" for diff in spaced["host"]["pixels"])),
        ("one swatch colour is exactly 40x40 differing pixels, a visible change",
         blue["host"]["pixels"][0]["changed_px"] == 1600 and blue["host"]["pixels"][0]["verdict"] == "visible"),
        ("the event moves a bar: refreshes and changed pixels", all(row["host"]["frames"]["events"][0]["refreshes"] >= 1 and
                                                                     row["host"]["frames"]["events"][0]["net_changed_px"] > 0 for row in result["variants"])),
        ("the identical twin costs the same instructions to the unit",
         "ir" not in red["host"] or not red["host"]["ir"] or red["host"]["ir"]["draw"] == spaced["host"]["ir"]["draw"]),
    ]
    if "host" in arguments.tiers.split(","):
        checks.append(("ten spare nodes cost more build instructions", blue["host"]["ir"]["build"] > red["host"]["ir"]["build"]))
    failed = [name for name, ok in checks if not ok]
    for name, ok in checks:
        print(f"{'ok  ' if ok else 'FAIL'} {name}")
    print(render_markdown(result) if arguments.show else "")
    return 1 if failed else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    run = sub.add_parser("run")
    run.add_argument("variants", nargs="+")
    run.add_argument("--state")
    run.add_argument("--event", action="append")
    run.add_argument("--board", default="480x320")
    run.add_argument("--band-lines", type=int)
    run.add_argument("--tiers", default="host")
    run.add_argument("--frames", type=int, default=60, help="steady frames the host tier counts")
    run.add_argument("--box")
    run.add_argument("--cold", action="store_true", help="QEMU: no warm-up load of each variant before its count")
    run.add_argument("--timeout", type=int, default=3600, help="seconds the QEMU bench may take")
    run.add_argument("--json")
    run.add_argument("--md")
    sub.add_parser("image")
    selftest = sub.add_parser("selftest")
    selftest.add_argument("--tiers", default="host")
    selftest.add_argument("--timeout", type=int, default=1800)
    selftest.add_argument("--show", action="store_true")
    arguments = parser.parse_args(argv)
    return {"run": command_run, "image": command_image, "selftest": command_selftest}[arguments.command](arguments)


if __name__ == "__main__":
    sys.exit(main())
