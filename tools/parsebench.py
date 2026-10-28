#!/usr/bin/env python3
"""parsebench - what the panel's document parse costs: retired instructions on the QEMU esp32c3, callgrind on the host.

    parsebench.py corpus OUT                 every example document minified, its states, one-key messages, lookup streams
    parsebench.py run CORPUS OUT.json [--tier c3] [--reps 5] [--only SUBSTR] [--lookups]
    parsebench.py compare BEFORE.json AFTER.json     per size class, the instructions before and after, in frames
    parsebench.py host CORPUS [--top 25]     flat profile of one host parse of every document (callgrind, -Os)

`run` builds the bench image of this tree once (plugc, the launcher set with tools/parsebench/parse_bench.c) and boots it
once per bundle of the flash window: each document goes through plug_doc's begin/feed/end in 640 B pieces (the device's
path), through luminode_parse whole, and through the fingerprint and an empty per-byte call alone, each the minimum of --reps
runs of `minstret` under `-icount shift=3,sleep=off`. --lookups also counts lumilang_key_id and lumilang_classify over the key and
string streams of the corpus. Counts, not time: 1 frame = 2.5 M instructions (C3, 160 MHz, 30 fps). `host` compiles
tools/parsebench/parse_host.c with the parser's own sources at -Os and runs callgrind over ph_parse's twin, parse_once.

@req MEA-3
"""
import argparse
import collections
import glob
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(os.environ.get("ROOT", Path(__file__).resolve().parent.parent))
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "lumilang"))
import lumilangcompare  # noqa: E402  its QEMU command, lock and image conventions
import libdoc  # noqa: E402  a `use` of lumilang/lib/ inlined, as every renderer caller does (FMT-5)

BENCH = ROOT / "tools" / "parsebench" / "parse_bench.c"
WRAP = ROOT / "tools" / "parsebench" / "wrap"
HOST = ROOT / "tools" / "parsebench" / "parse_host.c"
WORDS = ROOT / "lumilang" / "engine" / "generated" / "lumilang_words.c"
BOOT_BYTES = 0x180000 - 0x10000   # the bench reads at most 0x180000 from flash
FRAME = 2_500_000
CLASSES = (("tiny<2K", 0), ("small<8K", 2000), ("med<32K", 8000), ("large>=32K", 32000))
ONE_KEY = (("time", '{"time":"12:00:01"}'), ("number", '{"e.pv_power":2.5}'), ("int", '{"sec_n":55}'),
           ("toggle", '{"ml.on":1}'), ("text", '{"title":"Living room"}'))
STREAM_CAP = 4000   # keys, or strings, a lookup stream holds per size class


def size_class(size):
    return [name for name, floor in CLASSES if size >= floor][-1]


def minified(text):
    return json.dumps(json.loads(text), separators=(",", ":"), ensure_ascii=False)


# ---------------------------------------------------------------- the corpus

def known_words():
    """Every word the generated lookup table holds: the keys and the values the schema names."""
    text = WORDS.read_text()
    pool = text[text.index("lumilang_word_pool[] ="):]
    pool = pool[:pool.index(";")]
    return set(re.findall(r'"([^"\\]*)\\0"', pool)) | {"$", "_"}


def walk(node, key, keys, strings):
    """Every member name, and every string value with the nearest enclosing member name (an array inherits it)."""
    if isinstance(node, dict):
        for name, value in node.items():
            keys.append(name)
            walk(value, name, keys, strings)
    elif isinstance(node, list):
        for value in node:
            walk(value, key, keys, strings)
    elif isinstance(node, str) and key is not None:
        strings.append((key, node))


