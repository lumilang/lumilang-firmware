"""The value strings a LumiLang document holds (FMT-29, V5.1), written once for every generator.

A value is text outside braces and a lumiexpr inside, so a generator names what a value does and gets the string:

    read("temp")                            "{temp}"
    read("playing", eq=1)                   "{playing == 1}"            (eq, ne, gt, lt, ge, le)
    read("temp", step=0.1)                  "{fixed(temp, 1)}"          (digits=2 is pad(x, 2))
    calc("clamp(sp + 0.5, 16, 30)")         "{clamp(sp + 0.5, 16, 30)}" (`tick` is g.uptime)
    pick(read("m", eq=1), "lit", "dim")     "{m == 1 ? 'lit' : 'dim'}"  (a condition is a read or a calc)
    template("Temp ", read("t"), " C")      "Temp {t} C"                (a plain string is a literal run)
    lit("a {b}")                            "a \\{b}"                    (a backslash and a brace as letters)

A read, a calc and a pick are `Val`s: a string that also knows its expression, so one nests in another.
What a control writes back (`value`, `checked`, `src`, `selected`, `binding`, `each`, `emit`) stays `{"$": key}`.
@req FMT-29
"""
import re

EXPR_MAX = 200   # the schema's longest expression
_TOKEN = re.compile(r"""\s+|(?P<number>\d[\d.]*(?:%|[A-Za-z_]*))|(?P<name>[A-Za-z_](?:[A-Za-z0-9_]|\.(?=[A-Za-z_]))*)"""
                    r"""|(?P<op><=|>=|==|!=|&&|\|\||[-+*/%<>?:])|(?P<paren>[()])|(?P<comma>,)|(?P<bad>.)""")
_OPS = {"eq": "==", "ne": "!=", "gt": ">", "lt": "<", "ge": ">=", "le": "<="}


class Val(str):
    """One value as it stands in a document: the braced text, with its bare expression."""

    def __new__(cls, expr, simple=False, calculated=False):
        self = super().__new__(cls, "{" + expr + "}")
        self.expr, self.simple, self.calculated = expr, simple, calculated
        return self

    def __reduce__(self):   # a copy of a document copies its values
        return Val, (self.expr, self.simple, self.calculated)


def spaced(src):
    """`src` with a space each side of a binary operator and after a comma, as lumilang-format writes an expression."""
    out, prev = "", None
    for token in _TOKEN.finditer(src):
        kind = token.lastgroup
        if kind is None:
            continue
        if kind == "bad":
            return src
        text = token.group()
        head = prev is None or prev[0] in ("op", "comma") or prev[1] == "("
        unary = kind == "op" and (text in "-+" or text == "/" and src[token.end():token.end() + 1].isalpha()) and head
        out += " %s " % text if kind == "op" and not unary else ", " if kind == "comma" else text
        prev = (kind, text)
    out = out.strip()
    return out if len(out) <= max(EXPR_MAX, len(src)) else src


def lit(text):
    """A literal run of a template: a backslash and a brace as letters."""
    return text.replace("\\", "\\\\").replace("{", "\\{")


def _quoted(text):
    return "'" + text.replace("\\", "\\\\").replace("'", "\\'").replace("{", "\\{") + "'"


def _operand(value):
    """A compare's or a pick's operand as an expression."""
    if isinstance(value, Val):
        return "(" + value.expr + ")"
    if isinstance(value, dict) and list(value) == ["param"]:
        return value["param"]   # a component's parameter is a name
    if isinstance(value, bool):
        return "1" if value else "0"
    if isinstance(value, (int, float)):
        text = repr(value)
        return text[:-2] if text.endswith(".0") else text
    return _quoted(value)


def step_decimals(step):
    """The decimals a `step` shows: the first of up to six that leaves it whole."""
    if not isinstance(step, (int, float)) or step <= 0:
        return None
    for decimals in range(7):
        scaled = step * 10 ** decimals
        if abs(scaled - round(scaled)) <= 1e-9 * max(scaled, 1.0):
            return decimals
    return 6


def _value(source, simple, step, digits, compare, calculated=False):
    if len(compare) > 1:
        raise ValueError("one compare a value: %s" % ", ".join(compare))
    for op, operand in compare.items():
        source, simple = "%s %s %s" % (source if simple else "(" + source + ")", _OPS[op], _operand(operand)), False
    decimals = step_decimals(step)
    if decimals is not None:
        source, simple = "fixed(%s, %d)" % (source, decimals), True
    if isinstance(digits, int) and digits > 0:
        source, simple = "pad(%s, %d)" % (source, digits), True
    return Val(source, simple, calculated)


def read(key, *, step=None, digits=None, **compare):
    """The state key `key`, compared when `eq`, `ne`, `gt`, `lt`, `ge` or `le` is given."""
    return _value(key, True, step, digits, compare)


def calc(expr, *, step=None, digits=None, **compare):
    """The expression `expr`, over state keys, `i`, `total` and `g.uptime` (`tick` is read as that)."""
    return _value(re.sub(r"(?<![\w.])tick(?![\w.(])", "g.uptime", spaced(expr)), False, step, digits, compare, True)


class Pick(Val):
    """A pick, keeping its condition and its two operands, so a generator can read and rebuild one."""

    def __new__(cls, cond, then="", other=""):
        self = super().__new__(cls, "%s ? %s : %s" % (cond, _operand(then), _operand(other)))
        self.cond, self.then, self.other = cond, then, other
        return self

    def __reduce__(self):
        return Pick, (self.cond, self.then, self.other)


def pick(cond, then="", other=""):
    """`then` where the condition (a read or a calc, or its expression as text) holds, else `other`."""
    return Pick(cond.expr if isinstance(cond, Val) else spaced(cond), then, other)


def template(*parts):
    """A text of literal strings and values, as one string."""
    return "".join(part if isinstance(part, Val) else lit(part) for part in parts)
