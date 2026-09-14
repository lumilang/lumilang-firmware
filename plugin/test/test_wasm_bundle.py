#!/usr/bin/env python3
# @req PLG-28
"""
Checks that `plugc bundle` produces the module the host will be written against.

The bundle is a claim about names: N plugins in one module, each reachable
under `<id>:` and under nothing else. It would rot quietly - a plugin whose
export slipped through unprefixed still runs alone, and the host would only
notice when a second plugin's plug_init shadowed the first. So the module is
read back, here, as bytes.

  1. Every export a plugin's standalone module has, the bundle has under the
     plugin's id, and a plugin that carries any of the contract carries all
     five of it.

  2. No name leaks. Nothing but `memory` and the three aux globals WAMR
     shrinks a memory by is exported without an id in front of it, and no
     plain plug_* survives.

  3. The manifest is there, is the shape the contract's documents are, and
     says what the export section says.

  4. The data segments lie inside the memory the bundle asks for and do not
     overlap. wasm-ld lays them out, so this is a check on the reader as much
     as on the linker - but a host that copies a document out by (offset,
     length) is trusting exactly this.

  5. Imports are all `env`. Bundling did not pull in a libc or WASI.

  6. A single plugin is a valid bundle. A plugin whose entry point has the
     wrong width is refused at link time, not discovered as a trap on a wall.
     A plugin that is not a module is refused before anything is compiled.

Needs wasi-sdk (WASI_SDK, or the lab's mount) and nothing else: no device,
no runtime. The bundle is built in a temporary directory and removed.
"""

import json
import re
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "plugin"))
import plugc  # noqa: E402
import wasmcheck  # noqa: E402

MEMBERS = ["wasm-add", "calculator-wasm"]
EXPORT_NAME = re.compile(r'export_name\s*\(\s*"([^"]+)"\s*\)')

# ---------------------------------------------------------------- the reader
#
# Enough of the binary format to read four sections. Section ids and shapes
# are from the WebAssembly 1.0 spec; nothing here is version-specific to a
# toolchain.

SECTION = {2: "import", 5: "memory", 7: "export", 11: "data"}

# Not name leaks: __heap_base, __data_end and __stack_pointer are how the
# runtime finds where a module's stack and data end, so they are exported by
# agreed name or the memory is not shrunk. plugin/wasmcheck.py owns the rule.
AUX = set(wasmcheck.AUX)


def leb(b, i):
    r, s = 0, 0
    while True:
        c = b[i]
        i += 1
        r |= (c & 0x7F) << s
        s += 7
        if not c & 0x80:
            return r, i


def sleb(b, i):
    r, s = 0, 0
    while True:
        c = b[i]
        i += 1
        r |= (c & 0x7F) << s
        s += 7
        if not c & 0x80:
            if c & 0x40:
                r -= 1 << s
            return r, i


def name(b, i):
    n, i = leb(b, i)
    return b[i:i + n].decode(), i + n


def limits(b, i):
    flags = b[i]
    lo, i = leb(b, i + 1)
    hi = None
    if flags & 1:
        hi, i = leb(b, i)
    return (lo, hi), i


def const_expr(b, i):
    """An offset expression: i32.const N end. Anything else is not something
    a bundle linked with fixed memory should contain."""
    if b[i] != 0x41:
        raise ValueError(f"data segment offset is not i32.const (opcode {b[i]:#x})")
    v, i = sleb(b, i + 1)
    if b[i] != 0x0B:
        raise ValueError("data segment offset expression does not end")
    return v, i + 1


