#!/usr/bin/env python3
"""benchset - a small chosen benchmark set of LumiLang documents that sees what a change can move, in more phases than a
static frame, and the corpus data it is chosen and validated from.

    benchset.py bench --tier quick|benchmark [--tree DIR] [--base FILE] [--out FILE] [--jobs 4]
    benchset.py profile --out FILE [--tree DIR] [--items FILE] [--figures]    every corpus document's phases and functions
    benchset.py select PROFILE [--variants FILE] [--also DOCUMENT=REASON]      the tiers, by a greedy weighted cover
    benchset.py variants PROFILE --out FILE                                    which documents differ most under density 2 and e-paper
    benchset.py replay REF... --tree WORKTREE --items FILE --out DIRECTORY     the corpus at each ref of a list
    benchset.py validate PROFILE --pairs FILE --out FILE [--grow N]            replayed changes against the band and each tier
    benchset.py affected BASE..HEAD [--profile FILE] [--limit 10]             the documents whose profiled functions the diff touches

The sets are benchmarks/bench-set/quick.txt and benchmark.txt: one document path a line, `EMPTY` the empty document.
`bench` measures each document in the render harness' own `--phases` stages by callgrind Ir [host, 480x480]: build,
first draw, the 30 frames after it (intro), a patch, the 30 frames after the patch (settle) and one idle frame (steady,
which draws no pixel unless the document animates). On the documents that drag, scroll or animate it adds the motion
steps: a drag frame (`--drag-xy`), a scroll step (`--sweep`), an animation frame and an ease frame (an intro or settle
frame that drew). An Ir count divided by 2,500,000 is a proto frame. With `--base FILE` (a file `bench --out` wrote at
the base) it prints the band's report form: every row slower than base, in Ir and in its share of the row. MEASURING.md
says how the sets are chosen and what a replay shows. `bench` and `profile` look every row up in tools/benchcache.py's store
first (`--no-cache`: measure every row fresh); a `profile` of the whole corpus needs `--ready` and runs once per build;
`profile --only` and `affected --limit` take at most 10 documents unless `--deep REASON` (tools/measurecheck.py).
@req MEA-13 @req MEA-21
"""
import argparse
import collections
import gzip
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import benchnode  # noqa: E402
import lvbase  # noqa: E402  the band's own builds, documents, patches and report lines
import benchcache  # noqa: E402
import measurecheck  # noqa: E402  the forced-measurement ledger's row caps (MEA-23)

SET_DIRECTORY = ROOT / "benchmarks" / "bench-set"
TIERS = ("quick", "benchmark")
PHASES = ("build", "draw", "intro", "patch", "settle", "steady")
FRAME_INSTRUCTIONS = 2_500_000
LOAD_LIMIT = 12
PHASE_WORD = re.compile(r"^ph_([a-z]+)")
DUMPS = [f"--dump-before=ph_{phase}*" for phase in PHASES]


RUNNING = [0]   # callgrind runs of this process now: its own share of the node's load
CACHE = benchcache.Cache("benchset", enabled=False, quiet=True)
SCRIPTS = (Path(__file__).resolve(), Path(lvbase.__file__).resolve())


def tool_inputs(**inputs):
    return dict(inputs, scripts=benchcache.tool_digest(*SCRIPTS))


def wait_for_load(limit=LOAD_LIMIT):
    """Heavy runs wait while the node's one-minute load, less this process' own runs, is above LIMIT."""
    while os.getloadavg()[0] - RUNNING[0] > limit:
        time.sleep(5)


# ---------------------------------------------------------------- callgrind parts

def read_costs(path):
    """({function: self Ir}, {callee: Ir of every call to it}) of one callgrind part file."""
    names, own, called = {}, collections.Counter(), collections.Counter()
    current, in_call = None, None

    def name_of(text):
        ident, _, label = text.strip().partition(" ")
        if label:
            names[ident] = label
        return names.get(ident, ident)
    with open(path, errors="replace") as part:
        for line in part:
            lead = line[:1]
            if lead.isdigit() or lead in "+-*":
                cost = int(line.split()[1])
                if in_call:
                    called[in_call] += cost
                    in_call = None
                else:
                    own[current] += cost
            elif line.startswith("fn="):
                current = name_of(line[3:])
            elif line.startswith("cfn="):
                in_call = name_of(line[4:])
    return own, called


def part_files(output):
    """The dump parts of one callgrind run in order, then the termination dump."""
    parts = sorted(output.parent.glob(output.name + ".*"), key=lambda path: int(path.suffix[1:]))
    return parts + [output]


def trigger_of(path):
    with open(path, errors="replace") as part:
        for line in part:
            if line.startswith("desc: Trigger:"):
                found = re.search(r"=ph_([a-z]+)", line)
                return found.group(1) if found else None
    return None


def phase_costs(output):
    """Per phase of a `--dump-before=ph_*` run: the inclusive Ir of its ph_ function and its functions' self Ir.
    A part holds what ran since the dump before it, so it belongs to the phase whose function the dump before it entered."""
    totals, functions, earlier = collections.Counter(), {}, None
    for path in part_files(output):
        trigger = trigger_of(path)
        own, called = read_costs(path)
        for callee, cost in called.items():
            found = PHASE_WORD.match(callee)
            if found and found.group(1) in PHASES:
                totals[found.group(1)] += cost
        if earlier in PHASES:
            functions.setdefault(earlier, collections.Counter()).update(own)
        earlier = trigger or earlier
    return dict(totals), {phase: dict(bucket) for phase, bucket in functions.items()}


def item_command(tree, binaries, item):
    """The render command of ITEM (its binary, size, run mode, state and patch) up to its document."""
    binary = Path(item.get("binary") or binaries["native"])
    command = [str(binary.relative_to(tree)), "--size", "480x480", *lvbase.COMMON, *item.get("args", [])]
    if item.get("state") is not None:
        command += ["--state", item["state"]]
    if item.get("again"):
        command += ["--again-state", item["again"]]
    return command


def render_report(reported):
    """What a row keeps of the render's own @@PHASES line: the nodes, the frames' counts and the heap peak [host]; the frames'
    wall times (`*_ns`) stay out, as a row holds only what a second run gives again."""
    def counts(value):
        return {name: figure for name, figure in value.items() if not name.endswith("_ns")} if isinstance(value, dict) else value
    report = {key: counts(reported.get(key)) for key in ("nodes", "records", "draw_px", "intro", "settle", "steady")}
    report["heap_peak"] = max((value.get("heap_peak", 0) for value in reported.values() if isinstance(value, dict)), default=0)
    return report


def profile_row(tree, binaries, item, scratch, functions=True):
    """One callgrind run of the phases of ITEM: totals, function profile and the render's own line."""
    binary = Path(item.get("binary") or binaries["native"])
    command = [*item_command(tree, binaries, item), "--doc", str(item["document"]), "--phases", "1"]
    def inputs():
        return tool_inputs(binary=benchcache.file_digest(binary), command=command, dumps=DUMPS, functions=functions,
                           environment=lvbase.MEASURED, platform=benchcache.platform_digest({"binary": binary}, "binary"),
                           valgrind=lvbase.valgrind_version(), tier="host callgrind")
    return CACHE.measured("phases-row", f"{item['document']}{' ' + ' '.join(item.get('args', [])) if item.get('args') else ''} phases",
                          inputs, lambda _: phases_run(tree, command, item, scratch, functions), tree=tree, declared=[binary],
                          traced=lambda traced: lvbase.run(command, tree, timeout=300, environment=dict(lvbase.MEASURED, **traced)))


def phases_run(tree, command, item, scratch, functions):
    with tempfile.TemporaryDirectory(dir=scratch) as directory:   # one directory a run: no stale part of an earlier one is summed
        output = Path(directory) / "callgrind.out"
        try:
            ran = lvbase.run(["valgrind", "--tool=callgrind", f"--callgrind-out-file={output}", *DUMPS, *command], tree, timeout=1800,
                             environment=lvbase.MEASURED)
        except subprocess.TimeoutExpired:
            return {"status": "timeout"}
        reported = lvbase.phases_line(ran.stdout + ran.stderr)
        totals, by_phase = phase_costs(output)
    row = {phase: totals.get(phase) for phase in PHASES}
    row["status"] = "ok" if reported and reported.get("ok") and row["build"] and row["draw"] else lvbase.outcome(ran, reported)
    row["theme"] = lvbase.theme_place(reported or {})
    if row["status"] == "ok":
        row["report"] = render_report(reported)
        if functions:
            row["functions"] = by_phase
    return row


# ---------------------------------------------------------------- the corpus items

def corpus_items(tree, only=(), patches=None):
    """Per corpus document: the lowered document, its state and the patch that draws pixels (stored, else picked)."""
    binaries = {"native": tree / "tools/wasmsim/build/native/render"}
    names = ["EMPTY"] + load_documents(tree)
    names = [name for name in names if lvbase.selected(name, only)]
    patches = patches or {}
    items = {}
    for name in names:
        state = lvbase.state_text(tree, name)
        state = json.dumps(json.loads(state)) if state else None
        patch = patches[name] if name in patches else pick_patch(tree, binaries, name)
        items[name] = {"document": str(lvbase.corpus_document(tree, name)), "state": state, "again": patch[1] if patch else None,
                       "patch": patch}
    return items


