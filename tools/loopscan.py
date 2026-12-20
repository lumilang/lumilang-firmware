#!/usr/bin/env python3
"""loopscan - loop nesting per C function, across calls, held against its `@cost` line.

    loopscan.py scan [FILE ...] [--calls N] [--json]   every function that loops or calls one that does
    loopscan.py check                                  the renderer against tools/loopscan-baseline.txt
    loopscan.py record                                 drop baseline entries that are now annotated
    loopscan.py selftest                               break it, and confirm each break is caught

A function in FILES that holds a loop, or calls one that does, states its cost in the comment block
directly above it: `/* @cost O(shapes) per patch; shapes <= 1024 */` - the variable, the event, the
bound. The declared degree is that of the O(...) body: factors add, a sum takes its largest term, a
number or a log is 0, `n^2` is 2. The scanned degree is the deepest loop nesting, a call inside a
loop adding its callee's degree (declared if the callee has a `@cost`, else scanned, `--calls`
levels down); a `#define NAME(...) for (...)` is a loop where it is used; FILES are one unit, as lumilang.c's
amalgamation is, a function defined in both arms of an #if counts its worst body, and a call inside a
recursion cycle adds nothing. A loop adds
nothing when its test has an `&&` term `i < C` (C an integer up to 64, a #define of one, or a
sizeof count), counts down from such a C, or is `do ... while (0)`.

`check` fails on: a looping function with no `@cost` that is not in the baseline; a declared degree
below the scanned one with no `bounded: <why>` in the line; a `@cost` with no O(...) or no `per
<event>`; a baseline entry that is annotated, no longer loops, or is gone. `record` only removes
entries (it writes the first baseline when there is none). A raise is a hand-added baseline line
carrying `# <reason>`, approved in its PR's review. `HELD` names a function whose understated `@cost`
waits, with its reason, on the open PRs that edit its file; `check` fails once an entry needs none.

Not seen: function pointers, a macro that loops without being a `#define NAME(...) for (...)`, callees
outside FILES (luminode_get walks a node's <= 48 keys). Engine chosen against clang-tidy, lizard -ENS, Infer and pmccabe
(~/research/complexity-scan-2026-10-06.md): none reports loop depth alone.

@req CI-26
"""
import argparse
import json
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MAIN = ROOT / "lumilang" / "engine"
BASELINE = ROOT / "tools" / "loopscan-baseline.txt"
CONST_MAX = 64

KEYWORDS = {"if", "else", "for", "while", "do", "switch", "case", "default", "return", "break",
            "continue", "goto", "sizeof", "typeof", "__typeof__", "_Alignof", "alignof", "_Static_assert",
            "__attribute__", "__builtin_expect", "defined", "static_assert", "offsetof"}
# A C token with the space before it in one match; identifiers first, as most tokens are (only alternatives that
# can begin alike are ordered: comments before `/`, strings and numbers before `.`), and the last takes no space.
SPACED_TOKEN = re.compile(r"""(?P<ws>\s*)(?:
    (?P<id>[A-Za-z_]\w*)
  | (?P<num>\.?\d(?:[\w.]|[eEpP][+-])*)
  | (?P<lc>//[^\n]*)
  | (?P<bc>/\*.*?\*/)
  | (?P<str>"(?:\\.|[^"\\\n])*")
  | (?P<chr>'(?:\\.|[^'\\\n])*')
  | (?P<op>->|\+\+|--|<<=|>>=|<=|>=|==|!=|&&|\|\||<<|>>|[-+*/%&|^]=|\.\.\.|::|\S))""", re.S | re.X)
SPACED_KINDS = {number: name for name, number in SPACED_TOKEN.groupindex.items()}


def default_files():
    return sorted([MAIN / "lumilang.c", MAIN / "lumilang_internal.h", *MAIN.glob("lumilang_*.inc")])


# ---------------------------------------------------------------- reading

DEFINE = re.compile(r"#\s*define\s+([A-Z_][A-Z0-9_]*)\s+\(?\s*(\d+[uU]?|sizeof\b)")
LOOP_MACRO = re.compile(r"#\s*define\s+([A-Z_][A-Z0-9_]*)\([^)]*\)\s*(?:\\\n\s*)?(?:for|while)\s*\(")