def read_module(path):
    b = path.read_bytes()
    if b[:4] != b"\0asm" or b[4:8] != b"\x01\0\0\0":
        raise ValueError(f"{path} is not a wasm module")
    out = {"import": [], "memory": [], "export": [], "data": []}
    i = 8
    while i < len(b):
        sid = b[i]
        size, i = leb(b, i + 1)
        body, i = b[i:i + size], i + size
        kind = SECTION.get(sid)
        if not kind:
            continue
        n, j = leb(body, 0)
        for _ in range(n):
            if kind == "import":
                mod, j = name(body, j)
                field, j = name(body, j)
                k = body[j]
                j += 1
                if k == 0:
                    _, j = leb(body, j)
                elif k == 1:
                    _, j = limits(body, j + 1)
                elif k == 2:
                    _, j = limits(body, j)
                else:
                    j += 2
                out["import"].append((mod, field))
            elif kind == "memory":
                lim, j = limits(body, j)
                out["memory"].append(lim)
            elif kind == "export":
                nm, j = name(body, j)
                k = body[j]
                idx, j = leb(body, j + 1)
                out["export"].append((nm, k, idx))
            elif kind == "data":
                flags, j = leb(body, j)
                off = None
                if flags == 2:
                    _, j = leb(body, j)
                if flags in (0, 2):
                    off, j = const_expr(body, j)
                sz, j = leb(body, j)
                out["data"].append((off, body[j:j + sz]))
                j += sz
    return out


# ---------------------------------------------------------------- the checks

def standalone_exports(p):
    """What the plugin's own module exports, read from the same sources the
    bundle compiles. The bundle owes each of these under the plugin's id."""
    srcs, _, _ = plugc.module_recipe(p, Path("/nonexistent"))
    return {n for s in srcs for n in EXPORT_NAME.findall(s.read_text())}


def check_exports(fail, mod, exports):
    """Statement 2: every name the bundle publishes is somebody's.

    `memory` and the three aux globals are the exceptions, and they are the
    same exceptions for the same reason - the runtime addresses them by
    agreed name, so they cannot carry a plugin id in front.
    """
    allowed = AUX | {"memory"}
    bare = sorted(n for n in exports if ":" not in n and n not in allowed)
    if bare:
        fail("exported without a plugin id in front: " + ", ".join(bare))
    for n, k, _ in mod["export"]:
        if k != 0 and n not in allowed:
            fail(f"unexpected non-function export {n!r}")
    leaked = sorted(n for n in exports if n.startswith("plug_"))
    if leaked:
        fail("plain contract names leaked: " + ", ".join(leaked))
    if "bundle:manifest" not in exports:
        fail("no bundle:manifest export")


def check_bundle(fail, plugins, mod, manifest_id):
    exports = {n for n, k, _ in mod["export"] if k == 0}
    contract = [e for e, _, _ in plugc.ENTRY_POINTS]

    for p in plugins:
        own = standalone_exports(p)
        want = {f"{p['id']}:{n}" for n in own}
        missing = sorted(want - exports)
        if missing:
            fail(f"{p['id']}: the bundle lacks {', '.join(missing)}")
        has = [e for e in contract if e in own]
        if has and len(has) != len(contract):
            fail(f"{p['id']} carries {len(has)} of the contract's "
                 f"{len(contract)} entry points: {', '.join(has)}")

    check_exports(fail, mod, exports)

    pages = mod["memory"][0][0] if mod["memory"] else 0
    if pages * 65536 != plugc.BUNDLE_MEMORY:
        fail(f"memory is {pages} page(s), the link asked for "
             f"{plugc.BUNDLE_MEMORY // 65536}")
    segs = sorted((off, len(data)) for off, data in mod["data"] if off is not None)
    if len(segs) != len(mod["data"]):
        fail("a data segment is passive; the host cannot address it")
    end = 0
    for off, n in segs:
        if off < end:
            fail(f"data segment at {off} overlaps the one ending at {end}")
        if off + n > pages * 65536:
            fail(f"data segment {off}+{n} runs past memory ({pages * 65536})")
        end = max(end, off + n)

    for m, f in mod["import"]:
        if m != "env":
            fail(f"import {m}.{f}: the bundle reaches outside env")

    blob = b"".join(data for _, data in mod["data"])
    at = blob.find(b'{"bundle":1')
    doc = None
    if at < 0:
        fail("the manifest JSON is not in any data segment")
    else:
        try:
            doc = json.loads(blob[at:blob.index(b"\0", at)].decode())
        except (ValueError, UnicodeDecodeError) as e:
            fail(f"the manifest does not parse: {e}")
    if doc:
        if doc.get("set") != manifest_id:
            fail(f"manifest set {doc.get('set')!r}, composed as {manifest_id!r}")
        if [m["id"] for m in doc["plugins"]] != [p["id"] for p in plugins]:
            fail("the manifest lists different plugins than were bundled")
        for m in doc["plugins"]:
            for e in m["entries"]:
                if f"{m['id']}:{e}" not in exports:
                    fail(f"manifest claims {m['id']}:{e}, export section lacks it")
            for e in contract:
                if f"{m['id']}:{e}" in exports and e not in m["entries"]:
                    fail(f"{m['id']}:{e} is exported but not in the manifest")
    return exports, doc


