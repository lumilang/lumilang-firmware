#!/usr/bin/env python3
"""motion_oracle - the frames of every moving document and of probe documents drawn at matched ticks, recorded on one head and compared on another.

    python3 tools/motion_oracle.py list     [--root TREE] [--only TEXT] [--sizes S]
    python3 tools/motion_oracle.py record   --out DIR [--harness EXE] [--root TREE] [--only TEXT] [--sizes S] [-j N]
    python3 tools/motion_oracle.py compare  --base DIR [--harness EXE] [--root TREE] [--out DIR2] [-j N]
    python3 tools/motion_oracle.py selftest --out DIR --mutant EXE [--harness EXE] [--expect ARM,ARM] [--only TEXT]

What it records. A script over lumilang/render_harness (built once: `HOST_JOBS=2 python3 lumilang/render_harness/build.py`, the
default --harness; nothing else is built; libdoc's node tools need the root `npm ci`). The harness has its own virtual clock, so `--tick T` draws the frame a device
draws T ms after the open, the same bytes every time: a case is (size, document, scenario, tick) and its digest is the
sha256 of the PNG. Documents are every tracked *.lumi.json whose text states motion or a control (a `motion`,
`transition-*`, `while`, `ease`, `fling`, `tick`, `flow`, an arc, a button, slider or toggle), each in `open` (the document
at ticks 0 to 1000), `step` (--state [S0, S1] 100 ms apart: S1 moves every number 25 and flips every boolean) and, for the
first button, slider and toggle with an id, `press` (--down at 20 ms, --up at 400) and `tap`. The probe documents under
lumilang/fixtures/motion_oracle/ add the arms the corpus lacks, each a table row below: theme-at (a theme message while a
control moves), rebuild-at (the same document built again, a size-class change, while it moves), mono (the 1-bit class,
where every control snaps), round (a round screen), drag (a scripted pointer path on a scroller and a slider), overlap
(two controls moving at once) and dense (every 16 ms tick of a 600 ms motion, for a short list of scenarios: the sampled
ticks miss a one-step difference in a curve, the dense ones see it; about 300 frames, under a minute at -j 2).

How to compare. `record` once on the base head, build the head's harness, `compare` names every frame whose digest differs
(`DIFF size document scenario@tick base head px box [tags]`), the changed pixels and box taken against the base picture,
then `ORACLE arm NAME: equal/total` for each arm and exits 1 on any difference or failed render, 0 on none. The head is fed
the base's resolved documents (DIR/inputs), so a document change cannot hide in the comparison. A mutant or head must be
built from the same harness sources as the base. `selftest` records twice with one harness (the restore control: 0 frames
differ) and compares a mutant harness (the positive control: each ARM of --expect must name a frame).

What it cannot see. A difference between two sampled ticks (the probes' dense scenarios sample every 16 ms of 600 ms, the
corpus 7 to 12 ticks); a document that states no motion and has no control; the colour class only outside the mono arm;
shapes other than rect outside the round arm; one finger only (the harness has one pointer); anything the harness cannot
draw: a board's own timing, DMA or touch controller; a frame on glass. Equal digests mean equal pictures on the host, not
equal timing on a device.
@req UI-165
"""
import argparse
import concurrent.futures
import hashlib
import json
import re
import struct
import subprocess
import sys
import zlib
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROBES = ROOT / "lumilang" / "fixtures" / "motion_oracle"
sys.path.insert(0, str(ROOT / "lumilang"))
import libdoc  # noqa: E402  a `use` inlined as every sender does (FMT-5)
from pngread import decode_png  # noqa: E402