def lex(text, defines=None):
    """Tokens as (kind, text, line) with preprocessor lines dropped; comments as (first, last, text).
    `defines` collects `#define NAME <integer>` (and NAME -> "sizeof" for a table's element count), and
    NAME -> "loop" for a function-like macro that expands to a `for` or `while` (LUMIV_FOREACH)."""
    defines = {} if defines is None else defines
    tokens, comments, line, start, length = [], [], 1, 0, len(text)
    while start < length:   # `start` is where a line begins
        hash_at = start
        while hash_at < length and text[hash_at] in " \t":
            hash_at += 1
        if hash_at < length and text[hash_at] == "#":
            start, newlines = directive(text, hash_at, defines)
            line += newlines
            continue
        at_line_start, resume = True, length
        for token in SPACED_TOKEN.finditer(text, start):   # one regex pass, each token with the space before it
            groups = token.groups()
            space = groups[0]
            if "\n" in space:
                line += space.count("\n")
                at_line_start = True
            kind, value = SPACED_KINDS[token.lastindex], groups[token.lastindex - 1]
            if kind == "bc":
                newlines = value.count("\n")
                comments.append((line, line + newlines, value))
                line += newlines
            elif at_line_start and value == "#":
                resume = token.start(token.lastindex)
                break
            elif kind == "lc":
                comments.append((line, line, value))
                at_line_start = False
            else:
                tokens.append((kind, value, line))
                at_line_start = False
        start = resume
    return tokens, comments


def directive(text, j, defines):
    """(end, newlines) of the directive at j, its continuations and comments included; a #define of an
    integer or a sizeof count, or a macro that is a loop, is kept in `defines`."""
    found = DEFINE.match(text, j) or LOOP_MACRO.match(text, j)
    if found:
        defines[found.group(1)] = found.group(2) if found.re is DEFINE else "loop"
    n, start = len(text), j
    while j < n and text[j] != "\n":
        if text[j] == "\\" and j + 1 < n and text[j + 1] == "\n":
            j += 1
        elif text.startswith("/*", j):
            j = text.find("*/", j) + 1
        j += 1
    return j, text.count("\n", start, j)


_PAIRS = {"(": ")", "[": "]", "{": "}"}
_closes = (None, {})   # the last token list's bracket pairs: its callers ask about one list many times in a row


def match_close(toks, i):
    """Index of the bracket closing toks[i]: brackets of its own kind nest, others are ignored; unclosed, the last."""
    global _closes
    if _closes[0] is not toks:
        closes, open_at = {}, {kind: [] for kind in _PAIRS}
        shut = {close: kind for kind, close in _PAIRS.items()}
        for index, token in enumerate(toks):
            text = token[1]
            if text in open_at:
                open_at[text].append(index)
            elif text in shut and open_at[shut[text]]:
                closes[open_at[shut[text]].pop()] = index
        _closes = (toks, closes)
    return _closes[1].get(i, len(toks) - 1)


def definitions(toks):
    """(name, first token, body open, body close) for every function defined at file scope."""
    out, start, i = [], 0, 0
    while i < len(toks):
        t = toks[i][1]
        if t in ";" or (i == start and is_region_mark(toks, i)):
            start = i + 1
        elif t in "([":
            i = match_close(toks, i)
        elif t == "{":
            end = match_close(toks, i)
            name = fn_name(toks[start:i])
            if name:
                out.append((name, start, i, end))
            i = end
            start = i + 1
        i += 1
    return out


def is_region_mark(tokens, index):
    """A `NAME_BEGIN` or `NAME_END` pragma macro alone on its line ends what is above it, as a `;` would."""
    return tokens[index][0] == "id" and tokens[index][1].endswith(("_BEGIN", "_END")) and index + 1 < len(tokens) \
        and tokens[index + 1][2] > tokens[index][2]


def fn_name(decl):
    """The defined function's name, or None for an initializer, a struct, or anything else."""
    if not decl or decl[-1][1] != ")" or any(t[1] == "=" for t in decl):
        return None
    if decl[0][1] in ("struct", "union", "enum", "typedef") and not any(t[1] == "(" for t in decl[:3]):
        return None
    k = name_index(decl)
    if k < 0 or decl[k][0] != "id" or decl[k][1] in KEYWORDS:
        return None
    return decl[k][1]


def name_index(decl):
    """Index of the token before the parameter list: trailing `__attribute__((...))` groups skipped."""
    k = len(decl) - 1
    while k >= 0 and decl[k][1] == ")":
        k = open_of(decl, k) - 1
        if k >= 0 and decl[k][1] == "__attribute__":
            k -= 1
            continue
        break
    return k


