#!/usr/bin/env python3
"""msgcheck - a warning or error a person or agent reads, held to BIZ-2.

    python3 tools/msgcheck.py check            fail on a message over the
                                               rules and not in the baseline,
                                               or a baselined one now gone
    python3 tools/msgcheck.py count            messages and breaches per source
    python3 tools/msgcheck.py list [--bad] [--source S]
                                               one line per message
    python3 tools/msgcheck.py record           drop baseline entries that no
                                               longer breach (never adds)
    python3 tools/msgcheck.py selftest         prove each rule fires

The standard is `lumilang-tools/MESSAGES.md`. Machine-judged here, on the first
line of a message (a format conversion or `{field}` is one word):
  long    its first sentence, what and why, over 25 words
  fix     the rest of the line, the fix, over 15 words
  jargon  a C function or LVGL/ESP-IDF symbol, a register id, an F-code or
          an issue number (an id belongs in a field of its own)
Plain English, units, hedging, severity and the fix being one action are
judged by the PR's review: "may" is as often permission as doubt.

Read from: LUMILOG(W|E) in panel/main (code F<n>), ESP_LOGW/E in panel/ and
plugin/ C, Finding(...) in lumilang/uicheck.py (code: its rule), sys.exit /
SystemExit / stderr prints / die() in tools/*.py and lumilang/*.py, and `>&2`
echo/printf and die/refuse lines in labctl, lab and .githooks/pre-push.

Baseline `tools/msg-baseline.json`: {key: reason}. A new breach is fixed, or
added by hand with a reason the PR's review approves; `record` only removes.
Exits 0 clean, 1 on a breach or a stale entry.
"""

import argparse
import ast
import json
import re
import sys
import subprocess
import tempfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MAX_WORDS, FIX_WORDS = 25, 15
PREFIX = re.compile(r"^[\w.-]+: (?=\S)")
SENTENCE = re.compile(r"(?<=[.!?])\s+(?=[A-Z`(])")

SKIP = ("managed_components/", "/build/", "/sets/", "node_modules/", "/generated/", "/test/")
CONV = re.compile(r"%(?:%|[-+ #0]*(?:\*|\d+)?(?:\.(?:\*|\d+))?(?:hh|h|ll|l|z|j|t|L)?[diouxXeEfgGcsp])"
                  r"|%\" PRI\w+ \"")
LUMILOG = re.compile(r"\bLUMILOG\(\s*([EW])\s*,\s*(\d+)\s*,")
ESPLOG = re.compile(r"\bESP_LOG([EW])\s*\(\s*[\w\"]+\s*,")
LIT = re.compile(r'\s*(?:PRI\w+\s*)?"((?:[^"\\]|\\.)*)"')
SH = re.compile(r"""^\s*(?:(?:echo|printf)\s+(?:-[ne]+\s+)?(["'])(.*?)\1.*>&2"""
                r"""|(?:die|refuse|fail)\s+(["'])(.*?)\3)""")
SYMBOL = re.compile(r"\b(?:lv|luminode|esp|ESP|heap_caps|xTask|xQueue|vTask|lumilang|mqtt)_\w+"
                    r"|\b[a-z][a-z0-9]*_[a-z0-9_]+\(\)?|\bF\d{1,3}\b|(?<![\w$])#\d+\b")
PY_DIE = {"die", "fail", "refuse", "error"}


def reg_ids(root):
    """Prefixes of the register's ids, so `UTF-8` is not read as one."""
    text = (root / "requirements.yml").read_text() if (root / "requirements.yml").exists() else ""
    pre = sorted(set(re.findall(r"^\s*- id: ([A-Z]+)-\d+", text, re.M)))
    return re.compile(r"(?<![/\w-])(?:%s)-\d+\b(?!\.md)" % "|".join(pre)) if pre else None


def words(line):
    line = CONV.sub(" X ", line.replace("%%", "%"))
    return [w for w in line.split() if re.search(r"[\w{}]", w)]


class Msg:
    def __init__(self, source, where, text, code=""):
        self.source, self.where, self.text, self.code = source, where, text, code
        self.main = text.strip().split("\n")[0].strip()
        self.body = PREFIX.sub("", self.main)  # the location before it does not count

    def key(self):
        return "%s::%s" % (self.where.split(":")[0], self.code or self.main)

    def breaches(self, ids):
        out = []
        head, fix = (SENTENCE.split(self.body, 1) + [""])[:2]
        if len(words(head)) > MAX_WORDS:
            out.append("long")
        if len(words(fix)) > FIX_WORDS:
            out.append("fix")
        m = SYMBOL.search(self.body) or (ids.search(self.body) if ids else None)
        if m:
            out.append("jargon:" + m.group(0))
        return out


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": "\n", "t": " "}.get(m.group(1), m.group(1)), s)