def pick_patch(tree, binaries, name):
    """The band's patch (a scalar state key whose change draws pixels), else a key the document reads that a patch of 1 or
    40 makes draw: a document without a state file gets a patch too."""
    def inputs():
        return tool_inputs(binary=benchcache.file_digest(binaries["native"]), document=str(lvbase.corpus_document(tree, name)),
                           state=lvbase.state_text(tree, name), environment=benchcache.environment_digest(lvbase.ENVIRONMENT),
                           platform=benchcache.platform_digest(binaries, "native"))
    figures = CACHE.measured("patch-pick", f"{name} patch", inputs, lambda traced: {"status": "ok", "patch": any_drawing_patch(tree, binaries, name, traced)},
                             tree=tree, declared=[binaries["native"]], keep=lambda figures: figures["patch"] is not None)
    return figures["patch"]


def any_drawing_patch(tree, binaries, name, traced):
    found = lvbase.pick_patch(tree, binaries, name)
    if found or name == "EMPTY":
        return found
    state = lvbase.state_text(tree, name)
    base = json.loads(state) if state else {}
    if not isinstance(base, dict):
        return None
    text = (tree / lvbase.corpus_document(tree, name)).read_text()
    keys = list(dict.fromkeys(key for key in re.findall(r'"\$"\s*:\s*"([^"]+)"', text) if not key.startswith("g.")))[:5]
    for key in keys:
        for value in (1, 40):
            after = json.dumps(dict(base, **{key: value}))
            ran = lvbase.run([str(binaries["native"].relative_to(tree)), "--size", "480x480", *lvbase.COMMON, "--state", json.dumps(base),
                              "--again-state", after, "--doc", str(lvbase.corpus_document(tree, name)), "--phases", "1"], tree, timeout=300,
                             environment=dict(lvbase.ENVIRONMENT, **traced))
            reported = lvbase.phases_line(ran.stdout + ran.stderr)
            if reported and reported.get("settle", {}).get("px", 0) > 0:
                return [key, after]
    return None


def load_documents(tree):
    return list(lvbase.load_module(tree, "corpus_parity").documents(tree, None))


def measure(tree, items, jobs, scratch, functions=False):
    def one(name):
        wait_for_load()
        RUNNING[0] += 1
        try:
            return profile_row(tree, {"native": tree / "tools/wasmsim/build/native/render"}, items[name], scratch, functions)
        finally:
            RUNNING[0] -= 1
    return dict(zip(items, lvbase.parallel(one, list(items), jobs)))


def write_compressed(path, data):
    with gzip.open(path, "wt") as out:
        json.dump(data, out, separators=(",", ":"))


def read_compressed(path):
    with gzip.open(path, "rt") as handle:
        return json.load(handle)


def sweep_marker(tree, options):
    """The marker of a whole-corpus profile of this build (the tracked tree and its native renderer), or None for a part of the
    corpus; exits when --ready is missing or the build was swept already."""
    if options.only:
        measurecheck.guard("host-affected", len(lvbase.parse_only(options.only)), deep=options.deep)
        return None
    if not options.ready:
        sys.exit("benchset profile: a profile of the whole corpus runs once per pull request head, before ready: pass --ready, "
                 "or --only DOCUMENTS (`benchset.py affected` names them)")
    store = benchcache.store_root()
    if store is None:
        sys.exit(f"benchset profile: no store ({benchcache.DEFAULT_STORE} or BENCH_CACHE_DIR) to record the sweep in")
    native = tree / "tools/wasmsim/build/native/render"
    tracked, _ = benchcache.tracked_tree(tree)
    key = benchcache.digest_text({"tracked": tracked, "native": benchcache.file_digest(native), "figures": options.figures})
    marker = store / "sweeps" / f"{key}.json"
    done = benchcache.read_json(marker)
    if done:
        sys.exit(f"benchset profile: this build's whole corpus was profiled {done['made']} in {done['lab']} (into {done['out']}): "
                 "a second sweep is refused")
    return marker


def command_profile(options):
    tree = Path(options.tree).resolve()
    scratch = tree / ".tmp" / "benchset"
    scratch.mkdir(parents=True, exist_ok=True)
    marker = sweep_marker(tree, options)
    started = time.time()
    items = json.loads(Path(options.items).read_text()) if options.items else corpus_items(tree, lvbase.parse_only(options.only))
    items = {name: item for name, item in items.items() if lvbase.selected(name, lvbase.parse_only(options.only))}
    rows = measure(tree, items, options.jobs, scratch, functions=not options.figures)
    data = {"sha": lvbase.git(tree, "rev-parse", "HEAD"), "made": lvbase.utc_now(), "size": "480x480", "items": items, "rows": rows,
            "minutes": round((time.time() - started) / 60, 1)}
    write_compressed(options.out, data)
    failed = [name for name, row in rows.items() if row["status"] not in ("ok", "refused")]
    print(f"benchset: {len(rows)} documents in {data['minutes']} min, {len(failed)} failed {failed[:10]}")
    if marker and not failed:
        benchcache.write_once(marker, {"made": data["made"], "lab": benchcache.lab_name(), "out": str(Path(options.out).resolve())})
        stored = coverage_path(benchcache.tracked_tree(tree)[0])
        if stored and not options.figures:
            benchcache.write_over(stored, coverage_of(data))
    return 1 if failed else 0


# ---------------------------------------------------------------- features a document uses

FEATURES = {
    # name: (kinds, keys, key=value pairs); a document has the feature when any one is present
    "gradient-linear": ((), ("gradient-to", "gradient-direction", "gradient-via"), ()),
    "gradient-radial": ((), (), (("gradient-shape", "radial"),)),
    "gradient-conic": ((), (), (("gradient-shape", "conic"),)),
    "fill-pattern": ((), ("fill-pattern", "fill-pitch", "fill-count"), ()),
    "fill-grain-dither": ((), ("fill-grain", "fill-dither", "fill-jitter"), ()),
    "fill-glow-blur": ((), ("fill-glow", "fill-blur", "fill-glow-at"), ()),
    "shadow": ((), ("shadow", "shadow-blur", "shadow-x", "shadow-y", "shadow-spread"), ()),
    "arc": (("arc",), ("arc-color", "arc-width", "arc-knob", "arc-mode"), ()),
    "bar": (("bar",), (), ()),
    "slider": (("slider",), (), ()),
    "toggle": (("toggle",), (), ()),
    "input": (("input",), (), ()),
    "glow-node": (("glow",), (), ()),
    "camera": ((), ("camera",), ()),
    "on-face": ((), ("on-face",), ()),
    "tint": ((), ("tint",), ()),
    "image": (("image",), ("src", "tint", "fit"), ()),
    "text": (("label", "input"), ("text", "max-lines", "text-overflow", "text-align"), ()),
    "font-numeral-display": ((), (), (("font", "numeral"), ("font", "display"))),
    "font-title-body": ((), (), (("font", "title"), ("font", "body"), ("font", "caption"), ("font", "icon"))),
    "scene-3d": (("cuboid", "prism", "extrusion", "face"), ("pitch", "light"), ()),
    "shapes-group": (("shapes",), (), ()),
    "polygon": (("polygon",), ("fill-rule",), ()),
    "line": (("line",), (), ()),
    "polyline": (("polyline",), (), ()),
    "path": (("path",), (), ()),
    "repeat-each": (("repeat",), ("repeat", "each", "count"), ()),
    "components": ((), ("components", "params", "param"), ()),
    "scale-ticks": (("scale",), ("scale-color", "scale-width", "scale-ticks", "scale-labels", "scale-major-every", "ticks"), ()),
    "clip-mask": ((), ("clip", "ramps", "levels"), ()),
    "see-through": ((), ("background-opacity", "fill-alpha", "opacity", "layers"), ()),
    "rotate": ((), ("rotate", "angle", "needle"), ()),
    "scroll": ((), ("scroll", "scroll-snap", "overscan"), ()),
    "drag": ((), ("drag", "drag-end", "slop", "travel"), ()),
    "transition-ease": ((), ("transition-property", "transition-duration", "ease", "duration", "motion", "timing-function"), ()),
    "state-looks": ((), ("while", "when", "state", "alternate", "checked"), ()),
    "cache": ((), ("cache",), ()),
    "border-radius": ((), ("border-radius", "border-width", "radius"), ()),
    "layout-grid-grow": ((), ("columns", "grow", "span", "wrap", "gap"), ()),
    "bind-expr": ((), ("expr", "binding", "bind", "$"), ()),
    "flow-route": ((), ("route", "route-gap", "poc-trend"), ()),
}
VARIANT_FLOOR = 0.05
RUN_VARIANTS = {"density2": ["--density", "2"], "epaper": ["--color", "epd"], "round": ["--shape", "round"]}


def document_tokens(text):
    """The kinds, keys and key=value pairs a lowered document uses."""
    tokens = set()

    def walk(node):
        if isinstance(node, dict):
            for key, value in node.items():
                tokens.add(("key", key))
                if key == "type" and isinstance(value, str):
                    tokens.add(("kind", value))
                if isinstance(value, str):
                    tokens.add(("pair", key, value))
                walk(value)
        elif isinstance(node, list):
            for value in node:
                walk(value)
    walk(json.loads(text))
    return tokens


def features_of(tokens):
    found = []
    for name, (kinds, keys, pairs) in FEATURES.items():
        if any(("kind", kind) in tokens for kind in kinds) or any(("key", key) in tokens for key in keys) \
                or any(("pair", *pair) in tokens for pair in pairs):
            found.append(name)
    return found


