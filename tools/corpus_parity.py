#!/usr/bin/env python3
"""corpus_parity - every tracked document drawn by a base and a head render harness, pictures and dumps compared.

    python3 tools/corpus_parity.py --base HARNESS --head HARNESS [--sizes 480x480,320x240] [--shape rect]
                                   [--out DIRECTORY] [--jobs 2] [--only TEXT] [--keep]
    python3 tools/corpus_parity.py selftest      a doctored head harness must be reported, an equal one must not

The documents are the tracked `*.lumi.json` with a root, the firmware's and the engine submodule's (`git ls-files` of
each; the engine's lumilang/ named through the `lumilang` link; research/, vendored and node_modules copies left out; `--only TEXT`: those with TEXT in their path), each with the `.state.json` beside it when there is
one and its `use` inlined as the product sends it (lumilang/libdoc.py), rendered at every size with `--dpi 150 --band 51`, the
`--shape` given (rect unless `round`) and the compiled theme, lumen-dark. Build the
head with `HOST_JOBS=2 python3 lumilang/render_harness/build.py`; build the base the same way in a worktree of the main
commit the head last merged (`git merge-base origin/main HEAD`): an older base turns main's own changes into
differences.

Prints the documents that differ, then per size `PARITY corpus pixels-<size>: <same>/<total>` and `PARITY corpus
dump-<size>: <same>/<total>`. A document neither harness builds (the same exit and last output on both) counts as
the same. DIRECTORY (default /tmp/corpus_parity) keeps both sides' pictures and dumps of every case that differs
(`--keep`: of every case). Exit 1 when a case differs or a render fails, 2 when the measure could not run (no
harness, no document). Lab tool, not a CI step.

A records-only head (`build.py --records 1`, UI-157) draws a document whole from records or refuses it and says why in
its `@@RECORDS` line. A refusal is neither the same nor a difference: per size the reasons are ranked by documents
(and by those with no other reason), `RECORDS corpus <size>: drawn <n>, identical <n>, wrongly <n>, refused <n>`
follows the two PARITY lines, whose totals then count the drawn documents, and DIRECTORY/refused.tsv lists every
refused document with its reasons. A record's dump row carries `record`, which is not compared. Exit 1 on a document
drawn wrongly or a failed render, never on a refusal.
@req UI-156 @req UI-157
"""
import argparse
import collections
import concurrent.futures
import contextlib
import io
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "lumilang"))
import libdoc  # noqa: E402  a `use` of lumilang/lib/ inlined, as every renderer caller does (FMT-5)
FIXED = ["--dpi", "150", "--band", "51"]
SIDES = ("base", "head")
RECORDS_LINE = re.compile(r"^@@RECORDS (\{.*\})$", re.M)


ENGINE = "lumilang-engine"   # the submodule holding the engine's examples; `git ls-files` of the firmware does not enter it


def tracked(root):
    """Every tracked `*.lumi.json` of the firmware and of its engine submodule, as paths under ROOT; exits when the engine is not checked out."""
    def listed(folder):
        return subprocess.run(["git", "-C", str(folder), "ls-files", "*.lumi.json"], capture_output=True, text=True, check=True).stdout.split()
    engine = root / ENGINE
    if not (engine / ".git").exists() or (root / "lumilang").resolve() != (engine / "lumilang").resolve():
        sys.exit(f"corpus_parity: {engine} is not checked out behind the `lumilang` link "
                 f"(git submodule update --init {ENGINE}); without it the corpus has none of the engine's examples")
    # the engine's lumilang/ is reached through the firmware's `lumilang` link, so its names stay those of the bench sets
    return listed(root) + [name if name.startswith("lumilang/") else f"{ENGINE}/{name}" for name in listed(engine)]


def documents(root, only):
    """The tracked documents with a root, outside research/, vendored and node_modules copies."""
    listed = tracked(root)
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


def refusal(output):
    """The reasons a records-only harness refused the document for, as its last @@RECORDS line names them; None when it names none."""
    lines = RECORDS_LINE.findall(output)
    try:
        reasons = json.loads(lines[-1])["reasons"] if lines else []
    except (ValueError, KeyError):
        return None
    return [reason[0] for reason in reasons] or None