DRAW = ["--shape", "rect", "--dpi", "150", "--band", "51"]
OPEN_TICKS = (0, 16, 50, 100, 200, 350, 600, 1000)
STEP_TICKS = (110, 130, 160, 200, 300, 500, 900)
PRESS_TICKS = (30, 60, 100, 140, 220, 390, 410, 440, 480, 520, 600, 900)
TAP_TICKS = (20, 36, 60, 100, 140, 200, 400)
DENSE_TICKS = tuple(range(16, 624, 16))
DENSE_STEP_TICKS = tuple(range(112, 720, 16))
FLASH_TICKS = tuple(range(16, 1000, 16))   # two 450 ms flashes and a fade back to opaque
FLASH_STEP_TICKS = tuple(range(112, 1000, 16))
STEP = ["--state", "{step}", "--step-ms", "100"]
MONO = ["--color", "i1", "--theme", "hearth-light", "--theme-display", "mono"]
TAGS = {   # what makes a document a motion document: a key or a kind it states
    "motion": r'"motion"\s*:', "transition": r'"transition-(property|duration)"', "while": r'"while"\s*:',
    "ease": r'"ease"\s*:', "fling": r'"fling"', "tick": r'\btick\b', "flow": r'"flow"', "arc": r'"type"\s*:\s*"arc"',
    "toggle": r'"type"\s*:\s*"toggle"', "slider": r'"type"\s*:\s*"slider"', "button": r'"type"\s*:\s*"button"',
}
CONTROLS = ("button", "slider", "toggle")
POINT = re.compile(r"~([\d.]+)/([\d.]+)@")   # ~FRACTION_X/FRACTION_Y@MS in a flag: that point of the display, in px, whatever its size


def cut(option, value, moves):
    """Each move of `moves` (name, flags, ms of the cut, ticks) with `option value` applied at its cut."""
    return [(name, flags + [option, f"{value}@{when}"], ticks) for name, flags, when, ticks in moves]


def press(ident, down, up):
    return ["--down", f"{ident}@{down}", "--up", f"{ident}@{up}"]


# Moves across which a theme message or a rebuild lands: a look in, a look out, a toggle's slide, an eased binding, the open.
MOVES = [
    ("press-in", ["--down", "b_while@20"], 50, (30, 60, 100, 140, 240, 400)),
    ("press-out", press("b_while", 20, 120), 180, (100, 140, 200, 260, 340, 500)),
    ("toggle", ["--tap", "t_while@20"], 60, (30, 60, 100, 140, 200, 400)),
    ("eased", STEP, 200, (110, 160, 200, 240, 300, 400, 600)),
    ("open", [], 100, (50, 100, 140, 200, 350, 600)),
]
# arm -> (probe document, harness flags after DRAW, sizes or None for --sizes, [(scenario, flags, ticks)]).
ARMS = {
    "theme-at": ("controls", [], None, cut("--theme-at", "lumen-light", MOVES)),
    "rebuild-at": ("controls", [], None, cut("--rebuild-at", "151", MOVES)),
    "mono": ("controls", MONO, None, [
        ("press-button", press("b_while", 20, 300), (30, 60, 100, 200, 300, 360, 400, 600)),
        ("press-slider", press("s_while", 20, 300), (30, 60, 100, 200, 300, 360, 400, 600)),
        ("tap-toggle", ["--tap", "t_while@20"], TAP_TICKS),
        ("step", STEP, STEP_TICKS),
    ]),
    "round": ("round", ["--shape", "round"], ("480x480", "240x240"), [
        ("press-button", press("r_a", 20, 300), (30, 60, 100, 200, 300, 360, 400, 600)),
        ("tap-toggle", ["--tap", "r_t@20"], TAP_TICKS),
        ("step", STEP, STEP_TICKS),
        ("open", [], OPEN_TICKS),
    ]),
    "drag": ("scroll", [], None, [
        ("scroller", ["--down", "~0.5/0.80@20", "--move", "~0.5/0.70@50", "--move", "~0.5/0.60@80", "--move", "~0.5/0.50@110",
                      "--up", "~0.5/0.45@140"], (30, 60, 90, 120, 150, 200, 260, 340, 450, 600, 900)),
        ("flick", ["--down", "~0.5/0.80@20", "--move", "~0.5/0.55@36", "--up", "~0.5/0.40@52"], (40, 60, 90, 130, 200, 300, 450, 700, 1000)),
        ("slider", ["--down", "s_drag@20", "--move", "~0.80/0.04@50", "--move", "~0.40/0.04@80", "--up", "~0.95/0.04@110"],
         (30, 60, 90, 120, 200, 400)),
    ]),
    "overlap": ("overlap", [], None, [
        ("releases", press("b_a", 20, 140) + press("b_b", 170, 330), (30, 80, 140, 170, 200, 260, 340, 400, 500, 650)),
        ("double-flip", ["--tap", "t_b@20", "--tap", "t_b@80"], (40, 80, 100, 140, 200, 260, 400)),
        ("toggle-and-press", ["--tap", "t_a@20"] + press("b_a", 60, 220), (40, 70, 100, 140, 200, 240, 300, 400, 500)),
        ("lift", STEP, STEP_TICKS),
    ]),
    "transition": ("transition", [], None, [
        ("step", STEP, STEP_TICKS),
        ("dense", STEP, DENSE_STEP_TICKS),
    ]),
    # a fill colour that flashes under an opaque, translucent, faded, shadowed, rounded, hidden, later, nested, clipped or fading cover (damage clipping)
    "occlude-a": ("occludea", [], None, [("flash", [], FLASH_TICKS), ("stop", STEP, FLASH_STEP_TICKS)]),
    "occlude-b": ("occludeb", [], None, [("flash", [], FLASH_TICKS), ("stop", STEP, FLASH_STEP_TICKS)]),
    "occlude-c": ("occludec", [], None, [("flash", [], FLASH_TICKS), ("stop", STEP, FLASH_STEP_TICKS)]),
    # sceptic-a to f: covers over a flashing fill, 480x480 only (a cell is under the 16,384 px floor at 320x240): fading, bordered, hidden,
    # many, shadowed, nested, rounded, scaled, in a scroller, under a faded ancestor, each control kind, a press and a theme message.
    **{f"sceptic-{k}": (f"sceptic{k}", [], ("480x480",), [("flash", [], FLASH_TICKS), ("stop", STEP, FLASH_STEP_TICKS)] + extra)
       for k, extra in (("a", []), ("b", []), ("c", []), ("d", []), ("e", [("press", press("kc", 120, 500), FLASH_TICKS), ("theme", STEP + ["--theme-at", "lumen-light@250"], (256, 272, 288, 304, 400))]), ("f", [("press", press("kb", 120, 500), FLASH_TICKS), ("press-overflow", press("ko", 120, 500), FLASH_TICKS)]))},
    "dense": ("controls", [], None, [
        ("press", press("b_while", 20, 200), DENSE_TICKS),
        ("transition", press("b_trans", 20, 200), DENSE_TICKS),
        ("toggle", ["--tap", "t_plain@20"], DENSE_TICKS),
        ("eased", STEP, DENSE_STEP_TICKS),
    ]),
}