def open_of(decl, k):
    """Index of the `(` matching the `)` at k, walking back."""
    depth = 0
    for j in range(k, -1, -1):
        depth += decl[j][1] == ")"
        depth -= decl[j][1] == "("
        if depth == 0:
            return j
    return 0


# ---------------------------------------------------------------- loops and calls in one body

class Body:
    def __init__(self, toks, defines=None):
        self.t = toks
        self.defines = defines or {}
        self.depth = 0          # loops counted
        self.max = 0
        self.calls = []         # (callee, loop depth, line)

    def stmts(self, i, end):
        while i < end:
            i = self.stmt(i, end)
        return i

    def stmt(self, i, end):
        t = self.t
        while i + 1 < end and t[i][0] == "id" and t[i + 1][1] == ":" and t[i][1] not in KEYWORDS:
            i += 2                                          # a label
        if i >= end:
            return i
        k = t[i][1]
        handler = {"{": self.block, "case": self.case, "default": self.case, "for": self.looped, "while": self.looped,
                   "do": self.do, "if": self.branch, "switch": self.branch, "else": self.orphan_else}.get(k, self.plain)
        if self.defines.get(k) == "loop" and i + 1 < end and t[i + 1][1] == "(":
            handler = self.looped                           # LUMIV_FOREACH(it, parent) stmt: a loop with no bound
        return handler(i, end)

    def block(self, i, end):
        j = match_close(self.t, i)
        self.stmts(i + 1, j)
        return j + 1

    def case(self, i, end):
        while i < end and self.t[i][1] != ":":
            i += 1
        return i + 1

    def looped(self, i, end):
        t, k = self.t, self.t[i][1]
        p = match_close(t, i + 1)
        if self.defines.get(k) == "loop":
            self.expr(i + 2, p)                             # the macro's arguments are read once, outside it
            return self.loop(True, lambda: self.stmt(p + 1, end))
        counts = not self.literal_bound(i + 1, p, k)
        head = i + 2
        if k == "for":                                      # the init clause runs once, outside the loop
            head = next((j for j in range(i + 2, p) if t[j][1] == ";"), p)
            self.expr(i + 2, head)
        return self.loop(counts, lambda: (self.expr(head, p), self.stmt(p + 1, end))[1])

    def do(self, i, end):
        t = self.t
        j = Body(t, self.defines).stmt(i + 1, end)          # the `while` after the body
        p = match_close(t, j + 1) if j + 1 < end else j
        once = p == j + 3 and t[j + 2][1] == "0"
        self.loop(not once, lambda: self.stmt(i + 1, j))
        self.expr(j + 2, p)
        return p + 2

    def branch(self, i, end):
        p = match_close(self.t, i + 1)
        self.expr(i + 2, p)
        j = self.stmt(p + 1, end)
        if j < end and self.t[j][1] == "else":
            j = self.stmt(j + 1, end)
        return j

    def orphan_else(self, i, end):                          # reached only through malformed input
        return self.stmt(i + 1, end)

    def plain(self, i, end):
        t, j = self.t, i
        while j < end and t[j][1] != ";":
            if t[j][1] in "([{":
                c = match_close(t, j)
                self.expr(j, c + 1)
                j = c + 1
                continue
            self.expr(j, j + 1)
            j += 1
        return j + 1

    def loop(self, counts, fn):
        self.depth += counts
        self.max = max(self.max, self.depth)
        r = fn()
        self.depth -= counts
        return r

    def literal_bound(self, p0, p1, kw):
        """A test with an `&&` term `i < C`: C an integer up to CONST_MAX, a #define of one, or a sizeof count."""
        seg = [x[1] for x in self.t[p0 + 1:p1]]
        if kw == "for":
            semis = [k for k, s in enumerate(seg) if s == ";"]
            if len(semis) != 2:
                return False
            init, seg = seg[:semis[0]], seg[semis[0] + 1:semis[1]]
            if self.counts_down(init, seg):
                return True
        return any(len(t) >= 3 and t[1] in ("<", "<=") and self.const_value(t[2:]) for t in and_terms(seg))

    def counts_down(self, init, cond):
        """`i = C` or `i = C - 1` with the test `i >= 0` or `i > 0`."""
        if "=" not in init or cond[1:] not in ([">=", "0"], [">", "0"]):
            return False
        rhs = init[init.index("=") + 1:]
        return rhs[1:] in ([], ["-", "1"]) and self.const_value(rhs[:1])

    def const_value(self, rhs):
        if rhs[0] == "sizeof":
            return True
        if len(rhs) != 1:
            return False
        v = self.defines.get(rhs[0], rhs[0])
        if v == "sizeof":
            return True
        return bool(re.fullmatch(r"\d+[uU]?", v)) and int(v.rstrip("uU")) <= CONST_MAX

    def expr(self, i, end):
        t = self.t
        for j in range(i, end):
            if t[j][0] == "id" and j + 1 < len(t) and t[j + 1][1] == "(" and t[j][1] not in KEYWORDS \
                    and (j == 0 or t[j - 1][1] not in (".", "->")):
                self.calls.append((t[j][1], self.depth, t[j][2]))