def sent_documents(root, names, into):
    """{name: the document as the product sends it (lumilang/libdoc.py)}, resolved once for every size and side: one node
    start per batch, a batch holding each file name once because libdoc writes a document under its own name."""
    alike = collections.defaultdict(list)
    for name in names:
        alike[Path(name).name].append(name)
    sent = {}
    for batch_number in range(max(map(len, alike.values()), default=0)):
        batch = [group[batch_number] for group in alike.values() if len(group) > batch_number]
        folder = into / str(batch_number)
        folder.mkdir(parents=True, exist_ok=True)
        sent.update(zip(batch, libdoc.resolved_paths([root / name for name in batch], folder)))
    return sent


def render(root, harness, name, document, size, shape, stem):
    """One render of `name`, sent as `document`: (picture, dump rows, the error text or None, the reasons of a records-only refusal or None)."""
    picture, dump = Path(f"{stem}.png"), Path(f"{stem}.json")
    for stale in (picture, dump):
        stale.unlink(missing_ok=True)
    state = (root / name).with_name(Path(name).name.replace(".lumi.json", ".state.json"))
    command = [str(harness), "--doc", str(document), "--size", size, "--shape", shape, *FIXED, "--out", str(picture), "--dump", str(dump)]
    if state.is_file():
        command += ["--state", str(state)]
    try:
        ran = subprocess.run(command, capture_output=True, text=True, timeout=120, cwd=root, check=False)
    except subprocess.TimeoutExpired:
        return picture, [], "timeout", None
    if ran.returncode or not picture.is_file():
        said = re.sub(r"^@@RECORDS .*\n", "", ran.stdout + ran.stderr, flags=re.M)   # a records-only head's report line is no part of why a build failed
        return picture, [], f"exit {ran.returncode}: {said[-200:].strip()}", refusal(ran.stderr)
    try:
        rows = json.loads(dump.read_text())["nodes"]
    except (OSError, ValueError, KeyError):
        rows = []
    return picture, rows, None if rows else "no dump rows", None


def pixels(base_picture, head_picture):
    """(differing pixels, their box) of two pictures; -1 when their sizes differ."""
    from PIL import Image, ImageChops   # here, so `documents()` alone needs no Pillow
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
        moved = [key for key in sorted(set(base) | set(head)) if key != "record" and base.get(key) != head.get(key)]
        differing += bool(moved)
        fields.update(moved)
    if len(base_rows) != len(head_rows):
        fields["(row count)"] += 1
    return differing, fields


def built_by_neither(base_error, head_error):
    """The exit both harnesses end on, with the same last output, when neither builds the document, else None."""
    alike = base_error and base_error == head_error and base_error.startswith("exit ")
    return base_error.split(":")[0] if alike else None


def case(job):
    """One document at one size on both sides."""
    root, harnesses, name, document, size, shape, directory, keep = job
    stem = directory / (name.replace("/", "__").replace(".lumi.json", "") + "@" + size)
    base_picture, base_rows, base_error, _ = render(root, harnesses[0], name, document, size, shape, f"{stem}.base")
    head_picture, head_rows, head_error, refused = render(root, harnesses[1], name, document, size, shape, f"{stem}.head")
    failed = "; ".join(f"{side} {error}" for side, error in zip(SIDES, (base_error, head_error)) if error)
    result = {"name": name, "size": size, "error": failed or None, "pixels": -1, "box": None, "dump": 0, "fields": {}, "neither": None,
              "refused": None}
    neither = built_by_neither(base_error, head_error)
    if neither:
        result.update(error=None, neither=neither, pixels=0)
    elif refused and not base_error:
        result.update(error=None, refused=refused)
    elif not failed:
        result["pixels"], result["box"] = pixels(base_picture, head_picture)
        result["dump"], fields = rows_differing(base_rows, head_rows)
        result["fields"] = dict(fields)
    if not keep and not result["error"] and (result["refused"] or (result["pixels"] == 0 and result["dump"] == 0)):
        for side in SIDES:
            for suffix in (".png", ".json"):
                Path(f"{stem}.{side}{suffix}").unlink(missing_ok=True)
    return result