def load_state(path):
    return json.loads(path.read_text()) if path.is_file() else {}


def perturbed(value):
    """The state S1: every number moved 25 (down past 75), every boolean flipped; a string, null and a key stay."""
    if isinstance(value, bool):
        return not value
    if isinstance(value, (int, float)):
        return value - 25 if value > 75 else value + 25
    if isinstance(value, list):
        return [perturbed(item) for item in value]
    if isinstance(value, dict):
        return {key: perturbed(item) for key, item in value.items()}
    return value


def controls_of(node, found):
    """The first button, slider and toggle that carries an `id`, walking children in order."""
    if isinstance(node, dict):
        kind, ident = node.get("type"), node.get("id")
        if kind in CONTROLS and isinstance(ident, str) and ident and kind not in found:
            found[kind] = ident
        for value in node.values():
            controls_of(value, found)
    elif isinstance(node, list):
        for item in node:
            controls_of(item, found)
    return found


def corpus_scenarios(text, document):
    """(tags, [(scenario, harness flags with {step} holes, ticks)]) of a corpus document; only what its text can show."""
    tags = sorted(tag for tag, pattern in TAGS.items() if re.search(pattern, text))
    out = []
    if set(tags) & {"motion", "transition", "ease", "fling", "tick", "flow", "arc", "while"}:
        out.append(("open", [], OPEN_TICKS))
    if set(tags) & {"ease", "while", "arc", "toggle", "slider", "tick", "flow"}:
        out.append(("step", STEP, STEP_TICKS))
    for kind, ident in sorted(controls_of(document, {}).items()):
        out.append((f"press:{kind}:{ident}", press(ident, 20, 400), PRESS_TICKS))
        out.append((f"tap:{kind}:{ident}", ["--tap", f"{ident}@20"], TAP_TICKS))
    return ",".join(tags), out