def and_terms(seg):
    """A test's tokens split at its top-level `&&`."""
    terms, cur, depth = [], [], 0
    for s in seg:
        depth += s in ("(", "[")
        depth -= s in (")", "]")
        if s == "&&" and depth == 0:
            terms.append(cur)
            cur = []
        else:
            cur.append(s)
    return terms + [cur]


# ---------------------------------------------------------------- the unit

COST = re.compile(r"@cost\b(?P<rest>[^\n*]*(?:\*(?!/)[^\n*]*)*)")


def degree(expr):
    """The polynomial degree of a big-O body: a sum takes its largest term, a product adds its factors'; a number
    or a log is 0, any other name 1, `n^2`/`n²` 2."""
    toks = re.findall(r"\d+(?:\.\d+)?|[A-Za-z_][A-Za-z0-9_.]*|[()+x×·*^²³]", expr.replace("**", "^"))
    pos = [0]

    def peek():
        return toks[pos[0]] if pos[0] < len(toks) else None

    def take():
        pos[0] += 1
        return toks[pos[0] - 1]

    def total():
        best = product()
        while peek() == "+":
            take()
            best = max(best, product())
        return best

    def product():
        d = power()
        while peek() in ("x", "×", "·", "*"):
            take()
            d += power()
        return d

    def group():
        d = total()
        if peek() == ")":
            take()
        return d

    def factor():
        t = take() if peek() else ""
        if t == "(":
            return group()
        if t.startswith("log"):                             # log n and log(n) are 0
            if peek() == "(":
                take()
                group()
            elif peek() and peek() not in ("+", ")", "x", "×", "·", "*"):
                take()
            return 0
        return 0 if re.fullmatch(r"[\d.]+", t or "0") else 1

    def power():
        d = factor()
        if peek() == "^":
            take()
            e = take() if peek() else "1"
            return d * (int(e) if e.isdigit() else 1)
        if peek() in ("²", "³"):
            return d * (2 if take() == "²" else 3)
        return d

    return total()


def parse_cost(line):
    """(degree, problem) for one @cost line."""
    m = re.match(r"\s*O\((.*?)\)(?=\s|;|$)", line)
    if not m:
        return None, "no O(...)"
    if not re.search(r"\bper\s+\w", line):
        return degree(m.group(1)), "no `per <event>`"
    return degree(m.group(1)), None


def scan(files, call_levels=2):
    """Every function in `files`, one unit: name -> record."""
    fns, defines, units = {}, {}, []
    for f in files:
        units.append((f, *lex(Path(f).read_text(errors="replace"), defines)))
    for f, toks, comments in units:
        above = {}
        for c0, c1, s in comments:
            above.setdefault(c1, []).append((c0, s))
        rel = str(Path(f).resolve().relative_to(ROOT)) if Path(f).resolve().is_relative_to(ROOT) else str(f)
        for name, start, op, close in definitions(toks):
            b = Body(toks, defines)
            b.stmts(op + 1, close)
            first = toks[start][2]
            cost = cost_above(above, first)
            declared, problem = parse_cost(cost) if cost is not None else (None, None)
            r = {"name": name, "file": rel, "line": first, "depth": b.max,
                 "calls": b.calls, "cost": cost, "declared": declared, "problem": problem,
                 "bounded": bool(cost and re.search(r"\bbounded:\s*\S", cost))}
            fns[name] = twin(fns[name], r) if name in fns else r
    comp = sccs(fns)
    memo = {}
    for r in fns.values():
        r["degree"], r["via"] = effective(fns, r["name"], call_levels, memo, comp)
        r["loops"] = r["depth"] > 0 or r["degree"] > 0
        r["inner"] = sorted({c for c, d, _ in r["calls"] if r["depth"] and d == r["depth"]})
    return fns