def print_refused(mine):
    """One size's refusals of a records-only head: the reasons, ranked by documents and by those with no other reason."""
    refused = [result["refused"] for result in mine if result["refused"]]
    documents, alone = collections.Counter(), collections.Counter()
    for reasons in refused:
        documents.update(set(reasons))
        if len(set(reasons)) == 1:
            alone[reasons[0]] += 1
    if refused:
        ranked = sorted(documents, key=lambda reason: (-documents[reason], -alone[reason], reason))
        print(f"   REFUSED {len(refused)} documents; reasons (documents, of them with no other): "
              + ", ".join(f"{reason} {documents[reason]} ({alone[reason]})" for reason in ranked))


def print_differing(mine):
    """One size's cases that differ: failures and pictures first, then dump rows and the fields they differ in."""
    print_refused(mine)
    for result in mine:
        if result["neither"]:
            print(f"   NEITHER {result['name']}: no harness builds it ({result['neither']}); counted as the same")
        elif result["error"]:
            print(f"   FAILED {result['name']}: {result['error']}")
        elif result["pixels"] and not result["refused"]:
            detail = f"{result['pixels']} px differ, box {result['box']}" if result["pixels"] > 0 else "picture sizes differ"
            print(f"   PIXELS {result['name']}: {detail}")
    fields = collections.Counter()
    for result in mine:
        fields.update(result["fields"])
        if result["dump"] and not result["error"]:
            print(f"   DUMP   {result['name']}: {result['dump']} rows differ ({' '.join(sorted(result['fields']))})")
    if fields:
        print("   dump fields that differ (rows): " + ", ".join(f"{key} {count}" for key, count in fields.most_common()))


def print_records(drawn, refused, size):
    """A records-only head's line: of the documents it drew, those identical and those drawn wrongly, and how many it refused."""
    built = [result for result in drawn if not result["neither"] and not result["error"]]
    identical = sum(1 for result in built if result["pixels"] == 0)
    print(f"RECORDS corpus {size}: drawn {len(built)}, identical {identical}, wrongly {len(built) - identical}, refused {refused}")


def print_totals(mine, size):
    """The lines a caller reads; whether every case of the size that was drawn is the same. With a records-only head the totals are the documents it did not refuse."""
    drawn = [result for result in mine if not result["refused"]]
    same = sum(1 for result in drawn if not result["error"] and result["pixels"] == 0)
    dump = sum(1 for result in drawn if not result["error"] and result["dump"] == 0)
    print(f"PARITY corpus pixels-{size}: {same}/{len(drawn)}")
    print(f"PARITY corpus dump-{size}: {dump}/{len(drawn)}")
    if len(drawn) < len(mine):
        print_records(drawn, len(mine) - len(drawn), size)
    return same == len(drawn) and dump == len(drawn)


def could_not_run(message):
    """The measure could not run: say why and exit 2, never the 1 of a difference."""
    print(f"corpus_parity: {message}", file=sys.stderr)
    sys.exit(2)


def compare(root, harnesses, options):
    """Render the corpus of ROOT on both harnesses and print the comparison; whether every case is the same."""
    directory = Path(options.out).resolve()
    directory.mkdir(parents=True, exist_ok=True)
    names, sizes = documents(root, options.only), options.sizes.split(",")
    if not names:
        could_not_run("no tracked document to draw")
    sent = sent_documents(root, names, directory / "sent")
    jobs = [(root, harnesses, name, sent[name], size, options.shape, directory, options.keep) for size in sizes for name in names]
    with concurrent.futures.ThreadPoolExecutor(max_workers=options.jobs) as pool:
        results = list(pool.map(case, jobs))
    same = []
    for size in sizes:
        mine = [result for result in results if result["size"] == size]
        print(f"== {size}: {len(mine)} documents")
        print_differing(mine)
        same.append(print_totals(mine, size))
    refused = [f"{result['name']}\t{result['size']}\t{' '.join(result['refused'])}\n" for result in results if result["refused"]]
    if refused:
        (directory / "refused.tsv").write_text("".join(refused))
    return all(same)


