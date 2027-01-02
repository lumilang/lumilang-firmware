#!/usr/bin/env python3
"""Build and run test_plug_bundle.c: a stored app's bundle joins to the one-file form plugc writes, for a store that lends only that
(the Android app's; no panel image joins, PLG-130).

    python3 panel/test/test_plug_bundle.py          build under ASan and UBSan, and run
    python3 panel/test/test_plug_bundle.py --keep   keep the corpus and the binary, and say where

Every Python app in plugin/plugins, packed by plugc.python_app_bundle(), must join (panel/main/plug_bundle.c) to
plugc.python_app_bytes() byte for byte; so must apps whose scripts hold every escape JSON has and UTF-8 beyond ASCII,
raw and deflated. Then a mutation corpus: every truncation, flipped header, index and name bytes (also with the digest
written again, so the checks past the digest are reached), flipped data bytes, bundles missing an entry or holding two,
a document that is no object, and entries past the 512 KiB bound. The C verdict on each must be the Python
reference's below, the joined bytes equal, and the sanitizers quiet. @req PLG-126 @req SEC-2 @req SEC-21
"""
import argparse
import hashlib
import shutil
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
for where in ("plugin", "plugin/host", "tools/lumilangpack"):
    sys.path.insert(0, str(ROOT / where))
import harness  # noqa: E402  - its CC
import plugc  # noqa: E402
from lumibundle import HEADER, BundleError, Entry, decode, pack, parse  # noqa: E402

HERE = ROOT / "panel" / "test"
SOURCES = [HERE / "test_plug_bundle.c", ROOT / "panel" / "main" / "plug_bundle.c", ROOT / "lumilang" / "engine" / "lumibundle.c",
           ROOT / "lumilang" / "ports" / "host" / "lumibundle_host.c"]
FLAGS = ["-Wall", "-Wextra", "-Werror", "-O1", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
         "-fno-sanitize-recover=all", f"-I{ROOT / 'lumilang' / 'include'}", f"-I{ROOT / 'panel' / 'main'}"]
JOINED_MAX = 512 * 1024
SCRIPT_KEY = b',"script":"'
EVERY_ESCAPE = "".join(map(chr, range(0x80))) + "é → 🐦  "


def escape(script: bytes) -> bytes:
    """The C escaper's rule, written apart from it: json.dumps(ensure_ascii=False) on bytes that need not be UTF-8."""
    short = {0x22: b'\\"', 0x5C: b"\\\\", 0x0A: b"\\n", 0x0D: b"\\r", 0x09: b"\\t", 0x08: b"\\b", 0x0C: b"\\f"}
    return b"".join(short.get(byte) or (b"\\u%04x" % byte if byte < 0x20 else bytes([byte])) for byte in script)


def reference(bundle: bytes) -> bytes | None:
    """What the panel joins `bundle` to, or None where it must refuse."""
    try:
        _, entries = parse(bundle)
        by_role = {role: [entry for entry in entries if entry.role == role] for role in ("document", "script")}
        if any(entry.raw > JOINED_MAX for entry in entries) or any(len(found) != 1 for found in by_role.values()):
            return None
        document, script = decode(by_role["document"][0]), decode(by_role["script"][0])   # the panel reads no other entry
    except BundleError:
        return None
    inner = document.strip(b" \t\r\n")
    if len(inner) < 2 or inner[:1] != b"{" or inner[-1:] != b"}":
        return None
    brace = len(document.rstrip(b" \t\r\n")) - 1
    members = inner[1:-1].strip(b" \t\r\n") != b""
    if len(document) + len(SCRIPT_KEY) + len(escape(script)) + 3 > JOINED_MAX:
        return None
    return document[:brace] + (SCRIPT_KEY if members else SCRIPT_KEY[1:]) + escape(script) + b'"}'


def app(document: bytes, script: bytes, codec: str = "deflate", extra=()) -> bytes:
    return pack([Entry("app.lumi.json", "document", document, codec), Entry("app.py", "script", script, codec),
                 Entry("plugin.json", "manifest", b'{"id":"app"}'), *extra])


def equal_cases() -> dict[str, tuple[bytes, bytes]]:
    """name -> (bundle, the bytes the panel is lent today): every Python app, and every escape raw and deflated."""
    cases = {f"app-{pid}": (plugc.python_app_bundle(pid), plugc.python_app_bytes(pid)) for pid in plugc.python_apps()}
    document = {"lumilang": 1, "id": "escapes", "root": {"type": "label", "text": "é \"quoted\" \\ back"}}
    for codec in ("none", "deflate"):
        for name, script in (("every-escape", EVERY_ESCAPE * 3), ("empty-script", ""), ("one-line", "x = 1\n")):
            cases[f"{name}-{codec}"] = (app(plugc.compact_json(document), script.encode(), codec),
                                        plugc.compact_json({**document, "script": script}))
    cases["empty-document"] = (app(b"{}", b"pass\n"), plugc.compact_json({"script": "pass\n"}))
    return cases