def build(plugins, where):
    res = plugc.resolve([p["id"] for p in plugins])
    canon = plugc.canonical(res, plugc.WASM_TARGET)
    sid = plugc.set_id(res, plugc.WASM_TARGET)
    out = plugc.bundle(plugins, canon, sid, where)
    return out, sid


def check_refusals(fail, plugins, tmp):
    """Things that must not build."""
    native = plugins.get("calculator")
    if native:
        try:
            plugc.bundle([native], "", "", tmp / "native")
            fail("a native plugin was bundled; it has no module to bundle")
        except plugc.Refused as e:
            if "not a module" not in str(e):
                fail(f"native plugin refused for the wrong reason: {e}")

    bad = tmp / "bad-view"
    bad.mkdir()
    (bad / "CMakeLists.txt").write_text(
        "set(WASM_SRC ${CMAKE_CURRENT_LIST_DIR}/bad.c)\n")
    (bad / "bad.c").write_text(
        '__attribute__((export_name("plug_view"))) int plug_view(void) { return 0; }\n')
    rec = {"id": "bad-view", "version": "0.0.1", "dir": bad,
           "requires": [{"cap": "wasm"}]}
    try:
        plugc.bundle([rec], "", "", tmp / "bad")
        fail("a plug_view returning i32 linked; the contract says i64")
    except plugc.Refused as e:
        if "signature mismatch" not in str(e):
            fail(f"wrong-width entry point refused for the wrong reason: {e}")
    print("refusals: a native plugin and a wrong-width entry point are refused")


def main():
    bad = []

    def fail(msg):
        bad.append(msg)

    _, plugins, _ = plugc.load()
    members = [plugins[i] for i in MEMBERS]
    tmp = Path(tempfile.mkdtemp(prefix="wasm-bundle-"))
    try:
        out, sid = build(members, tmp / "pair")
        mod = read_module(out)
        exports, doc = check_bundle(fail, members, mod, sid)
        print(f"bundle: {'+'.join(MEMBERS)} -> {out.stat().st_size} bytes, "
              f"{len(exports)} exports, {len(mod['data'])} data segment(s), "
              f"imports {', '.join(f for _, f in mod['import'])}")
        for p in members:
            print(f"  {p['id']}: " + ", ".join(
                sorted(n.split(':', 1)[1] for n in exports if n.startswith(p['id'] + ':'))))

        one, sid1 = build([plugins["calculator-wasm"]], tmp / "one")
        check_bundle(fail, [plugins["calculator-wasm"]], read_module(one), sid1)
        print(f"bundle: calculator-wasm alone -> {one.stat().st_size} bytes")

        check_refusals(fail, plugins, tmp)
    except plugc.Refused as e:
        fail(f"refused: {e}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    for msg in bad:
        print("\nFAIL " + msg)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
