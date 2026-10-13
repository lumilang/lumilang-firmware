#!/usr/bin/env python3
"""lumilangpack - the compositor: a resolved LumiLang document and its store files packed into one bundle (FMT-14).

    lumilangpack pack DOC [--state NAME=FILE]... [--bindings FILE] [--class psram|internal] [--codec auto|none|deflate]
                   [--budget BYTES] [--screens] -o OUT
    lumilangpack ls BUNDLE            every entry, checked as the panel's reader checks it
    lumilangpack unpack BUNDLE -d DIR the entries as files, at their store paths
    lumilangpack measure DOC...       bytes and pack time per codec, for research/lumilang-bundles-2026-10

Entries keep the store's paths (CLD-69): main.lumi.json, state/<name>.json, bindings.json; a picture inline in the
document as `{"data": <base64 LVGL image>}` becomes `assets/<sha256>` and its `src` the string `sha256:<sha256>`, so
the panel draws it from the bundle in place instead of holding the base64 and a decoded copy. `use` must be resolved
first (lumilanglib resolve): a bundle is self-contained (DEV-6). @req FMT-14
"""
from __future__ import annotations

import argparse
import base64
import binascii
import hashlib
import json
import sys
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lumibundle import BundleError, Entry, pack, read  # noqa: E402
import lumilangsplit  # noqa: E402

DOCUMENT, BINDINGS, MANIFEST = "main.lumi.json", "bindings.json", "bundle.json"
LVGL_MAGIC = 0x19
MIN_DEFLATE = 256      # below this a zlib header and the decoder's set-up cost more than they save
# A picture deflated needs a decoded copy in RAM; one stored is blitted from the mapped bundle with none. So a picture
# is deflated only where PSRAM holds the copy and deflate at least halves it (DESIGN.md B.3).
IMAGE_DEFLATE_MAX_RATIO = 0.5
# Device classes (DESIGN.md B.6). `psram`: an esp32s3 with PSRAM, the bundle in a 512 KiB slot of its 1 MiB `storage`
# partition; a deflated document is decoded into PSRAM before it is parsed. `internal`: no PSRAM, a 96 KiB slot of
# a 256 KiB partition; nothing is deflated, so a document is parsed and a picture drawn in place from flash.
CLASSES = {"psram": {"budget": 512 * 1024, "deflate": True}, "internal": {"budget": 96 * 1024, "deflate": False}}


def minified(value) -> bytes:
    return json.dumps(value, separators=(",", ":"), ensure_ascii=False).encode()


def lift_images(doc) -> tuple[object, dict[str, bytes]]:
    """The document with every inline picture replaced by its `sha256:` name, and those pictures by hash."""
    found: dict[str, bytes] = {}

    def walk(v):
        if isinstance(v, list):
            return [walk(x) for x in v]
        if not isinstance(v, dict):
            return v
        out = {k: walk(x) for k, x in v.items()}
        src = v.get("src")
        if v.get("type") == "image" and isinstance(src, dict) and isinstance(src.get("data"), str) and len(src) == 1:
            try:
                raw = base64.b64decode(src["data"], validate=True)
            except binascii.Error:
                raise BundleError("bundle-image", "an inline picture's `data` is not base64") from None
            if raw[:1] != bytes([LVGL_MAGIC]):
                raise BundleError("bundle-image", "an inline picture is not an LVGL binary image")
            sha = hashlib.sha256(raw).hexdigest()
            found[sha] = raw
            out["src"] = f"sha256:{sha}"
        return out

    if isinstance(doc, dict) and "use" in doc:
        raise BundleError("bundle-use", "the document still has `use`: resolve it first (lumilanglib resolve)")
    return walk(doc), found


def codec_for(role: str, data: bytes, choice: str, device: str = "psram") -> str:
    if choice != "auto":
        return choice
    if not CLASSES[device]["deflate"] or len(data) < MIN_DEFLATE:
        return "none"
    if role == "image":
        return "deflate" if len(zlib.compress(data, 9)) <= IMAGE_DEFLATE_MAX_RATIO * len(data) else "none"
    return "deflate"


def entries_for(doc, states: dict[str, object], bindings=None, choice="auto", meta=None, device="psram",
                screens=False):
    """`screens`: the document split into doc/head and a piece per screen (lumilangsplit.py), when it has a screen set."""
    lifted, images = lift_images(doc)
    pieces = lumilangsplit.fragments(lifted) if screens else None
    if pieces:
        files = [("document" if n == "doc/head" else "index" if n == "doc/index" else "fragment", n, b)
                 for n, b in sorted(pieces.items())]
        meta = {**(meta or {}), "document": "doc/head", "split": True}
    else:
        files = [("document", DOCUMENT, minified(lifted))]
    files += [("state", f"state/{n}.json", minified(s)) for n, s in sorted(states.items())]
    if bindings is not None:
        files.append(("bindings", BINDINGS, minified(bindings)))
    files += [("image", f"assets/{sha}", raw) for sha, raw in sorted(images.items())]
    manifest = {"bundle": 1, "document": DOCUMENT, "id": doc.get("id") if isinstance(doc, dict) else None,
                **(meta or {})}
    files.append(("manifest", MANIFEST, minified(manifest)))
    return [Entry(name, role, data, codec_for(role, data, choice, device)) for role, name, data in files]