def build_native(tree):
    """Only the native renderer of TREE (the band's own compiler map), incrementally: a replay's builds are many."""
    environment = lvbase.host_compiler(tree)
    native, built_by, compiler = lvbase.native_for_compiler(tree, environment)
    script = "import sys; sys.path.insert(0, 'tools/wasmsim'); import metercal; metercal.build_native()"
    built = lvbase.run([sys.executable, "-c", script], tree, environment=environment)
    if built.returncode or not native.is_file():
        raise lvbase.Refused(f"native build failed: {built.stdout[-300:]}{built.stderr[-300:]}")
    built_by.write_text(compiler)


def command_replay(options):
    """Corpus-wide phase Ir at each of REFS in TREE (checked out in turn, built incrementally), one file a ref in OUT."""
    tree = Path(options.tree).resolve()
    out = Path(options.out)
    out.mkdir(parents=True, exist_ok=True)
    items = json.loads(Path(options.items).read_text())
    scratch = tree / ".tmp" / "benchset"
    scratch.mkdir(parents=True, exist_ok=True)
    for reference in options.refs:
        sha = lvbase.git(tree, "rev-parse", reference)
        target = out / f"{sha[:12]}.json.gz"
        if target.exists():
            continue
        started = time.time()
        wait_for_load()
        subprocess.run(["git", "-C", str(tree), "checkout", "--detach", "-f", sha], check=True, capture_output=True)
        subprocess.run(["git", "-C", str(tree), "submodule", "update", "--init", "lumilang-tools"], check=False, capture_output=True)
        build_native(tree)
        built = time.time()
        rows = measure(tree, items, options.jobs, scratch, functions=True)
        write_compressed(target, {"sha": sha, "made": lvbase.utc_now(), "size": "480x480", "rows": rows,
                          "minutes": {"build": round((built - started) / 60, 1), "corpus": round((time.time() - built) / 60, 1)}})
        print(f"replay {sha[:12]}: {len(rows)} rows, build {(built - started) / 60:.1f} min, corpus {(time.time() - built) / 60:.1f} min", flush=True)
    return 0




# ---------------------------------------------------------------- motion: drag, scroll, ease

DRAG_FRAMES = 12
SWEEP_STEP = 24


def tree_rows(tree, item):
    """The laid-out tree of a document at 480x480 (`@@W` rows), as the engine dumps it."""
    command = [str(tree / "tools/wasmsim/build/native/render"), "--size", "480x480", "--dpi", "150", "--partial", "--band-lines", "51",
               "--doc", str(item["document"])]
    if item.get("state") is not None:
        command += ["--state", item["state"]]
    ran = lvbase.run(command, tree, timeout=300)
    return [json.loads(line[4:]) for line in ran.stdout.splitlines() if line.startswith("@@W ")]


def drag_axes(text):
    """{node id: the axes its `drag` moves: x, y or angle}, from the document."""
    axes = {}

    def walk(node):
        if isinstance(node, dict):
            if isinstance(node.get("drag"), dict) and isinstance(node.get("id"), str):
                axes[node["id"]] = [axis for axis in ("x", "y", "angle") if axis in node["drag"]]
            for value in node.values():
                walk(value)
        elif isinstance(node, list):
            for value in node:
                walk(value)
    walk(json.loads(text))
    return axes


def stroke_of(row, axes):
    """A drag across a node's box along the axis its drag moves, 12 frames, from a tenth in to nine tenths."""
    x, y, width, height = row["x"], row["y"], row["w"], row["h"]
    axis = (axes.get(row["name"]) or ["y" if height > width else "x"])[0]
    if axis == "y":
        return f"{x + width // 2},{y + height // 10},{x + width // 2},{y + height * 9 // 10},{DRAG_FRAMES}"
    if axis == "x":
        return f"{x + width // 10},{y + height // 2},{x + width * 9 // 10},{y + height // 2},{DRAG_FRAMES}"
    return f"{x + width * 9 // 10},{y + height // 3},{x + width * 9 // 10},{y + height * 2 // 3},{DRAG_FRAMES}"   # a dial: down its edge


def moves_pixels(tree, binary, item, kind, gesture):
    """Whether a gesture draws anything: a document with no state shows an empty scroller, a drag of a hidden node moves nothing."""
    command = motion_command(binary, tree, item, kind, gesture)
    ran = lvbase.run(command + (["--redraw"] if kind == "drag" else []), tree, timeout=300)
    found = re.search(r'^@@(?:REDRAW|SWEEP) (\{.*\})$', ran.stdout, re.M)
    figures = json.loads(found.group(1)) if found else {}
    return not ran.returncode and figures.get("px", 0) > 0 and (kind == "drag" or figures.get("steps", 0) > 0)


def discover_motion(tree, item, binary=None):
    """{drag: a `--drag-xy` stroke, sweep: a `--sweep` for the first scroller} of the document, as many as it has; with BINARY
    (the tier-2 render) only those that draw pixels."""
    rows = tree_rows(tree, item)
    found = {}
    axes = drag_axes((tree / item["document"]).read_text() if not Path(item["document"]).is_absolute() else Path(item["document"]).read_text())
    for row in rows:
        if row.get("drag") and row["name"] and row["w"] > 0 and row["h"] > 0 and "drag" not in found:
            found["drag"] = stroke_of(row, axes)
        if row.get("scroll") and row["name"] and "sweep" not in found:
            found["sweep"] = f"{row['name']}=0:-1:{SWEEP_STEP}"
    if binary:
        found = {kind: gesture for kind, gesture in found.items() if moves_pixels(tree, binary, item, kind, gesture)}
    return found


# ---------------------------------------------------------------- selection: greedy weighted cover

COVER_PHASES = ("build", "draw", "intro", "patch", "settle")
SHIPPED = ("panel/main/screens/", "lumilang/home.lumi.json")
# tier: share of a phase's corpus Ir that makes a function count, most documents it may need, documents the heaviest
# per phase contribute, feature copies wanted
TIER_RULES = {"quick": {"share": 0.02, "copies": 2, "heaviest": 1, "features": 1, "dominant": 0.0},
              "benchmark": {"share": 0.005, "copies": 4, "heaviest": 2, "features": 1, "dominant": 0.0}}
TOUCH_SHARE = 0.005
TOUCH_FLOOR = 2_000
GENERATED = ("panel/test/fuzz",)   # seeds of a fuzzer: never chosen, a document a person wrote stands for the path


def phase_total(row, phase):
    return row.get(phase) or 0


def touch_strength(row, phase, function):
    """How much of a document's phase Ir a function holds, as 0 (none or below the touch floor) to 1 (a tenth or more)."""
    own = row.get("functions", {}).get(phase, {}).get(function, 0)
    total = phase_total(row, phase)
    if own < TOUCH_FLOOR or not total or own < TOUCH_SHARE * total:
        return 0.0
    return min(1.0, own / total / 0.1)


def corpus_shares(rows):
    """{(phase, function): share of the phase's Ir summed over the documents}."""
    shares = {}
    for phase in COVER_PHASES:
        total = sum(phase_total(row, phase) for row in rows.values())
        sums = collections.Counter()
        for row in rows.values():
            sums.update(row.get("functions", {}).get(phase, {}))
        for function, own in sums.items():
            shares[(phase, function)] = own / total if total else 0.0
    return shares


def elements_for(rows, features, rule):
    """The units a tier must cover: (kind, key, copies wanted, weight)."""
    elements = []
    for (phase, function), share in corpus_shares(rows).items():
        if share >= rule["share"]:
            copies = min(rule["copies"], 1 + int(share / rule["share"] / 2))
            elements.append(("function", (phase, function), copies, share))
    for feature in FEATURES:
        if any(feature in found for found in features.values()):
            elements.append(("feature", feature, rule["features"], 0.05))
    return elements


def strength(row, found, element):
    kind, key = element[0], element[1]
    if kind == "feature":
        return 1.0 if key in found else 0.0
    return touch_strength(row, key[0], key[1])


def forced_documents(rows, rule):
    """[(document, why)]: EMPTY, the shipped screens and the heaviest documents of each phase."""
    forced = [(name, "always in: the empty document" if name == "EMPTY" else "always in: the panel's own screen")
              for name in rows if name == "EMPTY" or name.startswith(SHIPPED)]
    for phase in COVER_PHASES:
        ranked = sorted(rows, key=lambda name: -phase_total(rows[name], phase))
        forced += [(name, f"always in: among the {rule['heaviest']} heaviest in {phase}") for name in ranked[:rule["heaviest"]]]
    return forced


def heaviest_holder(rows, picked, elements, need):
    """(document, element index) of an unmet function element no document spends a share of its phase in: the document with
    the most self Ir in it (at least the touch floor), None for the document when a picked one already holds that much.
    None when no unmet element has a holder."""
    for index, element in enumerate(elements):
        if not need[index] or element[0] != "function":
            continue
        phase, function = element[1]
        best = max(((row["functions"].get(phase, {}).get(function, 0), name) for name, row in rows.items()), default=(0, None))
        if best[0] >= TOUCH_FLOOR:
            return (None if best[1] in picked else best[1]), index
    return None