def twin(a, b):
    """One function defined in both arms of an #if: the worst of its bodies, at the first one unless only the
    second carries the `@cost`."""
    if a["cost"] is None and b["cost"] is not None:
        a, b = b, a
    return {**a, "depth": max(a["depth"], b["depth"]), "calls": a["calls"] + b["calls"]}


def cost_above(above, first):
    """The `@cost` text in the contiguous comment block ending on the line before `first`, or None."""
    cost, ln = None, first - 1
    while ln in above:
        c0, s = above[ln][0]
        m = COST.search(s)
        if m and cost is None:                              # the nearest one wins
            cost = m.group("rest").strip().rstrip("*/").strip()
        ln = c0 - 1
    return cost


def sccs(fns):
    """Call-graph component of each function (Tarjan): a call inside one is recursion, which adds no degree -
    a recursive-descent parser's loops share one token stream."""
    index, low, comp, stack, on, n = {}, {}, {}, [], set(), [0]
    edges = {f: sorted({c for c, _, _ in r["calls"] if c in fns}) for f, r in fns.items()}

    def visit(v):
        work = [(v, iter(edges[v]))]
        index[v] = low[v] = n[0]
        n[0] += 1
        stack.append(v)
        on.add(v)
        while work:
            u, it = work[-1]
            w = next(it, None)
            if w is None:
                work.pop()
                if work:
                    low[work[-1][0]] = min(low[work[-1][0]], low[u])
                if low[u] == index[u]:
                    while True:
                        x = stack.pop()
                        on.discard(x)
                        comp[x] = u
                        if x == u:
                            break
            elif w not in index:
                index[w] = low[w] = n[0]
                n[0] += 1
                stack.append(w)
                on.add(w)
                work.append((w, iter(edges[w])))
            elif w in on:
                low[u] = min(low[u], index[w])
    for f in fns:
        if f not in index:
            visit(f)
    return comp


def effective(fns, name, levels, memo, comp):
    """(degree, call that sets it) - a callee counts its declared degree, else its own scan."""
    key = (name, levels)
    if key in memo:
        return memo[key]
    r = fns[name]
    best, via = r["depth"], None
    for callee, d, line in r["calls"]:
        if callee not in fns or comp[callee] == comp[name]:
            continue
        c = fns[callee]
        if c["declared"] is not None:
            cd = c["declared"]
        elif levels > 0:
            cd = effective(fns, callee, levels - 1, memo, comp)[0]
        else:
            cd = c["depth"]
        if d + cd > best:
            best, via = d + cd, f"{callee}@{line} (+{d} loop{'s' * (d != 1)})"
    memo[key] = (best, via)
    return memo[key]


# A cost line that declares one degree below what the scan now counts, in a file whose open PRs edit it, is held
# here with its reason until they land (name -> reason). `check` fails once an entry needs no holding.
NESTED_GROUP = "lumilang_shapes.inc's nested-group cost lines are edited by open PRs; LUMIV_FOREACH is counted from round 7"
HELD = {"shapes_count": NESTED_GROUP, "shapes_repeat": NESTED_GROUP, "shapes_children": NESTED_GROUP}


def understated(function):
    """Whether a function's `@cost` declares a degree below the scan's, with no `bounded:` to say why."""
    return (function["cost"] is not None and not function["problem"] and function["declared"] < function["degree"]
            and not function["bounded"])


def function_finding(function, baseline, held):
    """What `check` refuses of one function, or None."""
    at, depth = f"{function['file']}:{function['line']}: {function['name']}", f"loop depth {function['depth']}"
    if function["cost"] is None:
        if not function["loops"] or function["name"] in baseline:
            return None
        via = f", degree {function['degree']} via {function['via']}" if function["via"] else ""
        return (f"{at}: loops ({depth}{via}) and has no @cost. Add one line above it: "
                "`/* @cost O(<variable>) per <event>; <variable> <= <bound> */`.")
    if function["problem"]:
        return (f"{at}: `@cost {function['cost']}` has {function['problem']}; "
                "write `O(<variable>) per <event>; <bound>`.")
    if understated(function) and function["name"] not in held:
        via = f", via {function['via']}" if function["via"] else ""
        return (f"{at}: declares degree {function['declared']} but scans {function['degree']} ({depth}{via}). Fix the "
                "declaration, or say why the inner loop is small with `; bounded: <why>`.")
    return None