def stream_of(items, encode):
    step = max(1, len(items) // STREAM_CAP)
    return [encode(item) for item in items[::step][:STREAM_CAP]]


def key_bytes(name):
    raw = name.encode()
    return bytes([len(raw)]) + raw


def string_bytes(pair):
    key, value = pair[0].encode(), pair[1].encode()
    return bytes([len(key)]) + key + len(value).to_bytes(2, "little") + value


def lookup_streams(documents, states):
    """[kind, name, count, hex payload]: per size class the keys and strings of the documents; the keys of every state."""
    words = known_words()
    keys_of, strings_of, state_keys = collections.defaultdict(list), collections.defaultdict(list), []
    for size, tree in documents:
        keys, strings = [], []
        walk(tree, None, keys, strings)
        keys_of[size_class(size)] += keys
        strings_of[size_class(size)] += strings
    for tree in states:
        walk(tree, None, state_keys, [])
    streams = []
    for name, _ in CLASSES:
        short = [key for key in keys_of[name] if len(key.encode()) < 256 and "\\" not in key]
        payload = stream_of(short, key_bytes)
        streams.append(["keys", name, len(payload), b"".join(payload).hex()])
        pairs = [pair for pair in strings_of[name] if len(pair[0].encode()) < 256 and len(pair[1].encode()) < 60000]
        payload = stream_of(pairs, string_bytes)
        streams.append(["values", name, len(payload), b"".join(payload).hex()])
    misses = [key for name, _ in CLASSES for key in keys_of[name] if key not in words and len(key.encode()) < 256]
    for label, pool in (("state", state_keys), ("miss", misses)):
        payload = stream_of(pool, key_bytes)
        streams.append(["keys", label, len(payload), b"".join(payload).hex()])
    return streams


def write_corpus(args):
    out = Path(args.out)
    for sub in ("docs", "states", "onekey", "tmp"):
        (out / sub).mkdir(parents=True, exist_ok=True)
    sources = [path for path in sorted((ROOT / "lumilang" / "examples").glob("*/*.lumi.json")) if not path.name.startswith("_")]
    resolved = libdoc.resolved_paths(sources, out / "tmp")
    rows, documents, states = [], [], []
    for source, path in zip(sources, resolved):
        name = f"{source.parent.name}__{source.name[:-len('.lumi.json')]}"
        text = minified(Path(path).read_text())
        (out / "docs" / f"{name}.json").write_text(text)
        rows.append(("doc", name, len(text), f"docs/{name}.json"))
        documents.append((len(text), json.loads(text)))
    for source in sorted((ROOT / "lumilang" / "examples").glob("*/*.state.json")):
        name = f"{source.parent.name}__{source.name[:-len('.state.json')]}"
        text = minified(source.read_text())
        (out / "states" / f"{name}.json").write_text(text)
        rows.append(("state", name, len(text), f"states/{name}.json"))
        states.append(json.loads(text))
    for name, text in ONE_KEY:
        (out / "onekey" / f"{name}.json").write_text(text)
        rows.append(("onekey", name, len(text), f"onekey/{name}.json"))
    (out / "manifest.tsv").write_text("".join("\t".join(map(str, row)) + "\n" for row in rows))
    (out / "lookups.json").write_text(json.dumps(lookup_streams(documents, states)))
    print(f"{len(documents)} documents, {len(states)} states, {len(ONE_KEY)} one-key messages in {out}")


def load_corpus(path):
    rows = [line.rstrip("\n").split("\t") for line in open(Path(path) / "manifest.tsv")]
    return [(row[0], row[1], int(row[2]), Path(path) / row[3]) for row in rows]


# ---------------------------------------------------------------- the QEMU bench

def build_image(tier):
    target = lumilangcompare.TARGETS[tier]
    environment = dict(os.environ, PANEL_DEBUG_MODULES=str(BENCH.relative_to(ROOT)), PLUG_DEBUG_COMPONENTS=str(WRAP.relative_to(ROOT)),
                       CCACHE_DISABLE="1", CMAKE_BUILD_PARALLEL_LEVEL="4", IDF_PY_BUILD_JOBS="4", MAKEFLAGS="-j4", **target["env"])
    done = subprocess.run([sys.executable, str(ROOT / "plugin" / "plugc.py"), "--target", target["chip"], "build", "launcher",
                           "--name", "parsebench"], env=environment, cwd=ROOT, capture_output=True, text=True)
    if done.returncode:
        raise SystemExit(f"the {tier} bench image did not build:\n{(done.stdout + done.stderr)[-1800:]}")
    image = ROOT / "panel" / "sets" / target["chip"] / "parsebench" / "build" / "flash_image.bin"
    if not image.exists():
        raise SystemExit(f"{image} was not written by the build")
    return image


def field(text):
    return text.encode() + b"\0"


def bundle(repeats, entries):
    """entries: ('doc', name, text) | ('keys'|'values', name, count, payload bytes); a length word, then NUL-terminated fields."""
    parts = [field("PB1"), field(f"reps={repeats} entries={len(entries)}")]
    for entry in entries:
        if entry[0] == "doc":
            parts += [field("doc"), field(entry[1]), field("0"), field(entry[2])]
        else:
            parts += [field(entry[0]), field(entry[1]), field(str(entry[2])), field(str(len(entry[3]))), entry[3] + b"\0"]
    body = b"".join(parts)
    return struct.pack("<I", len(body)) + body


def boots(entries):
    """Entries packed, in order, into bundles that fit the flash window."""
    groups, group, used = [], [], 0
    for entry in entries:
        size = len(entry[2]) if entry[0] == "doc" else len(entry[3])
        if group and used + size > BOOT_BYTES:
            groups.append(group)
            group, used = [], 0
        group.append(entry)
        used += size + 64
    return groups + ([group] if group else [])


def boot(tier, image, payload, timeout):
    """The console of one boot of `image` with `payload` in raw flash past the table, until DONE or the deadline."""
    target = lumilangcompare.TARGETS[tier]
    data = bytearray(image.read_bytes())
    data[target["offset"]:target["offset"] + len(payload)] = payload
    with tempfile.TemporaryDirectory(prefix="parsebench-qemu-") as temporary:
        flash, log = Path(temporary) / "flash.bin", Path(temporary) / "console.txt"
        flash.write_bytes(data)
        with lumilangcompare.qemu_lock(), open(log, "wb") as out:
            process = subprocess.Popen(lumilangcompare.qemu_command(tier, flash), stdout=out, stderr=subprocess.STDOUT, stdin=subprocess.PIPE)
            deadline, done_at = time.time() + timeout, None
            while process.poll() is None:
                now = time.time()
                if done_at is None and "@@PB DONE" in log.read_text(errors="replace"):
                    done_at = now
                if now > deadline or (done_at and now > done_at + 5):
                    process.stdin.write(b"\x01x")
                    process.stdin.flush()
                    process.wait(timeout=15)
                    break
                time.sleep(1)
        return log.read_text(errors="replace")


def read_console(text):
    rows = {"DOC": [], "KEYS": [], "VALUES": []}
    for kind, body in re.findall(r"^@@PB (\w+) (\{.*\})$", text, re.M):
        data = json.loads(body)
        if kind == "FATAL":
            raise SystemExit(f"the bench refused: {data.get('why')}")
        if kind in rows:
            rows[kind].append(data)
    if "@@PB DONE" not in text:
        crash = re.search(r"(Guru Meditation.*|abort\(\).*|assert failed.*)", text)
        raise SystemExit("the bench did not finish" + (f": {crash[1]}" if crash else f"; console tail:\n{text[-600:]}"))
    return rows


def run_bench(args):
    corpus = [row for row in load_corpus(args.corpus) if row[0] == "doc" and args.only in row[1]]
    entries = [("doc", name, path.read_text()) for _, name, _, path in sorted(corpus, key=lambda row: row[2])]
    if args.lookups:
        for kind, name, count, payload in json.load(open(Path(args.corpus) / "lookups.json")):
            entries.append((kind, name, count, bytes.fromhex(payload)))
    image = build_image(args.tier)
    result = {"tier": args.tier, "reps": args.reps, "docs": [], "keys": [], "values": []}
    for group in boots(entries):
        rows = read_console(boot(args.tier, image, bundle(args.reps, group), 3600))
        result["docs"] += rows["DOC"]
        result["keys"] += rows["KEYS"]
        result["values"] += rows["VALUES"]
        print(f"boot: {len(rows['DOC'])} documents, {len(rows['KEYS'])} key streams, {len(rows['VALUES'])} value streams", flush=True)
    Path(args.out).write_text(json.dumps(result, indent=1))


def compare_runs(args):
    before = {document["name"]: document for document in json.load(open(args.before))["docs"]}
    after = {document["name"]: document for document in json.load(open(args.after))["docs"]}
    totals = collections.defaultdict(lambda: [0, 0, 0, 0])
    for name, old in before.items():
        new = after.get(name)
        if not new or old["why"] != "ok" or new["why"] != "ok":
            continue
        if (old["nodes"], old["pool"]) != (new["nodes"], new["pool"]):
            print(f"THE TREE DIFFERS: {name}")
        for label in (size_class(old["len"]), "ALL"):
            total = totals[label]
            total[0] += 1
            total[1] += old["len"]
            total[2] += old["stream"]
            total[3] += new["stream"]
    print(f"{'class':12}{'docs':>5}{'bytes':>10}{'before M':>10}{'after M':>9}{'delta':>8}{'frames saved':>13}{'i/B before':>11}{'after':>7}")
    for label in [name for name, _ in CLASSES] + ["ALL"]:
        count, size, old, new = totals[label]
        if count:
            print(f"{label:12}{count:>5}{size:>10}{old / 1e6:>10.2f}{new / 1e6:>9.2f}{100 * (new - old) / old:>7.2f}%"
                  f"{(old - new) / FRAME:>13.1f}{old / size:>11.1f}{new / size:>7.1f}")


# ---------------------------------------------------------------- the host profile

def profile_host(args):
    """Flat self-cost profile of one host parse of every document of CORPUS, the parser as the panel compiles it."""
    lwjson = glob.glob(os.path.expanduser("~/.cache/fetchdep/lwjson-*/lwjson/src/include")) + glob.glob("/root/.cache/fetchdep/lwjson-*/lwjson/src/include")
    if not lwjson:
        raise SystemExit("lwjson is not fetched: run python3 plugin/host/harness.py first")
    engine, panel = ROOT / "lumilang" / "engine", ROOT / "panel"
    with tempfile.TemporaryDirectory(prefix="parsebench-host-") as temporary:
        binary, profile = Path(temporary) / "parse_host", Path(temporary) / "callgrind.out"
        compile_command = ["cc", "-Os", "-g", "-I", str(panel / "main"), "-I", str(panel / "components" / "plug" / "include"),
                           "-I", str(ROOT / "lumilang" / "include"), "-I", str(engine), "-I", str(engine / "generated"),
                           "-I", str(ROOT / "plugin" / "host" / "shim"), "-I", lwjson[0], "-o", str(binary), str(HOST),
                           str(panel / "main" / "plug_doc.c"), str(engine / "luminode.c"), str(engine / "luminode_merge.c"),
                           str(engine / "generated" / "lumilang_words.c"), str(engine / "generated" / "lumilang_value.c"),
                           str(ROOT / "lumilang" / "ports" / "host" / "lumilang_port_host.c")]
        subprocess.run(compile_command, check=True)
        documents = [str(path) for kind, _, _, path in load_corpus(args.corpus) if kind == "doc"]
        run = subprocess.run(["valgrind", "--tool=callgrind", f"--callgrind-out-file={profile}", "--toggle-collect=parse_once", str(binary), *documents],
                             capture_output=True, text=True, check=True)
        total = int(re.search(r"Collected : (\d+)", run.stderr)[1])
        report = subprocess.run(["callgrind_annotate", "--tree=none", "--auto=no", "--threshold=100", str(profile)], capture_output=True,
                                text=True, check=True).stdout
    functions = collections.Counter()
    for line in report.splitlines():
        found = re.match(r"^\s*([\d,]+) \(\s*[\d.]+%\)\s+(.*)$", line)
        if found and "PROGRAM TOTALS" not in found[2]:
            functions[found[2].split("[")[0].strip().split(":")[-1].split(".")[0]] += int(found[1].replace(",", ""))
    print(f"{len(documents)} documents, {total:,} Ir in the parse")
    for name, count in functions.most_common(args.top):
        print(f"{100 * count / total:5.1f}%  {count:>12,}  {name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="cmd", required=True)
    corpus = sub.add_parser("corpus")
    corpus.add_argument("out")
    run = sub.add_parser("run")
    run.add_argument("corpus")
    run.add_argument("out")
    run.add_argument("--tier", default="c3")
    run.add_argument("--reps", type=int, default=5)
    run.add_argument("--only", default="")
    run.add_argument("--lookups", action="store_true")
    compare = sub.add_parser("compare")
    compare.add_argument("before")
    compare.add_argument("after")
    host = sub.add_parser("host")
    host.add_argument("corpus")
    host.add_argument("--top", type=int, default=25)
    args = parser.parse_args()
    {"corpus": write_corpus, "run": run_bench, "compare": compare_runs, "host": profile_host}[args.cmd](args)


if __name__ == "__main__":
    main()
