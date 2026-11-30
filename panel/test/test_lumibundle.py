#!/usr/bin/env python3
"""Build and run test_lumibundle.c: lumilang/engine/lumibundle.c reads what tools/lumilangpack writes, and refuses what it refuses.

    python3 panel/test/test_lumibundle.py          build under ASan and UBSan, and run
    python3 panel/test/test_lumibundle.py --keep   keep the corpus and the binary, and say where

The corpus is bundles of three examples, a signed one with a picture, and mutations of two of them: every truncation
up to the trailer and at a stride past it, every byte of the header, index and names flipped two ways, each flip
also with its digest written again (so the structure checks are reached, not only the digest), and flipped data
bytes (an entry that is not its sha256). The C reader's verdict on each file, opening and then reading every entry,
must be the Python reader's (tools/lumilangpack/lumibundle.py), and the sanitizers must stay quiet. A changed stored byte
must be refused before the inflater runs, and a wrong decoded length after it. Every tracked corpus document, raw
deflated, and every store app's bundle must decode in C to the bytes packed. @req FMT-14 @req SEC-2 @req SEC-21
"""
import argparse
import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
for where in ("plugin", "plugin/host", "tools/lumilangpack", "tools"):
    sys.path.insert(0, str(ROOT / where))
import corpus_parity  # noqa: E402  - the tracked corpus documents
import lumilangpack  # noqa: E402
import harness  # noqa: E402  - its CC
import plugc  # noqa: E402
from lumibundle import HEADER, MAX_ENTRIES, BundleError, Entry, decode, pack, parse  # noqa: E402

HERE = ROOT / "panel" / "test"

SOURCES = [HERE / "test_lumibundle.c", ROOT / "lumilang" / "engine" / "lumibundle.c", ROOT / "lumilang" / "ports" / "host" / "lumibundle_host.c"]
FLAGS = ["-Wall", "-Wextra", "-Werror", "-O1", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
         "-fno-sanitize-recover=all", f"-I{ROOT / 'lumilang' / 'include'}"]
EXAMPLES = ["thermostat/thermostat", "ha_concepts/ha_concepts-glass-nowplaying", "torture_home/torture_home"]
SIG_ALG, SIG = 7, bytes([0xA5]) * 64


def known() -> tuple[bytes, str]:
    """A signed bundle with a document, a state and one picture stored raw, and the picture's `sha256:` name."""
    picture = bytes([0x19, 0x12, 0, 0]) + bytes(range(256)) * 3   # an LVGL header's first bytes, then pixels
    sha = hashlib.sha256(picture).hexdigest()
    doc = {"lumilang": 1, "id": "known", "root": {"type": "image", "src": f"sha256:{sha}", "alt": "x"}}
    entries = [Entry("main.lumi.json", "document", json.dumps(doc).encode(), "deflate"),
               Entry("state/default.json", "state", b'{"t": 21}'), Entry(f"assets/{sha}", "image", picture)]
    return pack(entries, (SIG_ALG, SIG)), f"sha256:{sha}"


def corpus(tmp: Path) -> dict[str, bytes]:
    files = {}
    for ex in EXAMPLES:
        doc = json.loads((ROOT / "lumilang" / "examples" / f"{ex}.lumi.json").read_text())
        state = ROOT / "lumilang" / "examples" / f"{ex}.state.json"
        files[Path(ex).name] = lumilangpack.build(doc, {"default": json.loads(state.read_text())} if state.exists() else {})
    files["known"] = known()[0]
    for base in ("known", "thermostat"):
        good = files[base]
        cut = list(range(0, HEADER.size + 40)) + list(range(HEADER.size + 40, len(good), 61)) + [len(good) - 1]
        for n in cut:
            files[f"{base}-cut{n}"] = good[:n]
        data_off = int.from_bytes(good[28:32], "little")
        end = len(good) - 32 - (len(SIG) + 4 if base == "known" else 0)
        for i in range(data_off):
            for x in (0x01, 0xFF):
                bad = bytearray(good)
                bad[i] ^= x
                files[f"{base}-flip{i}x{x:02x}"] = bytes(bad)
                files[f"{base}-flip{i}x{x:02x}-redigest"] = bytes(bad[:-32]) + hashlib.sha256(bad[:data_off]).digest()
        for i in range(data_off, end, 7):
            bad = bytearray(good)
            bad[i] ^= 0x10
            files[f"{base}-data{i}"] = bytes(bad)
    for name, data in files.items():
        (tmp / f"{name}.fbnd").write_bytes(data)
    return files