FAKE_HARNESS = '''#!/usr/bin/env python3
import json, sys
from PIL import Image
arguments = sys.argv[1:]
document, head = arguments[arguments.index("--doc") + 1], "{side}" == "head"
if "NEITHER" in document or ("FAILS" in document and head) or ("STATE" in document and "--state" not in arguments):
    sys.exit("cannot build")
if "REFUSED" in document and head:
    sys.exit('@@RECORDS {{"refused":1,"reasons":[["kind:scale",2],["key:cache",1]]}}')
picture = Image.new("RGB", (8, 8), (10, 20, 30))
rows = [{{"id": "root", "x": 0}}]
if "PIXEL" in document and head:
    picture.putpixel((2, 3), (11, 20, 30))
if "DUMP" in document and head:
    rows[0]["x"] = 1
picture.save(arguments[arguments.index("--out") + 1])
if not ("NOROWS" in document and head):
    json.dump({{"nodes": rows}}, open(arguments[arguments.index("--dump") + 1], "w"))
'''
DOCTORED_REPORT = """== 8x8: 8 documents
   REFUSED 1 documents; reasons (documents, of them with no other): key:cache 1 (0), kind:scale 1 (0)
   FAILED FAILS.lumi.json: head exit 1: cannot build
   NEITHER NEITHER.lumi.json: no harness builds it (exit 1); counted as the same
   FAILED NOROWS.lumi.json: head no dump rows
   PIXELS PIXEL.lumi.json: 1 px differ, box (2, 3, 3, 4)
   DUMP   DUMP.lumi.json: 1 rows differ (x)
   dump fields that differ (rows): x 1
PARITY corpus pixels-8x8: 4/7
PARITY corpus dump-8x8: 4/7
RECORDS corpus 8x8: drawn 4, identical 3, wrongly 1, refused 1
"""


def selftest():
    """A tracked fixture corpus and two fake harnesses: equal ones pass, a doctored head gives DOCTORED_REPORT."""
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch) / "repo"
        root.mkdir()
        for name in ("SAME", "PIXEL", "DUMP", "FAILS", "NOROWS", "NEITHER", "STATE", "REFUSED"):
            (root / f"{name}.lumi.json").write_text('{"root": {}}')
        (root / "NOROOT.lumi.json").write_text("{}")
        (root / "STATE.state.json").write_text("{}")
        subprocess.run(["git", "-C", str(root), "init", "-q"], check=True)
        subprocess.run(["git", "-C", str(root), "add", "."], check=True)
        harnesses = []
        for side in SIDES:
            path = Path(scratch) / f"harness-{side}"
            path.write_text(FAKE_HARNESS.format(side=side))
            path.chmod(0o755)
            harnesses.append(path)
        options = argparse.Namespace(out=str(Path(scratch) / "out"), sizes="8x8", shape="rect", jobs=2, only=None, keep=False)
        equal = compare(root, (harnesses[0], harnesses[0]), options)
        with contextlib.redirect_stdout(io.StringIO()) as report:
            doctored = compare(root, harnesses, options)
    print(report.getvalue(), end="")
    assert equal, "equal harnesses were reported as different"
    assert not doctored and report.getvalue() == DOCTORED_REPORT, "a doctored head was not reported as DOCTORED_REPORT has it"
    unalike = (("exit 1: one", "exit 1: other"), ("timeout", "timeout"), ("no dump rows", "no dump rows"))
    assert not any(built_by_neither(*errors) for errors in unalike), "two failures that are no shared answer counted as the same"
    print("selftest ok: equal harnesses pass; a pixel, a dump row, a failed render, a missing dump and a refusal are each reported")


def arguments():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", nargs="?", choices=["selftest"])
    parser.add_argument("--base", help="render harness built from the main commit the head last merged")
    parser.add_argument("--head", help="render harness built from the tree under test")
    parser.add_argument("--sizes", default="480x480,320x240")
    parser.add_argument("--shape", default="rect", choices=["rect", "round"], help="the panel's shape at every size")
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
            could_not_run(f"--base and --head must name render harnesses (HOST_JOBS=2 python3 lumilang/render_harness/build.py), not {path}")
    sys.exit(0 if compare(ROOT, (Path(options.base).resolve(), Path(options.head).resolve()), options) else 1)


if __name__ == "__main__":
    main()