def list_findings(functions, baseline, held):
    """The baseline and the held list: an entry that is gone, or needs no entry now."""
    errors = []
    for name in sorted(baseline):
        function = functions.get(name)
        if function is None:
            errors.append(f"baseline: {name} no longer exists; delete its line (`loopscan.py record`).")
        elif function["cost"] is not None or not function["loops"]:
            errors.append(f"baseline: {name} ({function['file']}:{function['line']}) needs no entry now; "
                          "`loopscan.py record`.")
    for name in sorted(held):
        if name not in functions or not understated(functions[name]):
            errors.append(f"held: {name} needs no holding now; delete it from HELD ({held[name]}).")
    return errors


def findings(functions, baseline, held=None):
    """Every problem `check` refuses, against the baseline set of function names and the held ones."""
    held = held or {}
    in_order = sorted(functions.values(), key=lambda function: (function["file"], function["line"]))
    found = [function_finding(function, baseline, held) for function in in_order]
    return [error for error in found if error] + list_findings(functions, baseline, held)


def read_baseline(path=BASELINE):
    out = {}
    for ln in path.read_text().splitlines():
        s = ln.split("#", 1)[0].strip()
        if s:
            out[s] = ln
    return out


# ---------------------------------------------------------------- commands

def cmd_scan(a):
    fns = scan(a.files or default_files(), a.calls)
    rows = [r for r in fns.values() if r["loops"]]
    rows.sort(key=lambda r: (-r["degree"], -r["depth"], r["file"], r["line"]))
    if a.json:
        print(json.dumps(rows, indent=1, default=list))
        return 0
    for r in rows:
        print(f"{r['file']}:{r['line']}  {r['name']}  depth {r['depth']}  degree {r['degree']}"
              + (f"  via {r['via']}" if r["via"] else "")
              + (f"  @cost {r['cost']}" if r["cost"] is not None else "  (no @cost)"))
        if r["inner"]:
            print("    inner-loop calls: " + ", ".join(
                c + (f" [deg {fns[c]['degree']}]" if c in fns and fns[c]["loops"] else "") for c in r["inner"]))
    print(f"{len(rows)} looping functions of {len(fns)}; "
          f"{sum(1 for r in rows if r['cost'] is not None)} annotated", file=sys.stderr)
    return 0


def cmd_check(_a):
    if not BASELINE.exists():
        sys.exit(f"loopscan: no baseline at {BASELINE}, so nothing can be checked. Restore it from main.")
    fns = scan(default_files())
    if not fns:
        sys.exit("loopscan: no function found in the renderer; the scanner is broken, not the tree.")
    errors = findings(fns, read_baseline(), HELD)
    for error in errors:
        print(error)
    loops = [r for r in fns.values() if r["loops"]]
    done = sum(1 for r in loops if r["cost"] is not None)
    print(f"loopscan: {done} of {len(loops)} looping functions annotated, "
          f"{len(read_baseline())} baselined, {len(errors)} problem(s)")
    return 1 if errors else 0


HEAD = """\
# Renderer functions that loop and carry no @cost yet (tools/loopscan.py, CI-26). May only shrink:
# annotate one and run `python3 tools/loopscan.py record`. A raise is a line ending `# <reason>`,
# approved in its PR's review."""


def cmd_record(_a):
    fns = scan(default_files())
    if not BASELINE.exists():
        names = sorted((r["file"], r["line"], r["name"]) for r in fns.values() if r["loops"] and r["cost"] is None)
        BASELINE.write_text(HEAD + "\n" + "".join(f"{n}\n" for _, _, n in names))
        print(f"loopscan: first baseline, {len(names)} entries")
        return 0
    base = read_baseline()
    keep = [ln for name, ln in base.items() if name in fns and fns[name]["loops"] and fns[name]["cost"] is None]
    head = [ln for ln in BASELINE.read_text().splitlines() if ln.startswith("#")]
    BASELINE.write_text("\n".join(head + keep) + "\n")
    print(f"loopscan: baseline {len(base)} -> {len(keep)} (record only removes)")
    return 0