class Cover:
    """A greedy weighted cover of the elements of a tier: what is still needed, and the documents taken so far."""

    def __init__(self, rows, features, rule):
        self.rows, self.features = rows, features
        self.elements = elements_for(rows, features, rule)
        self.need = {index: element[2] for index, element in enumerate(self.elements)}
        self.picked, self.reasons = [], {}
        self.least = self.dominance_floors(rule["dominant"])
        # a document's cost is its summed phase Ir to the power 1/4: a cheaper document wins a tie
        self.cost = {name: (sum(phase_total(row, phase) for phase in COVER_PHASES) + 1) ** 0.25 for name, row in rows.items()}

    def dominance_floors(self, dominant):
        """Per element the strength a document must have to touch it: DOMINANT where some document has that much (the function is
        measured where it is the work), else any."""
        floors = {element[1]: 0.0 for element in self.elements}
        for element in self.elements:
            if element[0] == "function" and dominant > 0:
                best = max((strength(row, {}, element) for row in self.rows.values()), default=0.0)
                floors[element[1]] = dominant if best >= dominant else 0.0
        return floors

    def touches(self, name, element):
        found = strength(self.rows[name], self.features[name], element)
        return found if found >= self.least[element[1]] else 0.0

    def take(self, name, why):
        self.picked.append(name)
        self.reasons[name] = why
        for index, element in enumerate(self.elements):
            if self.need[index] and self.touches(name, element) > 0:
                self.need[index] -= 1

    def best(self):
        """The unpicked document with the most uncovered weight per unit cost, None when none covers anything."""
        best, best_gain = None, 0.0
        for name in self.rows:
            if name in self.picked:
                continue
            gain = sum(element[3] * self.touches(name, element) for index, element in enumerate(self.elements) if self.need[index])
            if gain / self.cost[name] > best_gain:
                best, best_gain = name, gain / self.cost[name]
        return best

    def step(self):
        """Take the best document; else settle an element no document spends a share of its phase in. False when done."""
        best = self.best()
        if best is not None:
            covered = [element for index, element in enumerate(self.elements) if self.need[index] and self.touches(best, element) > 0]
            self.take(best, "covers " + ", ".join(sorted({str(entry[1] if entry[0] == "feature" else entry[1][1]) for entry in covered}, key=str)[:4]))
            return True
        held = heaviest_holder(self.rows, self.picked, self.elements, self.need)
        if held is None:
            return False
        if held[0]:
            phase, function = self.elements[held[1]][1]
            self.take(held[0], f"holds {function}, which no document spends a share of its {phase} in")
        self.need[held[1]] = 0
        return True

    def uncovered(self):
        return [self.elements[index] for index, left in self.need.items() if left]


def greedy(rows, features, rule, start=()):
    """Documents until every element has its copies or no document covers it: START ([(document, why)]) first, then the one with
    the most uncovered weight each step. Returns the documents, why each is in and the elements left."""
    cover = Cover(rows, features, rule)
    for name, why in start:
        if name in rows and name not in cover.picked:
            cover.take(name, why)
    while any(cover.need.values()) and cover.step():
        pass
    return cover.picked, cover.reasons, cover.uncovered()


# ---------------------------------------------------------------- validation: replay a change against a set

NOISE_SHARE = 0.0005   # a row is slower only past 0.05 % of itself (and NOISE_FLOOR Ir): the floor between trees is 0.001 %
NOISE_FLOOR = 500
MATERIAL = 0.005       # a slower row of at least half a percent of itself
VALIDATE_PHASES = ("build", "draw", "patch", "settle")


def similarity(profile, name, other, phase):
    """Cosine of two documents' function shares (square roots, so a long tail counts) in a phase of the profile."""
    first, second = (profile[key].get("functions", {}).get(phase, {}) for key in (name, other))
    total_first, total_second = sum(first.values()) or 1, sum(second.values()) or 1
    dot = sum((first[key] / total_first * second[key] / total_second) ** 0.5 for key in first.keys() & second.keys())
    return dot


class Similar:
    """similarity() of a profile, remembered: a replay asks for the same pair of documents in every change."""

    def __init__(self, profile):
        self.profile, self.seen = profile, {}

    def __call__(self, name, other, phase):
        key = (name, other, phase)
        if key not in self.seen:
            self.seen[key] = similarity(self.profile, name, other, phase)
        return self.seen[key]


def slower(base, head):
    change = head - base
    return change > max(NOISE_FLOOR, NOISE_SHARE * base)


def shared_documents(profile, base, head, phase):
    """The documents both sides drew in a phase that the profile knows."""
    return [name for name in base if name in head and phase in base[name] and phase in head[name] and name in profile]


def phase_result(base, head, phase, shared, measured, predicted, flags):
    """One change's figures in a phase: the corpus' summed change, the prediction PREDICTED (per document) of it, and how many of
    the slower corpus rows the prediction FLAGS (per document: predicted slower) shows."""
    rows = [name for name in shared if slower(base[name][phase], head[name][phase])]
    caught = {name for name in rows if flags[name]}
    material = [name for name in rows if head[name][phase] - base[name][phase] >= MATERIAL * base[name][phase]]
    return {"documents": len(shared), "base": sum(base[name][phase] for name in shared),
            "actual": sum(head[name][phase] - base[name][phase] for name in shared), "predicted": round(sum(predicted.values())),
            "flagged": sum(flags.values()), "set_shows_slower": sum(slower(base[name][phase], head[name][phase]) for name in measured),
            "slower": len(rows), "caught": len(caught), "material": len(material),
            "material_caught": sum(name in caught for name in material), "missed": [name for name in rows if name not in caught]}


def replay(profile, members, base, head, like=None):
    """One change against a set: per phase the corpus' summed Ir change, the set's prediction of it (every document takes
    the relative change of the set document most like it in that phase's profile, a member its own), and which slower corpus
    rows the set shows. A row counts only where both sides drew the document."""
    like = like or Similar(profile)
    result = {}
    for phase in VALIDATE_PHASES:
        shared = shared_documents(profile, base, head, phase)
        measured = [name for name in members if name in shared]
        if not shared or not measured:
            continue
        guide = {name: name if name in measured else max(measured, key=lambda other: like(name, other, phase)) for name in shared}
        predicted = {name: base[name][phase] * (head[guide[name]][phase] - base[guide[name]][phase]) / base[guide[name]][phase]
                     for name in shared}
        flags = {name: slower(base[guide[name]][phase], head[guide[name]][phase]) for name in shared}
        result[phase] = phase_result(base, head, phase, shared, measured, predicted, flags)
    return result


RATIO_FLOOR = 1_000   # a function the set runs for under this many Ir in a phase has no ratio of its own


def load_rows(path):
    """{document: row} of a profile or `replay` file (status ok), each row's phases and, where stored, its function profile."""
    data = read_compressed(path) if str(path).endswith(".gz") else json.loads(Path(path).read_text())
    rows = {}
    for name, row in data["rows"].items():
        row = row[0] if isinstance(row, list) else row
        if row.get("status") == "ok":
            rows[name] = {phase: row[phase] for phase in PHASES if row.get(phase)}
            rows[name].update(status="ok", theme=lvbase.theme_place(row))
            if row.get("functions"):
                rows[name]["functions"] = row["functions"]
    return rows


def function_ratios(members, base, head, phase):
    """(per function the relative change of its self Ir over the members that run it, and the replacement ratio: the Ir the
    members gained in functions too small at the base to have a ratio (new, renamed) per Ir they lost in functions that fell,
    or None when none fell)."""
    before, after, kept = collections.Counter(), collections.Counter(), []
    for name in members:
        if name in base and name in head and phase in base[name] and phase in head[name] \
                and base[name].get("functions") and head[name].get("functions"):
            before.update(base[name]["functions"].get(phase, {}))
            after.update(head[name]["functions"].get(phase, {}))
            kept.append(name)
    ratios = {function: (after[function] - own) / own for function, own in before.items() if own >= RATIO_FLOOR}
    lost = sum(-ratios[function] * before[function] for function in ratios if ratios[function] < 0)
    gained = sum(after[function] - before.get(function, 0) for function in after if function not in ratios)
    return ratios, (gained / lost if lost else None)


def predicted_change(own, scale, ratios, replacement):
    """What a document running OWN (function -> Ir, scaled to its figure by SCALE) gains or loses: each function's ratio on its
    own Ir, and what the members gained elsewhere per Ir lost, on the Ir it loses."""
    lost = sum(-ratios[function] * ir for function, ir in own.items() if ratios.get(function, 0) < 0)
    moved = sum(ratios[function] * ir for function, ir in own.items() if function in ratios)
    return scale * (moved + (replacement or 0.0) * lost)


def predictions_by_paths(profile, measured, base, head, phase, shared):
    """{document: the change the paths the measured members touched predict for it}, a measured member its own."""
    ratios, replacement = function_ratios(measured, base, head, phase)
    predicted = {}
    for name in shared:
        if name in measured:
            predicted[name] = head[name][phase] - base[name][phase]
        else:
            own = (base[name].get("functions") or profile[name].get("functions", {})).get(phase, {})
            predicted[name] = predicted_change(own, base[name][phase] / (sum(own.values()) or 1), ratios, replacement)
    return predicted


