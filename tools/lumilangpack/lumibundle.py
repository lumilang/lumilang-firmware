"""The LumiLang bundle format, version 1: one read-only file per deploy, read in place (FMT-14).

    [header 48][index count*56][names][data, each entry 4-aligned][signature block?][sha256 32]

Little-endian. The index is sorted by name, bytewise and strictly, so a reader finds an entry by binary search and a
duplicate name cannot be written. Each entry carries the sha256 of its bytes as stored, so a reader checks them
before they reach its decoder, and the trailer is the sha256 of the header, index and names, so it commits to every
entry through the index (a tree, as git's): the bundle's id, what a signature signs when the header's flag says so,
and unchanged by an entry that moves but keeps its bytes. lumilang/engine/lumibundle.c is the reader; it checks every
length and offset this module writes. @req FMT-14 @req SEC-21
"""
from __future__ import annotations

import hashlib
import struct
import zlib
from dataclasses import dataclass

MAGIC = b"FBND"
MAJOR, MINOR = 1, 0
HEADER = struct.Struct("<4sBBHIIIIIIIIII")  # 48 bytes
ENTRY = struct.Struct("<IHBBIIII32s")        # 56 bytes
assert HEADER.size == 48 and ENTRY.size == 56
FLAG_SIGNED = 1
ALIGN = 4

ROLES = {"manifest": 1, "document": 2, "state": 3, "bindings": 4, "image": 5, "theme": 6, "notes": 7,
         "index": 8, "fragment": 9,   # 8, 9: a split document's doc/index and its pieces (DESIGN.md E)
         "script": 10}                # a Python app's script (PLG-126)
# Raw deflate, no zlib wrapper: the entry's sha256 checks what adler32 would. deflate4k is the same codec written with a
# 4 KB window, for an entry the reader pours through one (FMT-34's documents sent over MQTT).
CODECS = {"none": 0, "deflate": 1, "deflate4k": 1, "deflate2k": 2}
WINDOW_BITS = {"deflate": 15, "deflate4k": 12, "deflate2k": 11}
ROLE_NAMES = {v: k for k, v in ROLES.items()}
CODEC_NAMES = {CODECS[name]: name for name in ("none", "deflate", "deflate2k")}

