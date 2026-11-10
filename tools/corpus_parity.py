#!/usr/bin/env python3
"""corpus_parity - every tracked document drawn by a base and a head render harness, pictures and dumps compared.

    python3 tools/corpus_parity.py --base HARNESS --head HARNESS [--sizes 480x480,320x240] [--out DIRECTORY]
                                   [--jobs 2] [--only TEXT] [--keep]
    python3 tools/corpus_parity.py selftest      a doctored head harness must be reported, an equal one must not

The documents are the tracked `*.lumi.json` with a root (`git ls-files`; research/, vendored and node_modules
copies left out), each with the `.state.json` beside it when there is one, rendered at every size with
`--dpi 150 --shape rect --band 51` and the compiled theme. Build the head with `HOST_JOBS=2 python3
lumilang/render_harness/build.py`; build the base the same way in a worktree of the commit the head branched from.

Prints the documents that differ, then per size `PARITY corpus pixels-<size>: <same>/<total>` and `PARITY corpus
dump-<size>: <same>/<total>`. A document no harness builds (the same exit on both) counts as the same. DIRECTORY
(default /tmp/corpus_parity) keeps both sides' pictures and dumps of every case that differs (`--keep`: of every
case). Exit 1 when a case differs or a render fails, 2 when the measure could not run. Lab tool, not a CI step.
@req UI-156
"""
import argparse
import collections
import concurrent.futures
import json
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image, ImageChops

ROOT = Path(__file__).resolve().parents[1]
FIXED = ["--dpi", "150", "--shape", "rect", "--band", "51"]
SIDES = ("base", "head")


def documents(root, only):
    """The tracked documents with a root, as research/lv-obj-poc/corpus_keys.py picks them."""
    listed = subprocess.run(["git", "-C", str(root), "ls-files", "*.lumi.json"], capture_output=True, text=True, check=True).stdout.split()
    picked = []
    for name in listed:
        if name.startswith("research/") or "/vendor" in name or "node_modules" in name or (only and only not in name):
            continue
        try:
            document = json.loads((root / name).read_text())
        except (OSError, ValueError):
            continue
        if isinstance(document, dict) and "root" in document:
            picked.append(name)
    return picked


def render(root, harness, name, size, stem):
    """One render: (picture, dump rows, the error text or None)."""
    picture, dump = Path(f"{stem}.png"), Path(f"{stem}.json")
    for stale in (picture, dump):
        stale.unlink(missing_ok=True)
    state = (root / name).with_name(Path(name).name.replace(".lumi.json", ".state.json"))
    command = [str(harness), "--doc", str(root / name), "--size", size, *FIXED, "--out", str(picture), "--dump", str(dump)]
    if state.is_file():
        command += ["--state", str(state)]
    try:
        ran = subprocess.run(command, capture_output=True, text=True, timeout=120, cwd=root, check=False)
    except subprocess.TimeoutExpired:
        return picture, [], "timeout"
    if ran.returncode or not picture.is_file():
        return picture, [], f"exit {ran.returncode}: {(ran.stdout + ran.stderr)[-200:].strip()}"
    try:
        rows = json.loads(dump.read_text())["nodes"]
    except (OSError, ValueError, KeyError):
        rows = []
    return picture, rows, None


def pixels(base_picture, head_picture):
    """(differing pixels, their box) of two pictures; -1 when their sizes differ."""
    base, head = Image.open(base_picture).convert("RGB"), Image.open(head_picture).convert("RGB")
    if base.size != head.size:
        return -1, None
    difference = ImageChops.difference(base, head)
    same = difference.point(lambda step: 255 if step else 0).convert("L").histogram()[0]
    return base.size[0] * base.size[1] - same, difference.getbbox()


def rows_differing(base_rows, head_rows):
    """How many dump rows differ, and the fields that do: the rows are in one order on both sides."""
    fields = collections.Counter()
    differing = abs(len(base_rows) - len(head_rows))
    for base, head in zip(base_rows, head_rows):
        moved = [key for key in sorted(set(base) | set(head)) if base.get(key) != head.get(key)]
        differing += bool(moved)
        fields.update(moved)
    if len(base_rows) != len(head_rows):
        fields["(row count)"] += 1
    return differing, fields


def built_by_neither(base_error, head_error):
    """The exit both sides ended on when neither builds the document, else None."""
    if not (base_error and head_error):
        return None
    base_exit, head_exit = base_error.split(":")[0], head_error.split(":")[0]
    return base_exit if base_exit == head_exit != "timeout" else None


def case(job):
    """One document at one size on both sides."""
    root, harnesses, name, size, directory, keep = job
    stem = directory / "work" / (name.replace("/", "__").replace(".lumi.json", "") + "@" + size)
    base_picture, base_rows, base_error = render(root, harnesses[0], name, size, f"{stem}.base")
    head_picture, head_rows, head_error = render(root, harnesses[1], name, size, f"{stem}.head")
    result = {"name": name, "size": size, "error": base_error or head_error, "pixels": -1, "box": None, "dump": 0, "fields": {}, "neither": None}
    neither = built_by_neither(base_error, head_error)
    if neither:
        result.update(error=None, neither=neither, pixels=0)
    elif not result["error"]:
        result["pixels"], result["box"] = pixels(base_picture, head_picture)
        result["dump"], fields = rows_differing(base_rows, head_rows)
        result["fields"] = dict(fields)
    if not keep and not result["error"] and result["pixels"] == 0 and result["dump"] == 0:
        for side in SIDES:
            for suffix in (".png", ".json"):
                Path(f"{stem}.{side}{suffix}").unlink(missing_ok=True)
    return result


