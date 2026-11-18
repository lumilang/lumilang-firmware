#!/usr/bin/env python3
"""gen_quirks OUTDIR: documents that probe the tokenizer's edges (part boundaries of 128 bytes, primitive limits, the
nesting stack, form feeds, newlines and escapes inside strings, trailing bytes); parse_diff compares every one of them old against new."""
import sys
from pathlib import Path
out = Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)
n = 0
def put(text, raw=False):
    global n
    (out / f"q{n:05d}.json").write_bytes(text if raw else text.encode("latin-1")); n += 1
# strings around the 128-byte part size, in a key, a value and an array, plain and with specials at the boundary
for L in list(range(120, 140)) + [254, 255, 256, 257, 383, 384, 385, 1000]:
    for fill in ("a", "\\n", "\\\\", "\\u00e9", "\n", "\t", "\x7f", "é"):
        s = (fill * L)[:L] if len(fill) == 1 else fill * (L // len(fill) + 1)
        for cut in (0, 1, 2):
            t = s[: max(0, len(s) - cut)]
            put('{"lumilang":1,"k":"%s"}' % t)
            put('{"%s":1}' % t)
            put('["%s","x"]' % t)
            put('{"a":["%s"],"b":{"%s":"%s"}}' % (t, t, t))
# an escape that ends exactly at the part boundary
for L in range(124, 132):
    for esc in ("\\n", "\\\\", '\\"', "\\u0041", "\\ud83d\\ude00"):
        put('{"k":"%s%s"}' % ("b" * L, esc))
        put('{"k":"%s%s%s"}' % ("b" * L, esc, "c" * 130))
# primitives around the limit of 128
for L in list(range(1, 6)) + list(range(120, 135)):
    for lead in ("1", "-1", "0", "t", "n", "f", "1e", "tr", "nul"):
        body = lead + "0" * max(0, L - len(lead)) if lead[0] in "-0123456789" else lead + "x" * max(0, L - len(lead))
        for tail in (",1]", "]", " ]", "\n]", "\f]", "}", ",", ""):
            put("[%s%s" % (body, tail))
            put('{"a":%s%s' % (body, tail.replace("]", "}")))
# the real keywords with every neighbour
for kw in ("true", "false", "null", "tru", "truee", "nul", "nulll", "fals", "falsee", "True", "-", "-0", "01", "1.", ".5", "1e5", "1E+5", "-1.5e-3", "0x10", "1 2", "1,2"):
    for ctx in ("[%s]", '{"a":%s}', "[%s,%s]", '{"a":%s,"b":%s}', "[ %s ]", "[\n%s\n]", "[%s\f]", "[\f%s]"):
        put(ctx % ((kw,) * ctx.count("%s")))
# nesting: the stack holds 2 * 32 + 2; objects cost two entries a level
for depth in range(28, 36):
    put("[" * depth + "]" * depth)
    put('{"a":' * depth + "1" + "}" * depth)
    put('{"a":' * depth + "[]" + "}" * depth)
    put('[{"a":' * (depth // 2) + "1" + "}]" * (depth // 2))
    put("[" * depth)
    put('{"a":' * depth)
    put('{"a":[' * (depth // 2) + "1" + "]}" * (depth // 2))
# structure quirks
for t in ["", " ", "\n", "{}", "[]", "{} ", "{}{}", "{}[]", "[]{}", "{} x", "{}\f", "\f{}", "{}\n\n{", "[1,]", "[,1]", "[1,,2]", "{\"a\":1,}", "{,}", "{\"a\"}", "{\"a\":}", "{\"a\" 1}", "{\"a\"::1}",
          "{\"a\":1 \"b\":2}", "[1 2]", "[\"a\" \"b\"]", "[\"a\",]", "{\"a\":\"b\",}", "[[],]", "[{},]", "{\"a\":{},}", "{\"a\":[],}", "{1:2}", "{a:1}", "[tru e]", "[true false]",
          "{\"a\":1}}", "[1]]", "{\"a\":1]", "[1}", "{\"a\":[1}}", "\ufeff{}", "\xef\xbb\xbf{}", "{\"\":1}", "{\"a\":\"\\", "{\"a\":\"\\\"", "{\"a\":\"\\\"}", "\"x\"", "1", "true", "{\"_a\":{\"b\":[1,2,{\"c\":\"d\"}]},\"e\":1}",
          "{\"_a\":1,\"_a\":2}", "{\"_a\":[}", "{\"_a\":\"\x01\"}", "{\"_a\":1e}", "{\"a\":\"x\",\"a\":\"y\"}", "{\"a\\u0062\":1,\"ab\":2}", "[\"\\u00\"]", "[\"\\x\"]", "[\"\\ud800\"]", "[\"\xc3\x28\"]", "[\"\xe2\x82\"]",
          "[\"\xf0\x9f\x98\x80\"]", "[\"\xed\xa0\x80\"]", "[\"\x00\"]", "[\"\x1f\"]", "[\"\x7f\"]", "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"label\",\"text\":\"{a} {b}\"}]}}"]:
    put(t.encode("latin-1") if any(ord(c) > 255 for c in t) is False else t.encode("utf-8"), raw=True)
print("wrote", n, "documents to", out)
# a string near the pool's 65,535-byte limit: where the gather refuses is a part boundary, which a piece must not move
for L in list(range(65380, 65420)) + list(range(65500, 65560, 3)):
    put('{"k":"%s"}' % ("a" * L))
    put('{"%s":1}' % ("b" * L))
    put('["%s","%s"]' % ("c" * (L // 2), "d" * (L // 2)))
    put('{"k":"%s\\n%s"}' % ("e" * (L // 2), "f" * (L // 2 - 2)))
print("wrote", n, "documents in all")