SELF = """\
/* @cost O(n) per patch; n <= 8 */
static int inner(int n) { int s = 0; for (int i = 0; i < n; i++) s += i; return s; }
/* @cost O(n) per patch; n <= 8 */
static int hidden(int n) { int s = 0; for (int i = 0; i < n; i++) s += inner(n); return s; }
static int bare(int n) { while (n--) {} return n; }
/* @cost O(n) per patch; n <= 8; bounded: inner(n) is the same 8 */
static int said(int n) { for (int i = 0; i < n; i++) inner(i); return 0; }
#define SMALL 8
#define BIG 1024
static int flat(int n) { for (int i = 0; i < 4; i++) {} do { } while (0); for (int i = 0; n && i < SMALL; i++) {} for (int i = SMALL - 1; i >= 0; i--) {} return 0; }
/* @cost O(1) per call */
static int big(void) { for (int i = 0; i < BIG; i++) {} return 0; }
/* @cost O(n) per patch; n <= 8 */
static int init(int n) { for (int i = inner(n); i < n; i++) {} return 0; }
/* @cost O(n) */
static int vague(int n) { for (int i = 0; i < n; i++) {} return 0; }
#define LOOPY(x) do { x; } while (0)
static int macro(void) { LOOPY(1); return 0; }
#define EACH(it, n) \\
    for (int it = 0; it < (n); it++)
static int each_bare(int n) { EACH(k, n) { inner(k); } return 0; }
/* @cost O(n) per patch; n <= 8 */
static int each_cost(int n) { EACH(k, n) { s_total += k; } return 0; }
/* @cost O(n) per patch; n <= 8 */
static int each_deep(int n) { EACH(k, n) EACH(j, n) s_total += j; return 0; }
"""


def selftest_findings(functions):
    """What `findings` must say of SELF, and what it must not."""
    errors = findings(functions, set())
    want = {"hidden": "declares degree 1 but scans 2", "bare": "has no @cost", "vague": "no `per <event>`",
            "big": "declares degree 0 but scans 1", "each_bare": "has no @cost", "each_deep": "declares degree 1 but scans 2"}
    bad = [f"{name}: expected '{text}'" for name, text in want.items()
           if not any(name in error and text in error for error in errors)]
    bad += [f"false positive: {error}" for error in errors if not any(name in error for name in want)]
    bad += [f"{name} counted as a loop" for name in ("flat", "macro") if functions[name]["loops"]]
    return bad + [f"{name} not seen as a loop" for name in ("each_bare", "each_cost") if not functions[name]["loops"]]


def selftest_lists(functions):
    """The baseline and the held list each fail on an entry that is gone or needs no holding."""
    bad = []
    if not any("gone no longer exists" in error for error in findings(functions, {"bare", "gone"})):
        bad.append("a baselined name that disappeared passed")
    held = findings(functions, set(), {"hidden": "reason", "said": "reason", "gone": "reason"})
    if any("hidden" in error for error in held):
        bad.append("a held understated cost was refused")
    bad += [f"a held {name} that needs no holding passed" for name in ("said", "gone")
            if not any(f"held: {name} " in error for error in held)]
    return bad


def cmd_selftest(_a):
    with tempfile.TemporaryDirectory() as d:
        p = Path(d) / "self.c"
        p.write_text(SELF)
        fns = scan([p])
        bad = selftest_findings(fns) + selftest_lists(fns)
    for b in bad:
        print("selftest:", b)
    print("loopscan selftest:", "FAILED" if bad else "ok")
    return 1 if bad else 0


def main(argv=None):
    ap = argparse.ArgumentParser(prog="loopscan.py", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("scan", help="report loops, hidden nesting and @cost per function")
    s.add_argument("files", nargs="*", help="C sources read as one unit (default: the lumilang renderer)")
    s.add_argument("--calls", type=int, default=2, help="call levels followed for an unannotated callee")
    s.add_argument("--json", action="store_true")
    s.set_defaults(fn=cmd_scan)
    sub.add_parser("check", help="fail on a missing or understated @cost").set_defaults(fn=cmd_check)
    sub.add_parser("record", help="shrink the baseline to what still lacks @cost").set_defaults(fn=cmd_record)
    sub.add_parser("selftest", help="confirm each failure class is caught").set_defaults(fn=cmd_selftest)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