def c_literal(src, at):
    text = ""
    while (lit := LIT.match(src, at)):
        text += unescape(lit.group(1))
        at = lit.end()
    return text


def tracked(root):
    r = subprocess.run(["git", "ls-files", "-z"], cwd=root, capture_output=True, text=True)
    if r.returncode:
        sys.exit("msgcheck: git ls-files failed in %s, so no message was read: %s" % (root, r.stderr.strip()))
    return [f for f in r.stdout.split("\0") if f and not any(s in "/" + f for s in SKIP)]


def files(root, suffixes, under):
    for rel in tracked(root):
        if rel.split("/")[0] in under and rel.endswith(suffixes):
            yield root / rel, rel


def from_c(root):
    for p, rel in files(root, (".c", ".h", ".inc"), ("panel", "plugin", "lumilang")):
        yield from _c_file(p, rel)


def _c_file(p, rel):
    src = p.read_text(errors="replace")
    for m in LUMILOG.finditer(src):
        yield Msg("panel-flog", "%s:%d" % (rel, src.count("\n", 0, m.start()) + 1),
                  c_literal(src, m.end()), "F" + m.group(2))
    for m in ESPLOG.finditer(src):
        text = c_literal(src, m.end())
        if text:
            yield Msg("panel-log", "%s:%d" % (rel, src.count("\n", 0, m.start()) + 1), text)


def py_text(node):
    """The literal a message is built from; a substituted value is `{}`."""
    if isinstance(node, ast.Constant) and isinstance(node.value, str):
        return node.value
    if isinstance(node, ast.JoinedStr):
        return "".join(v.value if isinstance(v, ast.Constant) else "{}" for v in node.values)
    if isinstance(node, ast.BinOp) and isinstance(node.op, (ast.Add, ast.Mod)):
        left = py_text(node.left)
        if isinstance(node.op, ast.Mod):
            return left
        right = py_text(node.right)
        return None if left is None and right is None else (left or "{}") + (right or "{}")
    return None


def _py_message(call):
    """(text, code) when `call` emits a message, else None."""
    f = call.func
    name = f.id if isinstance(f, ast.Name) else f.attr if isinstance(f, ast.Attribute) else ""
    args = call.args
    if name == "Finding" and len(args) >= 4:
        code = args[1].value if isinstance(args[1], ast.Constant) else ""
        return py_text(args[3]), code
    stderr = any(k.arg == "file" and ast.unparse(k.value) == "sys.stderr" for k in call.keywords)
    if (name in ("exit", "SystemExit") or name in PY_DIE or (name == "print" and stderr)) and args:
        return py_text(args[0]), ""
    return None


def from_py(root):
    for p, rel in files(root, (".py",), ("tools", "lumilang")):
        if rel.count("/") != 1 or p.name.startswith("test_"):
            continue  # top-level tools only; tests print what they assert on
        try:
            tree = ast.parse(p.read_text())
        except SyntaxError:
            continue
        for node in ast.walk(tree):
            if isinstance(node, ast.Call) and (got := _py_message(node)) and got[0]:
                src = "uicheck" if p.name == "uicheck.py" else "tools"
                yield Msg(src, "%s:%d" % (rel, node.lineno), got[0], got[1])


def from_sh(root):
    hook = root / ".githooks/pre-push"
    if not hook.exists():
        return
    for number, line in enumerate(hook.read_text().splitlines(), 1):
        said = SH.match(line)
        if said and (text := said.group(2) or said.group(4)) and not text[0].isspace():  # a continuation is detail
            yield Msg("shell", ".githooks/pre-push:%d" % number, re.sub(r"\$\{?\w+\}?", "{}", text))


def messages(root=ROOT):
    return list(from_c(root)) + list(from_py(root)) + list(from_sh(root))


def breaches(root=ROOT, msgs=None):
    ids, out = reg_ids(root), {}
    for m in messages(root) if msgs is None else msgs:
        if b := m.breaches(ids):
            out.setdefault(m.key(), (m, b))
    return out


def load(root):
    path = root / "tools" / "msg-baseline.json"
    return json.loads(path.read_text()) if path.exists() else {}


