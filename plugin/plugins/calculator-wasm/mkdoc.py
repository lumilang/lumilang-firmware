#!/usr/bin/env python3
"""calculator.lumi.json -> a C array, so the module and the native plugin
show the same document by construction rather than by somebody remembering to
copy it. Byte-for-byte: the port is only evidence if the document is identical,
and a second copy of a 6.6 KB JSON file in the tree would drift."""
import sys, pathlib
src, dst = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
b = src.read_bytes()
out = ["/* Generated from %s by mkdoc.py. Do not edit. */" % src.name,
       "static const char CALC_DOC[] = {"]
for i in range(0, len(b), 16):
    out.append("    " + " ".join("0x%02x," % c for c in b[i:i+16]))
out += ["    0x00", "};", ""]
dst.write_text("\n".join(out))