def broken_cases(good: bytes) -> dict[str, bytes]:
    files = {"no-script": pack([Entry("a.lumi.json", "document", b'{"a":1}')]),
             "no-document": pack([Entry("a.py", "script", b"pass\n")]),
             "two-scripts": app(b'{"a":1}', b"x", extra=[Entry("b.py", "script", b"y")]),
             "two-documents": app(b'{"a":1}', b"x", extra=[Entry("b.lumi.json", "document", b"{}")]),
             "document-array": app(b"[1,2]", b"x"), "document-open": app(b'{"a":1', b"x"), "document-blank": app(b"  ", b"x"),
             "document-spaced": app(b' \n{ "a" : 1 }\t\n', b"x"), "document-nul": app(b'{"a":1}\0', b"x"),
             "entry-over-bound": app(b"{}", b"#" * (JOINED_MAX + 1)),
             "joined-over-bound": app(b'{"a":"' + b"x" * (JOINED_MAX // 2) + b'"}', b'"' * (JOINED_MAX // 4)),
             "joined-at-bound": app(b"{}", b"y" * (JOINED_MAX - len(SCRIPT_KEY) - 5)),
             "not-a-bundle": b"FBND" + bytes(60), "empty": b""}
    cut = list(range(0, HEADER.size + 40)) + list(range(HEADER.size + 40, len(good), 37)) + [len(good) - 1]
    files.update({f"cut{length}": good[:length] for length in cut})
    data_offset = int.from_bytes(good[28:32], "little")
    for at in range(data_offset):
        for mask in (0x01, 0xFF):
            flipped = bytearray(good)
            flipped[at] ^= mask
            files[f"flip{at}x{mask:02x}"] = bytes(flipped)
            files[f"flip{at}x{mask:02x}-redigest"] = bytes(flipped[:-32]) + hashlib.sha256(flipped[:data_offset]).digest()
    for at in range(data_offset, len(good) - 32, 5):
        flipped = bytearray(good)
        flipped[at] ^= 0x10
        files[f"data{at}"] = bytes(flipped)
    return files


def build(scratch: Path) -> Path:
    binary = scratch / "test_plug_bundle"
    subprocess.run([harness.CC, *FLAGS, *map(str, SOURCES), "-ldl", "-o", str(binary)], check=True)
    return binary


def run(binary: Path, files: dict[str, bytes], scratch: Path) -> dict[str, list[str]]:
    for name, data in files.items():
        (scratch / f"{name}.fbnd").write_bytes(data)
    names = list(files)
    lines = []
    for start in range(0, len(names), 400):   # an argument list the shell takes
        made = subprocess.run([str(binary), *[str(scratch / f"{name}.fbnd") for name in names[start:start + 400]]],
                              capture_output=True, text=True)
        if made.returncode:
            sys.exit(f"test_plug_bundle: the reader exited {made.returncode}\n{made.stderr[-3000:]}")
        lines += made.stdout.splitlines()
    return {Path(line.split(" ", 1)[0]).stem: line.split(" ")[1:] for line in lines}


def failures_of(verdicts: dict, equal: dict, broken: dict) -> list[str]:
    """Every file whose C verdict or joined bytes differ from the reference's."""
    failures = []
    for name, (bundle, lent) in equal.items():
        got = verdicts.get(name, ["missing"])
        if got != ["ok", hashlib.sha256(lent).hexdigest(), str(len(lent))] or reference(bundle) != lent:
            failures.append(f"{name}: joined {got}, lent today {hashlib.sha256(lent).hexdigest()} {len(lent)}")
    for name, bundle in broken.items():
        got, want = verdicts.get(name, ["missing"]), reference(bundle)
        joins = None if want is None else [hashlib.sha256(want).hexdigest(), str(len(want))]
        if (want is None) != (got[0] == "refused") or (joins is not None and got[1:] != joins):
            failures.append(f"{name}: the panel says {' '.join(got)[:90]}, the reference {'refuses' if want is None else 'joins'}")
    return failures


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--keep", action="store_true", help="keep the corpus and the binary, and say where")
    arguments = parser.parse_args()
    scratch = Path(tempfile.mkdtemp(prefix="plug_bundle_"))
    equal = equal_cases()
    broken = broken_cases(equal["app-scarf-hare"][0])
    verdicts = run(build(scratch), {**{name: bundle for name, (bundle, _) in equal.items()}, **broken}, scratch)
    reasons = Counter(" ".join(verdicts[name][1:]) for name in broken if verdicts.get(name, ["missing"])[0] == "refused")
    for reason, times in reasons.most_common():
        print(f"  {times:5}  refused: {reason}")
    accepted = len(broken) - sum(reasons.values())
    print(f"{len(equal)} apps join to the bytes lent today; {len(broken)} altered files: {len(broken) - accepted} refused, "
          f"{accepted} still join as the reference joins them")
    if arguments.keep:
        print(f"kept in {scratch}")
    else:
        shutil.rmtree(scratch)
    failures = failures_of(verdicts, equal, broken)
    for failure in failures[:20]:
        print(f"FAIL {failure}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
