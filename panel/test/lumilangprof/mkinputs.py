#!/usr/bin/env python3
"""Extract the two profiling inputs from the tree, so neither is a hand copy.

    python3 panel/test/lumilangprof/mkinputs.py <outdir>

Writes into <outdir>:

    clock.lumi.json    panel/main/ui_clock.c's DOC[], comments stripped and
                        the string literals joined, LV_SYMBOL_* resolved from
                        the LVGL source at $LVGL_DIR (falling back to the
                        UTF-8 code points LVGL 9 assigns them).
    keypad.lumi.json   plugin/plugins/calculator/calculator.lumi.json, the
                        byte string the plugin's view() hands back verbatim.

The point of extracting rather than copying: this profile must not modify
lumilang/engine/lumilang.c or panel/main/ui_clock.c (another thread owns them), and a
pasted copy of a 60-line C string literal is a copy that goes stale silently.
Read it out of the source instead and the profile is always of the document
the panel actually renders.
"""
import os
import re
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import read  # noqa: E402

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent.parent

# LVGL 9's lv_symbol_def.h values, used only if $LVGL_DIR is not readable.
FALLBACK = {
    "LV_SYMBOL_DOWNLOAD": "",
    "LV_SYMBOL_EYE_CLOSE": "",
}


def symbols():
    d = os.environ.get("LVGL_DIR")
    out = dict(FALLBACK)
    if not d:
        return out
    p = Path(d) / "src" / "font" / "lv_symbol_def.h"
    if not p.exists():
        return out
    txt = p.read_text(encoding="utf-8", errors="replace")
    # #define LV_SYMBOL_DOWNLOAD  "\xEF\x80\x99"
    for name, body in re.findall(r'#define\s+(LV_SYMBOL_\w+)\s+"((?:\\x[0-9A-Fa-f]{2})+)"', txt):
        raw = bytes(int(h, 16) for h in re.findall(r'\\x([0-9A-Fa-f]{2})', body))
        out[name] = raw.decode("utf-8", errors="replace")
    return out


C_ESCAPES = {'n': '\n', 't': '\t', 'r': '\r', '0': '\0',
             '"': '"', "'": "'", '\\': '\\'}


def strip_comments(s):
    return re.sub(r'/\*.*?\*/', '', s, flags=re.S)


def c_string_concat(decl, syms):
    """Join the adjacent string literals (and LV_SYMBOL_* macros) in `decl`."""
    out = []
    i = 0
    while i < len(decl):
        ch = decl[i]
        if ch == '"':
            j = i + 1
            buf = []
            while decl[j] != '"':
                if decl[j] == '\\':
                    # A C escape stands for one character; the document wants
                    # that character, not the two bytes that spell it. \\" is
                    # every quote in the document, so getting this wrong is
                    # not a corner case - it is the whole string.
                    buf.append(C_ESCAPES.get(decl[j + 1], decl[j + 1]))
                    j += 2
                    continue
                buf.append(decl[j])
                j += 1
            out.append("".join(buf))
            i = j + 1
            continue
        m = re.match(r'LV_SYMBOL_\w+', decl[i:])
        if m:
            sym = m.group(0)
            if sym not in syms:
                raise SystemExit(f"mkinputs: no value for {sym}")
            out.append(syms[sym])
            i += len(sym)
            continue
        i += 1
    return "".join(out)


def clock_doc():
    src = (ROOT / "panel" / "main" / "ui_clock.c").read_text()
    m = re.search(r'static const char DOC\[\]\s*=(.*?);\s*\n', src, flags=re.S)
    if not m:
        raise SystemExit("mkinputs: no DOC[] in panel/main/ui_clock.c")
    return c_string_concat(strip_comments(m.group(1)), symbols())


def main():
    outdir = Path(sys.argv[1] if len(sys.argv) > 1 else ".")
    outdir.mkdir(parents=True, exist_ok=True)

    doc = clock_doc()
    import json
    json.loads(doc)                      # it must still be a document
    (outdir / "clock.lumi.json").write_text(doc)

    keypad = (ROOT / "plugin" / "plugins" / "calculator" /
              "calculator.lumi.json").read_text()
    json.loads(keypad)
    (outdir / "keypad.lumi.json").write_text(keypad)

    # The synthetic wide screen, ~250 nodes, generated rather than found: no
    # document in this tree is that big, and the hypothesis under test is
    # stated about a screen that size. Its shape is deliberately ordinary -
    # rows of a label and a button, the two commonest nodes on any of the real
    # screens - so that what scales is the count and not the node kind.
    N = 83
    rows = []
    for i in range(N):
        rows.append({
            "type": "row", "width": "fill", "gap": "1mm", "children": [
                {"type": "label", "id": f"l{i}", "text": read("v"), "class": "sub",
                 "width": "fill"},
                {"type": "button", "id": f"b{i}", "width": "20mm", "height": "7mm",
                 "class": "go", "text": "go", "on": {"tap": {"emit": f"e.{i}"}}},
            ]})
    big = {"lumilang": 1, "id": "big",
           "classes": {"sub": {"font": "label", "color": "muted"},
                      "go": {"background-color": "accent", "border-radius": "1mm",
                             "color": "on-accent"}},
           "root": {"type": "col", "width": "fill", "height": "fill", "scroll": "y",
                    "gap": "1mm", "children": rows}}
    (outdir / "big.lumi.json").write_text(json.dumps(big, separators=(",", ":")))

    def nodes(n):
        return 1 + sum(nodes(k) for k in (n.get("children") or []))

    for name in ("clock", "keypad", "big"):
        d = json.loads((outdir / f"{name}.lumi.json").read_text())
        print(f"{name:8} {len(json.dumps(d, separators=(',', ':'))):6} bytes  "
              f"{nodes(d['root']):4} nodes")


if __name__ == "__main__":
    main()