def replay_functions(profile, members, base, head, like=None):
    """replay() by the paths a change touched: each function's relative change over the members that run it is applied to every
    corpus document's own Ir in that function (its profile at the base); Ir the members gained in functions with no ratio is
    taken to replace the Ir they lost in functions that fell, in the same proportion. A member counts as measured. A row counts
    where both sides drew the document and the set holds function profiles of both."""
    result = {}
    for phase in VALIDATE_PHASES:
        shared = shared_documents(profile, base, head, phase)
        measured = [name for name in members if name in shared and base[name].get("functions") and head[name].get("functions")]
        if not shared or not measured:
            continue
        predicted = predictions_by_paths(profile, measured, base, head, phase, shared)
        flags = {name: predicted[name] > max(NOISE_FLOOR, NOISE_SHARE * base[name][phase]) for name in shared}
        result[phase] = phase_result(base, head, phase, shared, measured, predicted, flags)
    return result


def path_cells(profile, members, changes):
    """Per change and phase: what growing by the paths estimator needs: the members' summed function Ir before and after, the
    slower documents with their weights and own functions, and which of them are caught now."""
    cells = []
    for base, head in changes:
        for phase in VALIDATE_PHASES:
            shared = shared_documents(profile, base, head, phase)
            weights = {name: 100 if head[name][phase] - base[name][phase] >= MATERIAL * base[name][phase] else 1
                       for name in shared if slower(base[name][phase], head[name][phase])}
            if not weights:
                continue
            cells.append({"phase": phase, "base": base, "head": head, "weights": weights, "profile": profile})
    return cells


def cell_caught(cell, group):
    """The slower documents of a cell the paths estimator catches when GROUP are the measured members."""
    phase, base, head = cell["phase"], cell["base"], cell["head"]
    measured = [name for name in group if name in base and name in head and phase in base[name] and phase in head[name]
                and base[name].get("functions") and head[name].get("functions")]
    if not measured:
        return set()
    predicted = predictions_by_paths(cell["profile"], measured, base, head, phase, list(dict.fromkeys([*cell["weights"], *measured])))
    return {name for name in cell["weights"] if predicted[name] > max(NOISE_FLOOR, NOISE_SHARE * base[name][phase])}


def grow_paths(profile, members, changes, extra, tries=30):
    """grow() for the paths estimator: each step tries the TRIES documents slower in the most weight of CHANGES and keeps the one
    that catches the most weighted rows more (a material row 100); stops when none catches one more."""
    members, added = list(members), []
    cells = path_cells(profile, members, changes)
    weight = collections.Counter()
    for cell in cells:
        weight.update(cell["weights"])
    held = [cell_caught(cell, members) for cell in cells]
    for _ in range(extra):
        trial = [name for name, _ in weight.most_common() if name not in members][:tries]
        best, best_gain, best_held = None, 0, None
        for name in trial:
            now = [cell_caught(cell, members + [name]) for cell in cells]
            gain = sum(cell["weights"][doc] for cell, new, old in zip(cells, now, held) for doc in new - old) \
                - sum(cell["weights"][doc] for cell, new, old in zip(cells, now, held) for doc in old - new)
            if gain > best_gain:
                best, best_gain, best_held = name, gain, now
        if best is None:
            break
        members.append(best)
        added.append(best)
        held = best_held
    return members, added


def read_tier(tier, directory=SET_DIRECTORY):
    return [line.strip() for line in (directory / f"{tier}.txt").read_text().splitlines() if line.strip() and not line.startswith("#")]


def band_members(profile):
    """The band's sample over this profile's documents: EMPTY and every sixth corpus document, the three controls."""
    names = [name for name in profile if name != "EMPTY"]
    return ["EMPTY"] + [name for position, name in enumerate(names)
                        if position % 6 == 0 or Path(name).name in {f"{control}.lumi.json" for control in lvbase.CONTROLS}]


METHODS = {"nearest": replay, "paths": replay_functions}


def evaluate(profile, members, changes, like):
    """{method: [per change {phase: figures}]} of a set over the changes."""
    return {method: [function(profile, members, base, head, like) for base, head in changes] for method, function in METHODS.items()}