# What the reader refuses past; the packer refuses first, naming the limit (no silent limits).
MAX_ENTRIES = 256
MAX_NAME = 200
NAME_CHARS = frozenset(b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-/")


class BundleError(ValueError):
    """A bundle that cannot be written or read; `code` is stable, the text says which limit or field."""

    def __init__(self, code: str, text: str):
        super().__init__(f"{code}: {text}")
        self.code = code


@dataclass(frozen=True)
class Entry:
    name: str
    role: str
    data: bytes          # decoded bytes
    codec: str = "none"


def check_name(name: str) -> None:
    raw = name.encode()
    if not 0 < len(raw) <= MAX_NAME or not set(raw) <= NAME_CHARS or raw.startswith(b"/") or b"//" in raw \
            or any(p in (b".", b"..") for p in raw.split(b"/")):
        raise BundleError("bundle-name", f"'{name[:60]}' is not an entry name (1-{MAX_NAME} of [A-Za-z0-9._-/])")


def encode(data: bytes, codec: str) -> bytes:
    if codec == "none":
        return data
    if codec in WINDOW_BITS:
        packers = [zlib.compressobj(9, zlib.DEFLATED, -WINDOW_BITS[codec], level) for level in range(8, 4, -1)]   # its memory decides where blocks end
        return min((packer.compress(data) + packer.flush() for packer in packers), key=len)
    raise BundleError("bundle-codec", f"unknown codec '{codec}'")


def pack(entries: list[Entry], signature: tuple[int, bytes] | None = None) -> bytes:
    """The bundle's bytes. `signature` is (algorithm, signature over the content digest), computed by the caller
    from content_digest(); None writes an unsigned bundle."""
    if len(entries) > MAX_ENTRIES:
        raise BundleError("bundle-entries", f"{len(entries)} entries, at most {MAX_ENTRIES}")
    ordered = sorted(entries, key=lambda e: e.name.encode())
    for a, b in zip(ordered, ordered[1:]):
        if a.name == b.name:
            raise BundleError("bundle-duplicate", f"two entries named '{a.name}'")
    names, data, index = bytearray(), bytearray(), []
    stored_at: dict[bytes, int] = {}   # one copy of identical stored bytes
    for e in ordered:
        check_name(e.name)
        if e.role not in ROLES:
            raise BundleError("bundle-role", f"'{e.name}': unknown role '{e.role}'")
        body = encode(e.data, e.codec)
        if e.codec != "none" and len(body) >= len(e.data):   # a codec that does not pay is not used
            e, body = Entry(e.name, e.role, e.data, "none"), e.data
        digest = hashlib.sha256(body).digest()
        if digest not in stored_at:
            data.extend(b"\0" * (-len(data) % ALIGN))
            stored_at[digest] = len(data)
            data.extend(body)
        name_off = len(names)
        names.extend(e.name.encode())
        index.append(ENTRY.pack(name_off, len(e.name.encode()), ROLES[e.role], CODECS[e.codec],
                                stored_at[digest], len(body), len(e.data), 0, digest))
    index_off = HEADER.size
    names_off = index_off + ENTRY.size * len(index)
    data_off = names_off + len(names)
    data_off += -data_off % ALIGN
    pad = b"\0" * (data_off - names_off - len(names))
    sig = b"" if signature is None else signature[1] + struct.pack("<HH", signature[0], len(signature[1]))
    total = data_off + len(data) + len(sig) + 32
    max_raw = max((len(e.data) for e in ordered), default=0)
    raw_total = sum(len(e.data) for e in ordered)
    head = HEADER.pack(MAGIC, MAJOR, MINOR, FLAG_SIGNED if signature else 0, total, len(index), index_off,
                       names_off, len(names) + len(pad), data_off, len(data), max_raw, raw_total, 0)
    meta = head + b"".join(index) + bytes(names) + pad
    return meta + bytes(data) + sig + hashlib.sha256(meta).digest()


def content_digest(bundle: bytes) -> bytes:
    """What a signature signs: the trailer's digest."""
    return bundle[-32:]


@dataclass(frozen=True)
class Read:
    name: str
    role: str
    codec: str
    stored: int
    raw: int
    sha256: str   # of body
    body: bytes   # as stored


def _header(bundle: bytes) -> tuple:
    """The header's fields, each length and offset checked against the file and each other (read_header())."""
    if len(bundle) < HEADER.size + 32:
        raise BundleError("bundle-short", f"{len(bundle)} bytes")
    fields = HEADER.unpack_from(bundle)
    magic, major, _, flags, total, count, index_off, names_off, names_len, data_off, data_len, _, _, reserved = fields
    if magic != MAGIC or major != MAJOR:
        raise BundleError("bundle-version", f"magic {magic!r} major {major}")
    if count > MAX_ENTRIES:
        raise BundleError("bundle-entries", f"{count} entries, at most {MAX_ENTRIES}")
    if total != len(bundle) or index_off != HEADER.size or reserved or not _layout_ok(bundle, fields):
        raise BundleError("bundle-layout", "a header length or offset disagrees with the file")
    return fields


def _layout_ok(bundle: bytes, fields: tuple) -> bool:
    """Index, names and data end to end, then the signature block the flag says, then the digest (layout_ok())."""
    _, _, _, flags, total, count, index_off, names_off, names_len, data_off, data_len, *_ = fields
    end = data_off + data_len
    if names_off != index_off + count * ENTRY.size or data_off != names_off + names_len or data_off % ALIGN \
            or end + 32 > total:
        return False
    tail = total - end - 32
    if not flags & FLAG_SIGNED:
        return tail == 0
    return tail >= 4 and struct.unpack_from("<H", bundle, total - 34)[0] + 4 == tail


def _entry(bundle: bytes, fields: tuple, i: int, last) -> Read:
    """Index entry `i`, in bounds and named after `last` (entry_bounds() and name_ok())."""
    *_, names_off, names_len, data_off, data_len, max_raw, _, _ = fields
    name_off, name_len, role, codec, off, n, raw, res, sha = ENTRY.unpack_from(bundle, HEADER.size + i * ENTRY.size)
    name = bundle[names_off + name_off:names_off + name_off + name_len]
    if res or not 0 < name_len <= MAX_NAME or name_off + name_len > names_len or not set(name) <= NAME_CHARS \
            or off % ALIGN or off + n > data_len or raw > max_raw or codec not in CODEC_NAMES \
            or (codec == 0 and n != raw) or (last is not None and name <= last):
        raise BundleError("bundle-entry", f"entry {i} is out of bounds or out of order")
    return Read(name.decode(), ROLE_NAMES.get(role, f"role{role}"), CODEC_NAMES[codec], n, raw, sha.hex(),
                bundle[data_off + off:data_off + off + n])


def parse(bundle: bytes) -> tuple[dict, list[Read]]:
    """Header fields and the index, checked as lumibundle_open() checks them (stored entries hashed, none decoded)."""
    fields = _header(bundle)
    _, major, minor, flags, total, count, _, _, _, data_off, _, max_raw, raw_total, _ = fields
    out = []
    for i in range(count):
        out.append(_entry(bundle, fields, i, out[-1].name.encode() if out else None))
    if hashlib.sha256(bundle[:data_off]).digest() != bundle[-32:]:
        raise BundleError("bundle-digest", "the bundle's sha256 does not match its index")
    if any(e.codec == "none" and hashlib.sha256(e.body).hexdigest() != e.sha256 for e in out):
        raise BundleError("bundle-entry", "a stored entry is not its sha256")
    return {"version": f"{major}.{minor}", "signed": bool(flags & FLAG_SIGNED), "bytes": total, "entries": count,
            "max_raw": max_raw, "raw_total": raw_total, "sha256": bundle[-32:].hex()}, out


def _inflate(stream, body: bytes, limit: int, step: int) -> bytes:
    """At most `limit` bytes of `body`. With `step` 1, a byte a call: zlib then holds a distance to the stream's window, as
    the panel does a deflate2k entry; in one call it would take any distance into what the call has written. The input goes
    in pieces so that the tail kept over stays small."""
    if not step:
        return stream.decompress(body, limit)
    out, at, tail = bytearray(), 0, b""
    while not stream.eof and len(out) < limit:
        if not tail:
            tail, at = body[at:at + 64], at + 64
        piece = stream.decompress(tail, step)
        tail = stream.unconsumed_tail
        out += piece
        if not piece and not tail and at >= len(body):
            break
    return bytes(out)


def decode(e: Read) -> bytes:
    """An entry's bytes: stored ones checked against its sha256 before inflating, decoded ones against its length; or
    BundleError (lumibundle_read())."""
    if hashlib.sha256(e.body).hexdigest() != e.sha256:
        raise BundleError("bundle-corrupt", f"'{e.name}' is not its sha256")
    if e.codec == "none":
        return e.body
    stream = zlib.decompressobj(-WINDOW_BITS[e.codec])
    try:
        data = _inflate(stream, e.body, e.raw + 1, 1 if e.codec == "deflate2k" else 0)
    except zlib.error as err:
        raise BundleError("bundle-corrupt", f"'{e.name}': {err}") from None
    if len(data) != e.raw or not stream.eof:
        raise BundleError("bundle-corrupt", f"'{e.name}' does not decode to the {e.raw} bytes its index says")
    return data


def read(bundle: bytes) -> tuple[dict, list[tuple[Read, bytes]]]:
    """parse(), then every entry decoded."""
    head, entries = parse(bundle)
    return head, [(e, decode(e)) for e in entries]