def has_root(path):
    try:
        return '"root"' in path.read_text()
    except OSError:   # tracked, deleted in the working tree
        return False


def documents(root, only):
    """The tracked documents with a root; research/, vendored and node_modules copies left out, as corpus_parity.py does."""
    listed = subprocess.run(["git", "-C", str(root), "ls-files", "*.lumi.json"], capture_output=True, text=True, check=True).stdout.split()
    keep = [name for name in listed if not name.startswith("research/") and "/vendor" not in name and "node_modules" not in name
            and (not only or only in name)]
    return [(name, root / name) for name in keep if has_root(root / name)]


def resolve(name, path, out):
    """The document's text with its `use` inlined, its state and the state steps written to out/inputs: (slug, text, document), or None."""
    slug = re.sub(r"[^A-Za-z0-9._-]", "_", name)
    folder = out / "inputs" / slug
    folder.mkdir(parents=True, exist_ok=True)
    try:
        text = Path(libdoc.resolved_path(path, folder)).read_text()
        document = json.loads(text)
    except (Exception, SystemExit):   # a document the resolver refuses is not a motion document
        return None
    state = load_state(path.with_name(re.sub(r"\.(lumilang|probe)\.json$", ".state.json", path.name)))
    steps = path.with_name(re.sub(r"\.probe\.json$", ".steps.json", path.name))   # a probe may state its own timeline of states
    (folder / "doc.json").write_text(text)
    (folder / "step.json").write_text(steps.read_text() if steps.is_file() and path.name.endswith(".probe.json") else json.dumps([state, perturbed(state)]))
    (folder / "state.json").write_text(json.dumps(state))
    return slug, text, document


def corpus_cases(root, out, sizes, only):
    """The cases of every tracked document whose path has `only` and whose text states motion or a control."""
    cases = []
    for name, path in documents(root, only):
        resolved = resolve(name, path, out)
        if resolved:
            slug, text, document = resolved
            tags, listed = corpus_scenarios(text, document)
            cases += [(size, slug, tags, scenario, flags, tick) for scenario, flags, ticks in listed for size in sizes for tick in ticks]
    return cases


def arm_cases(out, sizes, only_arm):
    """The cases of the arm named `only_arm` (every arm when it is None or empty), from the probe documents."""
    cases = []
    for arm, (probe, extra, arm_sizes, listed) in ARMS.items():
        resolved = resolve(f"probe_{probe}", PROBES / f"{probe}.probe.json", out) if only_arm in (None, "", arm) else None
        if resolved:
            cases += [(size, resolved[0], arm, f"{arm}:{scenario}", extra + flags, tick)
                      for scenario, flags, ticks in listed for size in arm_sizes or sizes for tick in ticks]
    return cases


def build_cases(root, out, sizes, only):
    """Every case: (size, slug, tags, scenario, flags, tick). `--only arm:NAME` is the arms of that name (every arm for `arm:`), any other TEXT the corpus documents whose path has it."""
    arm_only = only[4:] if only and only.startswith("arm:") else None
    corpus = [] if arm_only is not None else corpus_cases(Path(root), out, sizes, only)
    return corpus + (arm_cases(out, sizes, arm_only) if only is None or arm_only is not None else [])