def round_trips() -> dict[str, dict[str, str]]:
    """Bundle bytes -> {entry name: sha256 of the bytes packed}: the corpus deflated, then every store app."""
    texts = [(ROOT / name).read_bytes() for name in corpus_parity.documents(ROOT, None)]
    cases = {}
    for start in range(0, len(texts), MAX_ENTRIES):
        entries = [Entry(f"doc/{start + at}", "document", text, "deflate") for at, text in enumerate(texts[start:start + MAX_ENTRIES])]
        cases[pack(entries)] = {entry.name: hashlib.sha256(entry.data).hexdigest() for entry in entries}
    for pid in plugc.python_apps():
        cases[plugc.python_app_bundle(pid)] = {name: hashlib.sha256(data).hexdigest() for _, name, data in plugc.python_app_files(pid)}
    return cases


def round_trip_failures(binary: Path, scratch: Path) -> list[str]:
    """A line per entry the C reader did not decode to the bytes packed."""
    cases, paths, bad = round_trips(), [], []
    for number, bundle in enumerate(cases):
        paths.append(scratch / f"round{number}.fbnd")
        paths[-1].write_bytes(bundle)
    made = subprocess.run([str(binary), "--digest", *map(str, paths)], capture_output=True, text=True)
    if made.returncode:
        return [f"round trip: the reader exited {made.returncode}\n{made.stderr[-2000:]}"]
    got = {Path(line.split(" ")[0]).name: dict(read.split("=", 1) for read in line.split(" ")[1:]) for line in made.stdout.splitlines() if " open=" in line}
    for path, want in zip(paths, cases.values()):
        decoded = got.get(path.name, {})
        bad += [f"{path.name} {name}: decoded to {decoded.get(name)}" for name, digest in want.items() if decoded.get(name) != digest]
    deflated = sum(entry.codec == "deflate" for bundle in cases for entry in parse(bundle)[1])
    print(f"round trip: {sum(map(len, cases.values()))} entries of the corpus and {len(plugc.python_apps())} store app(s), "
          f"{deflated} deflated, in {len(cases)} bundles")
    if not deflated:
        bad.append("round trip: no entry was deflated")
    return bad


def expected(data: bytes, zlib_ok: bool) -> str:
    try:
        _, entries = parse(data)
    except BundleError:
        return "refused"
    out = []
    for e in entries:
        if e.codec == "deflate" and not zlib_ok:
            out.append(f"{e.name}=codec")
            continue
        try:
            decode(e)
            out.append(f"{e.name}=ok")
        except BundleError:
            out.append(f"{e.name}=corrupt")
    return " ".join(["ok", *out])


def got_line(line: str) -> str:
    verdict, *reads = line.split(" open=", 1)[1].split(" ")
    return " ".join(["ok", *reads]) if verdict == "ok" else "refused"


def mismatches(files: dict[str, bytes], lines: list[str], zlib_ok: bool) -> list[str]:
    """A line per bundle whose C verdict is not the Python reader's, and per failed --api check."""
    bad = [ln for ln in lines if ln.startswith("FAIL")]
    verdicts = {Path(ln.split(" open=")[0]).name[:-5]: got_line(ln) for ln in lines if " open=" in ln}
    for name, data in files.items():
        want, got = expected(data, zlib_ok), verdicts.get(name)
        if want != got:
            bad.append(f"{name}: the C reader says '{got}', the Python reader '{want}'")
    opened = sum(v.startswith("ok") for v in verdicts.values())
    print(f"{len(files)} bundles, {opened} opened, {len(files) - opened} refused; zlib {'yes' if zlib_ok else 'no'}")
    return bad


def run(tmp: Path) -> int:
    binary = tmp / "test_lumibundle"
    if subprocess.run([harness.CC, *FLAGS, "-o", str(binary), *map(str, SOURCES), "-ldl"]).returncode:
        return 1
    files = corpus(tmp)
    paths = [str(tmp / f"{n}.fbnd") for n in files]
    r = subprocess.run([str(binary), "--api", str(tmp / "known.fbnd"), known()[1], *paths], capture_output=True, text=True)
    lines = r.stdout.splitlines() or [""]
    zlib_ok = lines[0] == "zlib yes"
    if not zlib_ok:
        print("SKIPPED: deflate entries were not decoded (no libz.so.1 on this host); their verdict is `codec`")
    bad = mismatches(files, lines, zlib_ok) + (round_trip_failures(binary, tmp) if zlib_ok else [])
    for line in bad[:40]:
        print(line)
    if r.returncode and not bad:
        print(r.stdout[-2000:], r.stderr[-4000:])
        bad.append(f"the reader exited {r.returncode}")
    print("PASS" if not bad else f"FAIL: {len(bad)}")
    return 1 if bad else 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--keep", action="store_true", help="keep the corpus and the binary, and say where")
    if parser.parse_args().keep:
        tmp = Path(tempfile.mkdtemp(prefix="lumibundle-"))
        print(f"kept at {tmp}")
        return run(tmp)
    with tempfile.TemporaryDirectory(prefix="lumibundle-") as t:
        return run(Path(t))


if __name__ == "__main__":
    sys.exit(main())