def cmd_check(a):
    msgs = messages(a.root)
    now, base = breaches(a.root, msgs), load(a.root)
    new = [(m, b) for k, (m, b) in sorted(now.items()) if k not in base]
    gone = sorted(k for k in base if k not in now)
    for m, b in new:
        print("NEW %s %s [%s]\n    %s" % (m.where, m.code, ", ".join(b), m.main))
    for k in gone:
        print("GONE %s: it meets the standard now; run `msgcheck.py record`" % k)
    if new:
        print("\n%d message(s) break lumilang-tools/MESSAGES.md: what and why in at most %d words, "
              "then a fix of at most %d, with no code names or ids. Shorten them." % (len(new), MAX_WORDS, FIX_WORDS))
        print("An exception: its key and reason in tools/msg-baseline.json, approved in the PR's review.")
    print("msgcheck: %d messages, %d baselined, %d new, %d gone" % (len(msgs), len(base), len(new), len(gone)))
    return 1 if new or gone else 0


def cmd_count(a):
    msgs = messages(a.root)
    total, bad, rules = Counter(m.source for m in msgs), Counter(), ("long", "fix", "jargon")
    for m, b in breaches(a.root, msgs).values():
        for r in b:
            bad[(m.source, r.split(":")[0])] += 1
    print("%-11s %5s %5s %5s %6s %5s" % ("source", "msgs", *rules, "coded"))
    for s in sorted(total):
        coded = sum(1 for m in msgs if m.source == s and m.code)
        print("%-11s %5d %5d %5d %6d %5d" % (s, total[s], *(bad[(s, r)] for r in rules), coded))
    return 0


def cmd_list(a):
    ids = reg_ids(a.root)
    for m in messages(a.root):
        b = m.breaches(ids)
        if (a.bad and not b) or (a.source and m.source != a.source):
            continue
        print("%-40s %-9s %2dw %-18s %s" % (m.where, m.code, len(words(m.main)), ",".join(b), m.main))
    return 0


def cmd_record(a):
    now, base = breaches(a.root), load(a.root)
    kept = {k: v for k, v in base.items() if k in now}
    (a.root / "tools" / "msg-baseline.json").write_text(json.dumps(kept, indent=1, sort_keys=True) + "\n")
    print("msgcheck: %d entries kept, %d removed; a new one is added by hand, with its reason"
          % (len(kept), len(base) - len(kept)))
    return 0


def _fixture(root, tool):
    (root / "panel/main").mkdir(parents=True, exist_ok=True)
    (root / "tools").mkdir(exist_ok=True)
    (root / "requirements.yml").write_text("  - id: CAP-6\n")
    (root / "panel/main/x.c").write_text(
        'LUMILOG(W, 7, "lv_obj_create failed");\nFLOG(E, 8, "image too big; shown as a box");\n'
        'ESP_LOGW(TAG, "see CAP-6 for why");\nESP_LOGE(TAG, "UTF-8 name too long. Fix it.");\n'
        'ESP_LOGW(TAG, "a fix too long. Then %s");\n' % " ".join(["w"] * 16))
    (root / "tools/t.py").write_text(tool)
    subprocess.run(["git", "init", "-q"], cwd=root, check=True)
    subprocess.run(["git", "add", "-A"], cwd=root, check=True)


def cmd_selftest(_a):
    long = " ".join(["w"] * 26)
    with tempfile.TemporaryDirectory() as d:
        root = Path(d)
        _fixture(root, "import sys\nsys.exit(f'%s')\n" % long)
        got = {k: b for k, (m, b) in breaches(root).items()}
        want = {"panel/main/x.c::F7": ["jargon:lv_obj_create"],
                "panel/main/x.c::see CAP-6 for why": ["jargon:CAP-6"],
                "panel/main/x.c::a fix too long. Then " + " ".join(["w"] * 16): ["fix"],
                "tools/t.py::" + long: ["long"]}
        assert got == want, got
        (root / "tools/msg-baseline.json").write_text(json.dumps({k: "selftest" for k in want}))
        ns = argparse.Namespace(root=root)
        assert cmd_check(ns) == 0
        _fixture(root, "import sys\nsys.exit('short')\n")
        assert cmd_check(ns) == 1, "a baselined message that went away must fail"
        (root / "tools/msg-baseline.json").write_text("{}")
        assert cmd_check(ns) == 1, "a new breach must fail"
    print("msgcheck selftest: ok")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog=__doc__.split("\n", 2)[2])
    ap.add_argument("--root", type=Path, default=ROOT, help=argparse.SUPPRESS)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("check").set_defaults(fn=cmd_check)
    sub.add_parser("count").set_defaults(fn=cmd_count)
    li = sub.add_parser("list")
    li.add_argument("--bad", action="store_true")
    li.add_argument("--source")
    li.set_defaults(fn=cmd_list)
    sub.add_parser("record").set_defaults(fn=cmd_record)
    sub.add_parser("selftest").set_defaults(fn=cmd_selftest)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