def print_differing(mine):
    """One size's cases that differ: failures and pictures first, then dump rows and the fields they differ in."""
    for result in mine:
        if result["neither"]:
            print(f"   NEITHER {result['name']}: no harness builds it ({result['neither']}); counted as the same")
        elif result["error"]:
            print(f"   FAILED {result['name']}: {result['error']}")
        elif result["pixels"]:
            detail = f"{result['pixels']} px differ, box {result['box']}" if result["pixels"] > 0 else "picture sizes differ"
            print(f"   PIXELS {result['name']}: {detail}")
    fields = collections.Counter()
    for result in mine:
        fields.update(result["fields"])
        if result["dump"] and not result["error"]:
            print(f"   DUMP   {result['name']}: {result['dump']} rows differ ({' '.join(sorted(result['fields']))})")
    if fields:
        print("   dump fields that differ (rows): " + ", ".join(f"{key} {count}" for key, count in fields.most_common()))


def print_totals(mine, size):
    """The two lines a caller reads; whether every case of the size is the same. A 'refused' category (B02) counts here."""
    same = sum(1 for result in mine if not result["error"] and result["pixels"] == 0)
    dump = sum(1 for result in mine if not result["error"] and result["dump"] == 0)
    print(f"PARITY corpus pixels-{size}: {same}/{len(mine)}")
    print(f"PARITY corpus dump-{size}: {dump}/{len(mine)}")
    return same == len(mine) and dump == len(mine)


def compare(root, harnesses, options):
    """Render the corpus of ROOT on both harnesses and print the comparison: (every case the same, the results)."""
    directory = Path(options.out).resolve()
    (directory / "work").mkdir(parents=True, exist_ok=True)
    names, sizes = documents(root, options.only), options.sizes.split(",")
    jobs = [(root, harnesses, name, size, directory, options.keep) for size in sizes for name in names]
    with concurrent.futures.ThreadPoolExecutor(max_workers=options.jobs) as pool:
        results = list(pool.map(case, jobs))
    same = []
    for size in sizes:
        mine = [result for result in results if result["size"] == size]
        print(f"== {size}: {len(mine)} documents")
        print_differing(mine)
        same.append(print_totals(mine, size))
    return all(same), results


FAKE_HARNESS = '''#!/usr/bin/env python3
import json, sys
from PIL import Image
arguments = sys.argv[1:]
document = arguments[arguments.index("--doc") + 1]
if "FAILS" in document and "{side}" == "head":
    sys.exit(3)
picture = Image.new("RGB", (8, 8), (10, 20, 30))
rows = [{{"id": "root", "x": 0}}]
if "PIXEL" in document and "{side}" == "head":
    picture.putpixel((2, 3), (11, 20, 30))
if "DUMP" in document and "{side}" == "head":
    rows[0]["x"] = 1
picture.save(arguments[arguments.index("--out") + 1])
json.dump({{"nodes": rows}}, open(arguments[arguments.index("--dump") + 1], "w"))
'''


def selftest():
    """A tracked fixture corpus and two fake harnesses: equal ones pass, a doctored head is reported on each measure."""
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch) / "repo"
        root.mkdir()
        corpus = {"SAME.lumi.json": {"root": {}}, "PIXEL.lumi.json": {"root": {}}, "DUMP.lumi.json": {"root": {}},
                  "FAILS.lumi.json": {"root": {}}, "NOROOT.lumi.json": {}}
        for name, document in corpus.items():
            (root / name).write_text(json.dumps(document))
        subprocess.run(["git", "-C", str(root), "init", "-q"], check=True)
        subprocess.run(["git", "-C", str(root), "add", "."], check=True)
        harnesses = []
        for side in SIDES:
            path = Path(scratch) / f"harness-{side}"
            path.write_text(FAKE_HARNESS.format(side=side))
            path.chmod(0o755)
            harnesses.append(path)
        options = argparse.Namespace(out=str(Path(scratch) / "out"), sizes="8x8", jobs=2, only=None, keep=False)
        equal, _ = compare(root, (harnesses[0], harnesses[0]), options)
        doctored, results = compare(root, harnesses, options)
    assert equal, "equal harnesses were reported as different"
    reported = {result["name"] for result in results if result["error"] or result["pixels"] or result["dump"]}
    assert not doctored and reported == {"PIXEL.lumi.json", "DUMP.lumi.json", "FAILS.lumi.json"}, f"a doctored head reported {reported}"
    print("selftest ok: equal harnesses pass; a pixel, a dump row and a failed render are each reported")


def arguments():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", nargs="?", choices=["selftest"])
    parser.add_argument("--base", help="render harness built from the commit the head branched from")
    parser.add_argument("--head", help="render harness built from the tree under test")
    parser.add_argument("--sizes", default="480x480,320x240")
    parser.add_argument("--out", default="/tmp/corpus_parity")
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--only")
    parser.add_argument("--keep", action="store_true")
    return parser.parse_args()


def main():
    options = arguments()
    if options.command == "selftest":
        selftest()
        return
    for path in (options.base, options.head):
        if not path or not Path(path).is_file():
            print(f"corpus_parity: --base and --head must name render harnesses (HOST_JOBS=2 python3 lumilang/render_harness/build.py), not {path}", file=sys.stderr)
            sys.exit(2)
    same, _ = compare(ROOT, (Path(options.base).resolve(), Path(options.head).resolve()), options)
    sys.exit(0 if same else 1)


if __name__ == "__main__":
    main()
