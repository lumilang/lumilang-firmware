#!/usr/bin/env python3
"""A plugin's .lumi.json -> a C array, so a WASM module and the native plugin
it ports show the same document by construction rather than by somebody
remembering to copy it. Byte-for-byte: the port is only evidence if the
document is identical, and a second copy of the JSON in the tree would drift.

    mkdoc.py SRC.lumi.json DST.h [ARRAY_NAME]

Four callers: calculator-wasm, wasm-host, clock-face-wasm and sensor-echo-wasm, each naming the
source document in its own CMakeLists."""
import sys, pathlib
src, dst = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
name = sys.argv[3] if len(sys.argv) > 3 else "CALC_DOC"
b = src.read_bytes()
out = ["/* Generated from %s by mkdoc.py. Do not edit. */" % src.name,
       "static const char %s[] = {" % name]
for i in range(0, len(b), 16):
    out.append("    " + " ".join("0x%02x," % c for c in b[i:i+16]))
out += ["    0x00", "};", ""]
dst.write_text("\n".join(out))