def summary(results):
    """Over the replayed changes of one set: slower rows and material rows caught, the changes whose slower rows the set shows
    at all (some slower row of the phase), and the median share of a change's summed Ir that the prediction misses."""
    rows = caught = material = material_caught = flagged = flaggable = alarms = 0
    errors = []
    for result in results:
        for figures in result.values():
            rows += figures["slower"]
            caught += figures["caught"]
            material += figures["material"]
            material_caught += figures["material_caught"]
            alarms += figures["flagged"] - figures["caught"]
            if figures["slower"]:
                flaggable += 1
                flagged += bool(figures["set_shows_slower"])
            if abs(figures["actual"]) >= 0.0005 * figures["base"]:
                errors.append(abs(figures["predicted"] - figures["actual"]) / abs(figures["actual"]))
    errors.sort()
    return {"slower": rows, "caught": caught, "material": material, "material_caught": material_caught,
            "false_alarms": alarms, "phases_with_slower_rows": flaggable, "phases_flagged": flagged, "median_error": errors[len(errors) // 2] if errors else None,
            "errors": len(errors)}


def growth_report(profile, sets, pairs, changes, like, extra):
    """Per tier: the documents that grow it to catch the slower rows of the changes, and how it does on them (in sample) and,
    grown on the other groups of changes, on each group in turn (held out)."""
    grown = {}
    for tier in TIERS:
        held_out = {method: [] for method in METHODS}
        for group in sorted({pair.get("group") for pair in pairs}):
            train = [change for pair, change in zip(pairs, changes) if pair.get("group") != group]
            test = [change for pair, change in zip(pairs, changes) if pair.get("group") == group]
            for method, found in evaluate(profile, grow_paths(profile, sets[tier], train, extra)[0], test, like).items():
                held_out[method] += found
        members, added = grow_paths(profile, sets[tier], changes, extra)
        grown[tier] = {"added": added, "size": len(members),
                       "in_sample": {method: summary(found) for method, found in evaluate(profile, members, changes, like).items()},
                       "held_out": {method: summary(found) for method, found in held_out.items()}}
    return grown


def command_validate(options):
    full = read_compressed(options.profile)["rows"]
    profile = {name: dict(row, functions=full[name]["functions"]) for name, row in load_rows(options.profile).items()}
    sets = {"band": band_members(profile), **{tier: read_tier(tier, Path(options.sets)) for tier in TIERS}}
    pairs = json.loads(Path(options.pairs).read_text())
    changes = [(load_rows(pair["base"]), load_rows(pair["head"])) for pair in pairs]
    for base, head in changes:
        lvbase.refuse_across_theme([(name, row, head[name]) for name, row in base.items() if name in head])
    like = Similar(profile)
    report = {"changes": [{"name": pair["name"], "group": pair.get("group"), "sets": {}} for pair in pairs], "summary": {}, "grown": {}}
    for tier, members in sets.items():
        results = evaluate(profile, members, changes, like)
        for index, entry in enumerate(report["changes"]):
            entry["sets"][tier] = {method: results[method][index] for method in METHODS}
        report["summary"][tier] = {method: summary(results[method]) for method in METHODS}
    if options.grow:
        report["grown"] = growth_report(profile, sets, pairs, changes, like, options.grow)
    Path(options.out).write_text(json.dumps(report, indent=1))
    print_validation(report)
    return 0


def print_validation(report):
    for entry in report["changes"]:
        print(entry["name"])
        for tier, methods in entry["sets"].items():
            for method, result in methods.items():
                for phase, figures in result.items():
                    error = 100.0 * (figures["predicted"] - figures["actual"]) / figures["base"]
                    print(f"  {tier:9s} {method:7s} {phase:7s} actual {figures['actual']:+,} predicted {figures['predicted']:+,} "
                          f"(error {error:+.4f} % of the phase); slower rows {figures['slower']} caught {figures['caught']} "
                          f"(material {figures['material']} caught {figures['material_caught']})")
    for tier, methods in report["summary"].items():
        for method, figures in methods.items():
            print(f"SUMMARY {tier} {method}: {figures}")
    for tier, figures in report["grown"].items():
        print(f"GROWN {tier}: +{len(figures['added'])} -> {figures['size']} documents {figures['added']}")
        for key in ("in_sample", "held_out"):
            for method, found in figures[key].items():
                print(f"  {key} {method}: {found}")
    return 0


# ---------------------------------------------------------------- affected: the documents a diff can move

CODE_SUFFIXES = (".c", ".inc")
# Files a render reads or is built from beyond the engine's functions: a change there may move any row.
BUILD_INPUTS = re.compile(r"(\.h$|CMakeLists\.txt$|\.cmake$|sdkconfig|^lumilang/render_harness/build\.py$|^tools/wasmsim/|^lumilang/lib/|"
                          r"^panel/managed_components/|^lumilang/fonts/|^lumilang/themes/)")
DOCUMENT_SUFFIXES = (".lumi.json", ".state.json")


def changed_lines(tree, base, head):
    """{path: (lines changed at BASE, lines changed at HEAD)} of the diff BASE..HEAD."""
    diff = lvbase.git(tree, "diff", "-U0", "--no-color", "--no-renames", base, head)
    changed, path = {}, None
    for line in diff.splitlines():
        if line.startswith("diff --git "):
            path = line.split(" b/", 1)[1]
            changed[path] = (set(), set())
        found = re.match(r"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@", line)
        if found and path:
            for side, start, count in ((0, found[1], found[2]), (1, found[3], found[4])):
                first, many = int(start), 1 if count is None else int(count)
                changed[path][side].update(range(first, first + many) if many else {first})
    return changed


def touched_functions(text, lines):
    """(names of the functions whose definition holds one of LINES, whether a line lies outside every function)."""
    import loopscan
    tokens, _ = loopscan.lex(text)
    spans = [(name, tokens[first][2], tokens[close][2]) for name, first, _, close in loopscan.definitions(tokens)]
    names = {name for name, first, last in spans if any(first <= line <= last for line in lines)}
    outside = any(not any(first <= line <= last for _, first, last in spans) for line in lines)
    return names, outside


def code_change(tree, path, sides):
    """(the functions a C file's changed lines fall in on either side, whether one falls outside every function)."""
    functions, outside = set(), False
    for reference, lines in sides:
        shown = subprocess.run(["git", "-C", str(tree), "show", f"{reference}:{path}"], capture_output=True, text=True, check=False)
        if shown.returncode and "does not exist" not in shown.stderr and "exists on disk, but not in" not in shown.stderr:
            sys.exit(f"benchset affected: git show {reference}:{path} failed: {shown.stderr.strip()[:200]}")
        text = shown.stdout if not shown.returncode else ""   # a file the diff adds or deletes has no text on that side
        if lines and text:
            names, beyond = touched_functions(text, lines)
            functions |= names
            outside |= beyond
    return functions, outside


def affected_documents(tree, base, head, coverage):
    """(documents ranked by how much of their Ir the touched functions hold, why each, the reason to fall back or None)."""
    functions, documents, unattributed = set(), {}, []
    for path, (old, new) in changed_lines(tree, base, head).items():
        if path.endswith(DOCUMENT_SUFFIXES):
            documents[path.replace(".state.json", ".lumi.json")] = "the diff changes the document"
        elif path.endswith(CODE_SUFFIXES):
            names, outside = code_change(tree, path, ((base, old), (head, new)))
            functions |= names
            unattributed += [f"{path} (a change outside every function body)"] if outside else []
        elif BUILD_INPUTS.search(path):
            unattributed.append(path)
    unprofiled = sorted(name for name in functions if not any(name in held for held in coverage.values()))
    if unprofiled:
        unattributed.append(f"functions no profiled document runs, inlined or new: {', '.join(unprofiled[:6])}")
    shares = collections.Counter()
    for document, held in coverage.items():
        for name in functions & held.keys():
            shares[document] += held[name]
    for document, _ in shares.most_common():
        documents.setdefault(document, "runs " + ", ".join(sorted(functions & coverage[document].keys())[:4]))
    return documents, "; ".join(unattributed) or None


def coverage_of(profile):
    """{document: {function: its largest share of a phase's Ir}} of a profile's rows; callgrind's `'N` suffix of a recursion
    level dropped."""
    coverage = {}
    for name, row in profile["rows"].items():
        held = {}
        for phase, functions in (row.get("functions") or {}).items():
            total = phase_total(row, phase) or 1
            for function, own in functions.items():
                function = function.split("'")[0]
                if own > 0:
                    held[function] = max(held.get(function, 0.0), own / total)
        if held:
            coverage[name] = held
    return coverage


def coverage_path(git_tree):
    """Where the coverage map of the tracked tree GIT_TREE is kept in the store, or None without a store."""
    store = benchcache.store_root()
    return store / "coverage" / f"{git_tree}.json" if store else None


def command_affected(options):
    measurecheck.guard("host-affected", options.limit, deep=options.deep)
    tree = Path(options.tree).resolve()
    base, _, head = options.range.partition("..")
    head = head or "HEAD"
    stored = coverage_path(lvbase.git(tree, "rev-parse", f"{base}^{{tree}}"))
    if options.profile:
        coverage = coverage_of(read_compressed(options.profile))
    elif stored and stored.is_file():
        coverage = json.loads(stored.read_text())
    else:
        sys.exit(f"benchset affected: no coverage map of {base} in the store ({stored}): run `benchset.py profile --ready` there, "
                 "or pass --profile FILE")
    documents, fall_back = affected_documents(tree, base, head, coverage)
    if fall_back:
        documents = {name: "the benchmark tier" for name in read_tier("benchmark")}
    picked = list(documents)[:options.limit]
    print(f"benchset affected {base}..{head}: {len(documents)} documents, the first {len(picked)} measured"
          + (f"; falls back to the benchmark tier: {fall_back}" if fall_back else ""))
    for name in picked:
        print(f"  {name}: {documents[name]}")
    print("--only " + ",".join(picked))
    return 0


# ---------------------------------------------------------------- the bench: a tier's documents in every phase

def build_motion_binary(tree, twice=False):
    """The tier-2 host `render` (real LVGL, the bench flags --drag-xy and --sweep): the wasm-sim native build stubs them out.
    TWICE: its `--density 2` build, a binary of its own."""
    built = lvbase.run([sys.executable, "plugin/host/harness.py", "render", "clock-faces", "--size", "480x480", "--no-tree",
                        *(["--density", "2"] if twice else [])], tree, environment=lvbase.host_compiler(tree))
    binary = tree / "plugin/host/build/t2" / ("t2-clock-faces-2x" if twice else "t2-clock-faces") / "render"
    if built.returncode or not binary.is_file():
        raise lvbase.Refused(f"tier-2 render build failed: {built.stdout[-300:]}{built.stderr[-300:]}")
    return binary


def motion_command(binary, tree, item, kind, gesture):
    command = [str(binary.relative_to(tree) if binary.is_relative_to(tree) else binary), "--size", "480x480", *lvbase.COMMON]
    if item.get("state") is not None:
        command += ["--state", item["state"]]
    return command + ["--doc", str(item["document"]), "--drag-xy" if kind == "drag" else "--sweep", gesture]


def motion_total(tree, binary, item, kind, gesture, scratch):
    """(callgrind Ir inside the harness' own drag_frame / sweep_step symbol, the steps its output reports, the exit code)."""
    command = motion_command(binary, tree, item, kind, gesture)
    def inputs():
        return tool_inputs(binary=benchcache.file_digest(binary), command=command, environment=lvbase.MEASURED,
                           platform=benchcache.platform_digest({"binary": binary}, "binary"), valgrind=lvbase.valgrind_version(),
                           tier="host callgrind tier-2")
    figures = CACHE.measured("motion-row", f"{item['document']} {kind} {gesture}", inputs,
                             lambda _: dict(zip(("total", "steps", "code"), motion_run(tree, command, item, kind, gesture, scratch)), status="ok"),
                             tree=tree, declared=[binary], keep=lambda figures: figures["code"] == 0 and figures["total"] > 0,
                             traced=lambda traced: lvbase.run(command, tree, timeout=300, environment=dict(lvbase.MEASURED, **traced)))
    return figures["total"], figures["steps"], figures["code"]


def motion_run(tree, command, item, kind, gesture, scratch):
    with tempfile.TemporaryDirectory(dir=scratch) as directory:
        output = Path(directory) / "callgrind.out"
        ran = lvbase.run(["valgrind", "--tool=callgrind", f"--callgrind-out-file={output}", *command], tree, timeout=1800, environment=lvbase.MEASURED)
        _, called = read_costs(output)
    symbol = "drag_frame" if kind == "drag" else "sweep_step"
    found = re.search(r'^@@SWEEP \{"steps":(\d+)', ran.stdout, re.M)
    steps = DRAG_FRAMES if kind == "drag" else int(found.group(1)) if found else 0
    return sum(cost for name, cost in called.items() if name.startswith(symbol)), steps, ran.returncode


def motion_figure(tree, binary, item, kind, gesture, scratch):
    """Callgrind Ir per step of a drag (12 frames) or a scroll sweep, as the harness' own drag_frame / sweep_step symbols hold
    them; a sweep's first call (the frame that shows the start) is taken off by a sweep of no steps. None when it did not run."""
    total, steps, code = motion_total(tree, binary, item, kind, gesture, scratch)
    if code or not total or not steps:
        return None
    if kind == "sweep":
        scroller = gesture.split("=")[0]
        total -= motion_total(tree, binary, item, kind, f"{scroller}=0:0:{SWEEP_STEP}", scratch)[0]
    return {"ir": total, "steps": steps, "step": total // steps}


def step_figures(row):
    """The per-frame motion figures the phases run itself gives: an animation frame and an ease frame, and the idle frame."""
    report = row.get("report") or {}
    figures = {}
    introduction, settle = report.get("intro") or {}, report.get("settle") or {}
    if introduction.get("drew") and row.get("intro"):
        figures["anim_step"] = row["intro"] // introduction["drew"]
    if settle.get("drew", 0) >= 2 and row.get("settle"):
        figures["ease_step"] = row["settle"] // settle["drew"]
    return figures


def bench_item(tree, binary, name, item, motion, scratch, wasm=None):
    row = profile_row(tree, {"native": tree / "tools/wasmsim/build/native/render"}, item, scratch, functions=False)
    if row["status"] != "ok":
        return row
    row.update(step_figures(row))
    for kind in ("drag", "sweep"):
        if kind in motion.get(name, {}) and binary:
            found = motion_figure(tree, binary, item, kind, motion[name][kind], scratch)
            if found:
                row[f"{kind}_step"] = found["step"]
    if wasm:
        row["ram"] = lvbase.wasm_ram(tree, wasm, Path(item["document"]), item["state"], item["again"])
    return row


def bench_items(tree, members, specification):
    items = {}
    for name in members:
        known = specification["items"].get(name, {})
        state = lvbase.state_text(tree, name)
        items[name] = {"document": str(lvbase.corpus_document(tree, name)), "state": json.dumps(json.loads(state)) if state else None,
                       "again": known.get("again")}
    return items


def variant_rows(tree, tier, specification, scratch):
    """The tier's documents under a run mode of their own, as `name@variant` rows (phases only; density 2 has no patch)."""
    rows = {}
    for name, variant in specification.get("variants", {}).get(tier, []):
        item = bench_items(tree, [name], specification)[name]
        item["args"] = RUN_VARIANTS[variant]
        if variant == "density2":
            item.update(binary=str(build_motion_binary(tree, twice=True)), again=None)
        rows[f"{name}@{variant}"] = profile_row(tree, {"native": tree / "tools/wasmsim/build/native/render"}, item, scratch, functions=False)
    return rows


def read_specification(directory=SET_DIRECTORY):
    return json.loads((directory / "spec.json").read_text())


def measure_set(tree, members, specification, jobs, scratch, motion=True, wasm=True):
    binaries = {"native": tree / "tools/wasmsim/build/native/render", "wasm": tree / "tools/wasmsim/build/render.wasm",
                "runner": tree / "tools/wasmsim/build/wasmrun"}
    ram = binaries if wasm and binaries["wasm"].is_file() and binaries["runner"].is_file() else None
    binary = build_motion_binary(tree) if motion and any(specification["motion"].get(name) for name in members) else None
    items = bench_items(tree, members, specification)
    rows = lvbase.parallel(lambda name: bench_item(tree, binary, name, items[name], specification["motion"], scratch, ram), members, jobs)
    return dict(zip(members, rows))


ROW_KEYS = PHASES + ("drag_step", "sweep_step", "anim_step", "ease_step")


def row_pairs(base_rows, head_rows, key):
    """[(document, base, head)] of a phase or step both sides measured."""
    return [(name, base_rows[name][key], row[key]) for name, row in head_rows.items()
            if row.get("status") == "ok" and name in base_rows and base_rows[name].get(key) and row.get(key)]


def sum_line(key, pairs):
    before, after = sum(pair[1] for pair in pairs), sum(pair[2] for pair in pairs)
    return (f"  {key} summed over the {len(pairs)} documents: {before:,} -> {after:,} Ir ({lvbase.signed(after - before)}, "
            f"{lvbase.percent(after - before, before)} of the sum); {before / FRAME_INSTRUCTIONS:,.2f} -> {after / FRAME_INSTRUCTIONS:,.2f} proto frames; "
            f"lower {sum(after < before for _, before, after in pairs)}, equal {sum(after == before for _, before, after in pairs)}, higher {sum(after > before for _, before, after in pairs)}")


def slower_lines(slower_rows):
    slower_rows = sorted(slower_rows, key=lambda row: -(row[3] - row[2]))
    head = (f"  slower rows ({len(slower_rows)}, every one, past 0.05 % of the row and {NOISE_FLOOR} Ir):" if slower_rows
            else "  slower rows: none")
    return [head] + [f"    {name} {key}: {before:,} -> {after:,} Ir ({lvbase.signed(after - before)}, {lvbase.percent(after - before, before)} of the row)"
                     for name, key, before, after in slower_rows]


def heap_lines(base_rows, head_rows):
    lines = []
    for key in ("after_build", "peak"):
        pairs = [(name, base_rows[name]["ram"][key], row["ram"][key]) for name, row in head_rows.items()
                 if name in base_rows and key in (row.get("ram") or {}) and key in (base_rows[name].get("ram") or {})]
        if not pairs:
            continue
        before, after = sum(pair[1] for pair in pairs), sum(pair[2] for pair in pairs)
        lines.append(f"  heap {key} [wasm32, LumiLang heap + LVGL pool] summed over the {len(pairs)} documents: {before:,} -> {after:,} B "
                     f"({lvbase.signed(after - before)}, {lvbase.percent(after - before, before)} of the sum); higher {sum(after > before for _, before, after in pairs)}")
        lines += [f"    {name} {key}: {before:,} -> {after:,} B ({lvbase.signed(after - before)})" for name, before, after in pairs if after > before]
    return lines


def idle_lines(head_rows):
    """An idle frame that drew in a document whose frames after the first draw did not."""
    drew = [(name, row["report"]) for name, row in head_rows.items() if row.get("report")]
    return [f"  IDLE FRAME DREW {name}: {report['steady']['px']} px with no animation" for name, report in drew
            if report.get("steady", {}).get("drew") and not (report.get("intro") or {}).get("drew")]


def bench_lines(base_rows, head_rows):
    """The band's report form for the set: per phase the summed Ir, then every slower row, then the heap and the idle frames."""
    lines, slower_rows = [], []
    for key in ROW_KEYS:
        pairs = row_pairs(base_rows, head_rows, key)
        if pairs:
            lines.append(sum_line(key, pairs))
            slower_rows += [(name, key, before, after) for name, before, after in pairs if slower(before, after)]
    return lines + slower_lines(slower_rows) + heap_lines(base_rows, head_rows) + idle_lines(head_rows)


def command_bench(options):
    tree = Path(options.tree).resolve()
    specification = read_specification()
    members = read_tier(options.tier)
    scratch = tree / ".tmp" / "benchset"
    scratch.mkdir(parents=True, exist_ok=True)
    started = time.time()
    if not (tree / "tools/wasmsim/build/native/render").is_file() or options.build:
        lvbase.build_host(tree)
    wait_for_load()
    rows = measure_set(tree, members, specification, options.jobs, scratch, motion=not options.no_motion, wasm=not options.no_wasm)
    if not options.no_variants:
        rows.update(variant_rows(tree, options.tier, specification, scratch))
    head = {"sha": lvbase.git(tree, "rev-parse", "HEAD"), "tier": options.tier, "made": lvbase.utc_now(), "rows": rows}
    if options.out:
        Path(options.out).write_text(json.dumps(head, indent=1))
    print(f"benchset bench: tier {options.tier}, {len(rows)} documents, {head['sha'][:12]} [host callgrind Ir, 480x480], "
          f"{(time.time() - started):.0f} s")
    failed = [name for name, row in rows.items() if row["status"] not in ("ok", "refused")]
    if options.base:
        base = json.loads(Path(options.base).read_text())
        lvbase.refuse_across_theme([(name, base["rows"][name], row) for name, row in rows.items() if name in base["rows"]])
        print(f"vs base {base['sha'][:12]} (tier {base['tier']}):")
        print("\n".join(bench_lines(base["rows"], rows)))
    else:
        for name, row in rows.items():
            print(f"  {name}: " + ", ".join(f"{key} {row[key]:,}" for key in ROW_KEYS if row.get(key)))
    return 1 if failed else 0


# ---------------------------------------------------------------- variants: a document under a run mode of its own

def new_share(row, plain):
    """The share of a variant run's Ir that is in functions the plain run (PLAIN: its functions per phase) runs ten times less."""
    new = total = 0
    for phase in COVER_PHASES:
        for function, own in row["functions"].get(phase, {}).items():
            total += own
            new += own if own > 10 * plain.get(phase, {}).get(function, 0) else 0
    return round(new / total, 4) if total else 0.0


def variant_items(profile, members, variant, tier2):
    """The members under a run mode: density 2 is the tier-2 build of its own and takes no patch (the harness refuses one)."""
    twice = variant == "density2"
    return {name: dict(profile["items"][name], args=RUN_VARIANTS[variant], binary=tier2 if twice else None,
                       again=None if twice else profile["items"][name]["again"])
            for name in members if name != "EMPTY"}


def command_variants(options):
    """Each tier document under density 2 and the e-paper face: the variant that reaches the most Ir in functions the plain run
    barely runs is the one a tier carries."""
    tree = Path(options.tree).resolve()
    profile = read_compressed(options.profile)
    scratch = tree / ".tmp" / "benchset"
    scratch.mkdir(parents=True, exist_ok=True)
    members = read_tier("benchmark", Path(options.sets))
    scores, tier2 = {}, str(build_motion_binary(tree, twice=True))
    for variant in RUN_VARIANTS:
        rows = measure(tree, variant_items(profile, members, variant, tier2), options.jobs, scratch, functions=True)
        scores[variant] = {name: {"new_share": new_share(row, profile["rows"][name]["functions"]),
                                  "ir": sum(row.get(phase) or 0 for phase in COVER_PHASES)}
                           for name, row in rows.items() if row["status"] == "ok"}
    Path(options.out).write_text(json.dumps(scores, indent=1))
    for variant, rows in scores.items():
        best = sorted(rows.items(), key=lambda pair: -pair[1]["new_share"])[:3]
        print(variant, [(name, row["new_share"]) for name, row in best])
    return 0


# ---------------------------------------------------------------- select: write the tiers

MOTION_FEATURES = ("motion-drag", "motion-scroll", "motion-ease", "motion-anim")


def document_motion(tree, item, row, keys, binary):
    """(motion features, the gestures) of one document: a drag or a sweep that draws, an ease, an animation."""
    gestures = discover_motion(tree, item, binary) if keys & {"drag", "scroll"} else {}
    report = row.get("report") or {}
    found = [f"motion-{kind}" for kind in ("drag", "scroll") if (kind if kind == "drag" else "sweep") in gestures]
    found += ["motion-ease"] if (report.get("settle") or {}).get("drew", 0) >= 2 else []
    found += ["motion-anim"] if (report.get("intro") or {}).get("drew") else []
    return found, gestures


def document_features(tree, profile, binary=None):
    """{document: features}: the format's own (from the lowered document) and the motion the render itself showed."""
    features, motion = {}, {}
    for name, item in profile["items"].items():
        row = profile["rows"][name]
        if row.get("status") != "ok":
            continue
        path = Path(item["document"])
        tokens = document_tokens((path if path.is_absolute() else tree / path).read_text())
        found, gestures = document_motion(tree, item, row, {key for kind, key, *_ in tokens if kind == "key"}, binary)
        features[name] = features_of(tokens) + found
        if gestures:
            motion[name] = gestures
    return features, motion


def coverage(profile, members):
    """Per phase the share of the corpus' Ir held by functions at least one member touches, and per feature its counts."""
    rows = {name: row for name, row in profile["rows"].items() if row.get("status") == "ok"}
    shares = corpus_shares(rows)
    table = {}
    for phase in COVER_PHASES:
        covered = sum(share for (phase_name, function), share in shares.items()
                      if phase_name == phase and any(touch_strength(rows[name], phase, function) > 0 for name in members if name in rows))
        table[phase] = round(covered, 4)
    return table


def chosen_variants(path, result):
    """{tier: [[document, variant]]}: per run mode the tier document that runs the most Ir in functions the plain run barely
    runs (quick one, benchmark two)."""
    scores = json.loads(Path(path).read_text())
    chosen = {}
    for tier, count in (("quick", 1), ("benchmark", 2)):
        chosen[tier] = []
        for variant, rows in scores.items():
            if max(row["new_share"] for row in rows.values()) < VARIANT_FLOOR:
                continue   # a mode that runs no code the plain run does not (round) is no run of its own
            ranked = sorted((name for name in rows if name in result[tier]["documents"]), key=lambda name: (-rows[name]["new_share"], rows[name]["ir"]))
            chosen[tier] += [[name, variant] for name in ranked[:count]]
    return chosen


def tier_rule(options, tier):
    rule = dict(TIER_RULES[tier])
    rule.update({key: getattr(options, f"{tier}_{key}") for key in rule if getattr(options, f"{tier}_{key}", None) is not None})
    return rule


def select_tier(profile, rows, features, rule, previous):
    """One tier: the documents (PREVIOUS, a smaller tier's [(document, why)], and the forced ones first), why each is in, the
    features each holds and the Ir covered."""
    picked, reasons, uncovered = greedy(rows, features, rule, start=previous + forced_documents(rows, rule))
    counts = {feature: {"corpus": sum(feature in found for found in features.values()),
                        "tier": sum(feature in features[name] for name in picked)} for feature in list(FEATURES) + list(MOTION_FEATURES)}
    return {"documents": picked, "reasons": reasons, "rule": rule, "features": counts,
            "uncovered": [str(element[1]) for element in uncovered], "coverage": coverage(profile, picked)}


def write_set(directory, profile, result, features, motion, variants):
    directory.mkdir(parents=True, exist_ok=True)
    for tier in TIERS:
        (directory / f"{tier}.txt").write_text("\n".join(result[tier]["documents"]) + "\n")
    used = {name for tier in TIERS for name in result[tier]["documents"]}
    specification = {"sha": profile["sha"], "items": {name: {"again": profile["items"][name]["again"], "patch": profile["items"][name]["patch"]}
                                              for name in used},
            "motion": {name: motion.get(name, {}) for name in used},
            "features": {name: features[name] for name in used}, "variants": variants}
    (directory / "spec.json").write_text(json.dumps(specification, indent=1, sort_keys=True))
    (directory / "selection.json").write_text(json.dumps(result, indent=1))


def command_select(options):
    tree = Path(options.tree).resolve()
    profile = read_compressed(options.profile)
    features, motion = document_features(tree, profile, build_motion_binary(tree))
    rows = {name: row for name, row in profile["rows"].items()
            if row.get("status") == "ok" and name in features and not name.startswith(GENERATED)}
    result, previous = {}, []
    also = dict(item.split("=", 1) for item in options.also)
    for tier in TIERS:
        extra = [(name, why) for name, why in also.items() if name in rows] if tier == TIERS[-1] else []
        result[tier] = select_tier(profile, rows, features, tier_rule(options, tier), previous + extra)
        previous = [(name, result[tier]["reasons"][name]) for name in result[tier]["documents"]]
        print(f"{tier}: {len(previous)} documents, Ir share covered {result[tier]['coverage']}, uncovered {len(result[tier]['uncovered'])}")
    variants = chosen_variants(options.variants, result) if options.variants else {tier: [] for tier in TIERS}
    write_set(Path(options.out), profile, result, features, motion, variants)
    return 0


def arguments(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    profile = sub.add_parser("profile", help="corpus-wide per-phase function profiles (or --figures: phase Ir only)")
    profile.add_argument("--tree", default=str(ROOT))
    profile.add_argument("--out", required=True)
    profile.add_argument("--only", default="")
    profile.add_argument("--items", help="a stored items file (documents, states, patches) instead of picking patches again")
    profile.add_argument("--figures", action="store_true")
    profile.add_argument("--ready", action="store_true", help="the one whole-corpus profile of a pull request head, before ready")
    profile.add_argument("--jobs", type=int, default=4)
    select = sub.add_parser("select", help="the tiers from a profile: a greedy weighted cover")
    select.add_argument("profile")
    select.add_argument("--tree", default=str(ROOT))
    select.add_argument("--out", default=str(SET_DIRECTORY))
    select.add_argument("--variants", help="the file `variants` wrote")
    select.add_argument("--also", action="append", default=[], metavar="DOCUMENT=REASON",
                        help="a document the largest tier takes besides the cover, with the reason (a replay asked for it)")
    for tier, rule in TIER_RULES.items():
        for key in rule:
            select.add_argument(f"--{tier}-{key}", type=float if key in ("share", "dominant") else int)
    variants = sub.add_parser("variants", help="the run modes (density 2, e-paper) a tier document is most different under")
    variants.add_argument("profile")
    variants.add_argument("--tree", default=str(ROOT))
    variants.add_argument("--sets", default=str(SET_DIRECTORY))
    variants.add_argument("--out", required=True)
    variants.add_argument("--jobs", type=int, default=2)
    replay = sub.add_parser("replay", help="corpus-wide phase Ir at each ref, one file a ref")
    replay.add_argument("refs", nargs="+")
    replay.add_argument("--tree", default=str(ROOT))
    replay.add_argument("--out", required=True)
    replay.add_argument("--items", required=True, help="the items file of one snapshot of the corpus, used at every ref")
    replay.add_argument("--jobs", type=int, default=4)
    validate = sub.add_parser("validate", help="replayed changes against the band, quick and benchmark")
    validate.add_argument("profile")
    validate.add_argument("--pairs", required=True)
    validate.add_argument("--sets", default=str(SET_DIRECTORY))
    validate.add_argument("--out", required=True)
    validate.add_argument("--grow", type=int, default=0, help="also grow each tier by up to N documents that catch the missed rows, "
                          "held out one pair group at a time")
    bench = sub.add_parser("bench", help="a tier's documents in every phase, against a stored base if given")
    bench.add_argument("--tier", choices=TIERS, required=True)
    bench.add_argument("--tree", default=str(ROOT))
    bench.add_argument("--base", help="a file an earlier `bench --out` wrote")
    bench.add_argument("--out")
    bench.add_argument("--build", action="store_true", help="build the tree's host renderers first")
    bench.add_argument("--no-motion", action="store_true", help="leave out the drag and scroll steps (the tier-2 build)")
    bench.add_argument("--no-variants", action="store_true", help="leave out the density 2, e-paper and round runs")
    bench.add_argument("--no-wasm", action="store_true", help="leave out the wasm32 heap figures")
    bench.add_argument("--jobs", type=int, default=4)
    affected = sub.add_parser("affected", help="the documents whose profiled functions a diff BASE..HEAD touches")
    affected.add_argument("range", metavar="BASE..HEAD")
    affected.add_argument("--tree", default=str(ROOT))
    affected.add_argument("--profile", help="a `profile` file of BASE (default: the coverage map its --ready sweep stored)")
    affected.add_argument("--limit", type=int, default=10)
    for command in (profile, affected):
        command.add_argument("--deep", metavar="REASON", help="go past the forced-measurement cap (more than 10 documents); "
                             "name the printed Deep line in the PR body")
    for command in (profile, variants, replay, bench):
        command.add_argument("--no-cache", action="store_true", help="measure every row fresh and store nothing (benchcache.py)")
    return parser.parse_args(argv)


def main(argv=None):
    global CACHE
    argv = benchnode.refuse_off_bench_node(sys.argv[1:] if argv is None else argv, ("profile", "replay", "variants", "bench"), "benchset")
    options = arguments(argv)
    if options.command in ("profile", "variants", "replay", "bench"):
        CACHE = lvbase.CACHE = benchcache.tool_cache("benchset", enabled=not options.no_cache)
    return {"affected": command_affected, "profile": command_profile, "bench": command_bench, "replay": command_replay, "select": command_select, "variants": command_variants,
            "validate": command_validate}[options.command](options)


if __name__ == "__main__":
    sys.exit(main())