def run_case(job):
    """One harness invocation: (digest or ERR:..., picture path)."""
    harness, inputs, frames, case, root, expected = job
    size, slug, tags, scenario, flags, tick = case
    folder = inputs / slug
    picture = frames / size / slug / f"{scenario.replace(':', '_')}@{tick}.png"
    picture.parent.mkdir(parents=True, exist_ok=True)
    picture.unlink(missing_ok=True)
    width, height = map(int, size.split("x"))
    fill = {"{step}": str(folder / "step.json")}
    args = [POINT.sub(lambda point: f"{round(float(point[1]) * width)}:{round(float(point[2]) * height)}@", fill.get(flag, flag)) for flag in flags]
    command = ["nice", "-n", "10", str(harness), "--doc", str(folder / "doc.json"), "--size", size, *DRAW, "--tick", str(tick), *args, "--out", str(picture)]
    if "{step}" not in flags and (folder / "state.json").read_text() != "{}":
        command += ["--state", str(folder / "state.json")]
    try:
        ran = subprocess.run(command, capture_output=True, text=True, timeout=120, cwd=root, check=False)
    except subprocess.TimeoutExpired:
        return "ERR:timeout", picture
    if ran.returncode or not picture.is_file():
        return f"ERR:exit{ran.returncode}", picture
    if tags in ARMS and any(re.match(r"[WE] \(lumilang\)|render_harness: (?!wrote)", line) for line in ran.stderr.splitlines()):
        return "ERR:warning", picture   # a probe that draws a warning is a probe gone wrong
    digest = hashlib.sha256(picture.read_bytes()).hexdigest()[:16]
    if expected == digest:
        picture.unlink()   # an equal frame is not kept: only the frames that differ are looked at
    else:
        shrink(picture)
    return digest, picture


def chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))


def shrink(picture):
    """The harness writes stored (uncompressed) PNGs, 0.4 MB a frame; a kept frame is written again compressed, its digest already taken."""
    width, height, rows = decode_png(picture.read_bytes())
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    body = zlib.compress(b"".join(b"\0" + bytes(row) for row in rows), 6)
    picture.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", body) + chunk(b"IEND", b""))


def pixels(base, head):
    """(changed pixels, (left, top, right, bottom) of them) between two PNGs; (-1, None) when the sizes differ."""
    width, height, one = decode_png(base.read_bytes())
    other_width, other_height, two = decode_png(head.read_bytes())
    if (width, height) != (other_width, other_height):
        return -1, None
    count, box = 0, None
    for y, (row_one, row_two) in enumerate(zip(one, two)):
        for x in ([] if row_one == row_two else range(width)):
            if row_one[3 * x:3 * x + 3] != row_two[3 * x:3 * x + 3]:
                count += 1
                box = (x, y, x, y) if box is None else (min(box[0], x), box[1], max(box[2], x), y)
    return count, box


def run_all(root, harness, out, rows, jobs, expected=None):
    work = [(harness, out / "inputs", out / "frames", case, root, expected[index] if expected else None) for index, case in enumerate(rows)]
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        return list(pool.map(run_case, work))


def write_rows(out, rows, results):
    lines = ["size\tdocument\ttags\tscenario\ttick\tdigest\tflags"]
    for (size, slug, tags, scenario, flags, tick), (digest, _) in zip(rows, results):
        lines.append("\t".join([size, slug, tags, scenario, str(tick), digest, json.dumps(flags)]))
    (out / "cases.tsv").write_text("\n".join(lines) + "\n")


def read_rows(out):
    rows, digests = [], []
    for line in (out / "cases.tsv").read_text().splitlines()[1:]:
        size, slug, tags, scenario, tick, digest, flags = line.split("\t")
        rows.append((size, slug, tags, scenario, json.loads(flags), int(tick)))
        digests.append(digest)
    return rows, digests


def record(args):
    root, out = Path(args.root).resolve(), Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    rows = build_cases(root, out, args.sizes.split(","), args.only)
    results = run_all(root, Path(args.harness).resolve(), out, rows, args.jobs)
    write_rows(out, rows, results)
    errors = sum(digest.startswith("ERR") for digest, _ in results)
    print(f"ORACLE record: {len(rows)} frames, {len({row[1] for row in rows})} documents, {errors} failed renders -> {out}/cases.tsv")
    return 1 if errors else 0


def per_arm(rows, differing):
    """One line an arm (the corpus is `corpus`): its frames and how many of them differ."""
    total = Counter(case[2] if case[2] in ARMS else "corpus" for case in rows)
    changed = Counter(case[2] if case[2] in ARMS else "corpus" for case in differing)
    return {arm: (count, changed[arm]) for arm, count in total.items()}