def build(doc, states=None, bindings=None, choice="auto", budget=None, meta=None, device="psram",
          screens=False) -> bytes:
    """The bundle, or BundleError naming the limit it is over: the class's budget unless `budget` says."""
    out = pack(entries_for(doc, states or {}, bindings, choice, {**(meta or {}), "class": device}, device, screens))
    limit = CLASSES[device]["budget"] if budget is None else budget
    if len(out) > limit:
        raise BundleError("bundle-budget", f"{len(out)} bytes, over the {device} class's {limit}")
    return out


def _load(path: str):
    return json.loads(Path(path).read_text(encoding="utf-8"))


def _pair(text: str) -> tuple[str, str]:
    name, sep, file = text.partition("=")
    if not sep:
        raise argparse.ArgumentTypeError(f"'{text}' is not NAME=FILE")
    return name, file


def cmd_pack(a) -> int:
    states = {n: _load(f) for n, f in a.state}
    data = build(_load(a.document), states, _load(a.bindings) if a.bindings else None, a.codec, a.budget,
                 device=a.device, screens=a.screens)
    Path(a.output).write_bytes(data)
    head, _ = read(data)
    print(f"{a.output}: {head['bytes']} bytes, {head['entries']} entries, sha256 {head['sha256']}")
    return 0


def cmd_ls(a) -> int:
    head, entries = read(Path(a.bundle).read_bytes())
    print(json.dumps(head))
    for e, _ in entries:
        print(f"{e.role:9} {e.codec:7} {e.stored:8} {e.raw:8} {e.sha256[:16]}  {e.name}")
    return 0


def cmd_unpack(a) -> int:
    _, entries = read(Path(a.bundle).read_bytes())
    for e, data in entries:
        p = Path(a.dir, *e.name.split("/"))
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
    return 0


def _heatshrink(data: bytes):
    try:
        import heatshrink2  # optional: measured, not shipped
    except ImportError:
        return None
    return len(heatshrink2.compress(data, window_sz2=11, lookahead_sz2=4))


def measure(path: str) -> dict:
    text = Path(path).read_bytes()
    doc = json.loads(text)
    state_file = Path(path.replace(".lumi.json", ".state.json"))
    states = {"default": json.loads(state_file.read_text())} if state_file.exists() else {}
    row = {"document": Path(path).name, "json_bytes": len(text)}
    for choice in ("none", "deflate", "auto"):
        t = time.perf_counter()
        b = build(doc, states, choice=choice, budget=1 << 30)
        row[f"{choice}_bytes"] = len(b)
        row[f"{choice}_pack_ms"] = round((time.perf_counter() - t) * 1000, 1)
    _, got = read(build(doc, states, choice="none", budget=1 << 30))
    images = [d for e, d in got if e.role == "image"]
    document = next(d for e, d in got if e.role == "document")
    row.update(images=len(images), image_bytes=sum(map(len, images)), doc_min_bytes=len(document),
               image_deflate_bytes=sum(len(zlib.compress(d, 9)) for d in images))
    hs = _heatshrink(document)
    if hs is not None:
        row["doc_heatshrink_w11_l4"] = hs
        row["image_heatshrink_w11_l4"] = sum(_heatshrink(d) for d in images)
    return row


def cmd_measure(a) -> int:
    for p in a.documents:
        print(json.dumps(measure(p)))
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="lumilangpack", description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("pack")
    p.add_argument("document")
    p.add_argument("--state", type=_pair, action="append", default=[], metavar="NAME=FILE")
    p.add_argument("--bindings")
    p.add_argument("--class", dest="device", choices=sorted(CLASSES), default="psram")
    p.add_argument("--codec", choices=["auto", "none", "deflate"], default="auto")
    p.add_argument("--budget", type=int, help="refuse a bundle over this many bytes (default: the class's)")
    p.add_argument("--screens", action="store_true",
                   help="split the document into doc/head and one entry per screen, for a panel that builds them lazily")
    p.add_argument("-o", "--output", required=True)
    p.set_defaults(fn=cmd_pack)
    p = sub.add_parser("ls")
    p.add_argument("bundle")
    p.set_defaults(fn=cmd_ls)
    p = sub.add_parser("unpack")
    p.add_argument("bundle")
    p.add_argument("-d", "--dir", required=True)
    p.set_defaults(fn=cmd_unpack)
    p = sub.add_parser("measure")
    p.add_argument("documents", nargs="+")
    p.set_defaults(fn=cmd_measure)
    a = ap.parse_args(argv)
    try:
        return a.fn(a)
    except BundleError as e:
        print(f"lumilangpack: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