def compare(args):
    """Prints every differing frame and each arm's counts; returns the differing cases."""
    root, base = Path(args.root).resolve(), Path(args.base).resolve()
    out = Path(args.out).resolve() if args.out else base.parent / (base.name + "-head")
    (out / "frames").mkdir(parents=True, exist_ok=True)
    if not (out / "inputs").exists():
        (out / "inputs").symlink_to(base / "inputs")   # the head is fed the base's bytes
    rows, digests = read_rows(base)
    results = run_all(root, Path(args.harness).resolve(), out, rows, args.jobs, digests)
    write_rows(out, rows, results)
    lines, differing = [], []
    for case, was, (now, picture) in zip(rows, digests, results):
        if was == now:
            continue
        size, slug, tags, scenario, flags, tick = case
        old = base / "frames" / size / slug / f"{scenario.replace(':', '_')}@{tick}.png"
        count, box = pixels(old, picture) if not now.startswith("ERR") and old.is_file() else (-1, None)
        lines.append(f"DIFF {size} {slug} {scenario}@{tick}ms base={was} head={now} px={count} box={box} [{tags}]")
        differing.append(case)
    print("\n".join(lines))
    for arm, (total, changed) in per_arm(rows, differing).items():
        print(f"ORACLE arm {arm}: {total - changed}/{total} frames equal, {changed} differ")
    print(f"ORACLE compare: {len(rows) - len(differing)}/{len(rows)} frames equal, {len(differing)} differ in {len({case[1] for case in differing})} documents")
    return differing


def selftest(args):
    """Restore control (the same harness twice: 0 differ) and positive control (a mutant harness: the frames it changes are named)."""
    out = Path(args.out).resolve()
    first = argparse.Namespace(root=args.root, harness=args.harness, out=str(out / "a"), sizes=args.sizes, only=args.only, jobs=args.jobs)
    if record(first):
        return 2
    again = argparse.Namespace(root=args.root, harness=args.harness, base=str(out / "a"), out=str(out / "again"), jobs=args.jobs)
    restore = compare(again)
    mutant = argparse.Namespace(root=args.root, harness=args.mutant, base=str(out / "a"), out=str(out / "mutant"), jobs=args.jobs)
    seen = {case[2] for case in compare(mutant)}
    missed = [arm for arm in (args.expect.split(",") if args.expect else []) if arm not in seen]
    named = bool(seen) and not missed
    print(f"ORACLE selftest: restore control {'PASS (0 differ)' if not restore else 'FAIL'}; positive control "
          f"{'PASS (the mutant is named)' if named else 'FAIL (the mutant was not seen' + (' by ' + ','.join(missed) if missed else '') + ')'}")
    return 0 if not restore and named else 1


def listing(args):
    out = Path(args.out).resolve()
    rows = build_cases(Path(args.root).resolve(), out, args.sizes.split(","), args.only)
    print(f"ORACLE list: {len(rows)} frames over {len({row[1] for row in rows})} documents at {args.sizes}")
    for arm, (total, _) in per_arm(rows, []).items():
        print(f"  {arm}: {total} frames")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("list", "record", "compare", "selftest"))
    parser.add_argument("--root", default=str(ROOT), help="the tree whose tracked documents are drawn")
    parser.add_argument("--harness", default=None, help="render_harness (default: ROOT/lumilang/render_harness/build/render_harness)")
    parser.add_argument("--mutant")
    parser.add_argument("--expect", help="selftest: the arms (comma list) a mutant must show")
    parser.add_argument("--out", default=None)
    parser.add_argument("--base")
    parser.add_argument("--sizes", default="480x480,320x240")
    parser.add_argument("--only", default=None, help="corpus documents whose path has TEXT; `arm:NAME` an arm (`arm:` every arm)")
    parser.add_argument("-j", "--jobs", type=int, default=2)
    args = parser.parse_args()
    args.harness = args.harness or str(ROOT / "lumilang" / "render_harness" / "build" / "render_harness")
    if args.command != "compare" and not args.out:
        sys.exit("--out DIR is needed (never /tmp)")
    if args.command == "compare":
        return 1 if compare(args) else 0
    return {"list": listing, "record": record, "selftest": selftest}[args.command](args)


if __name__ == "__main__":
    sys.exit(main())
