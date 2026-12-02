"""constructs.py - one-line probes, each leaving its answer in `r`, for the constructs python_score.py finds in the corpus. @req PLG-172"""

SYNTAX = {
    "fstring": 'r = f"{1+1}:{2.5}:{\'a\'}"',
    "fstring_repr": 'r = f"{\'a\'!r}"',
    "slice": 'r = "hello"[1:3] + str([1, 2, 3, 4][1:3]) + "hello"[-2:]',
    "slice_step": 'r = str([1, 2, 3, 4][::-1]) + "hello"[::2]',
    "slice_assign": 'a = [1, 2, 3, 4]\na[1:3] = [9]\nr = str(a)',
    "delete": 'a = {"x": 1}\ndel a["x"]\nr = len(a)',
    "list_comprehension": 'r = str([x * x for x in range(4) if x])',
    "dict_comprehension": 'r = str({k: k + 1 for k in range(2)})',
    "set_comprehension": 'r = str(sorted({k % 2 for k in range(4)}))',
    "generator_expression": 'r = sum(x for x in range(4))',
    "generator_function": 'def g():\n    yield 1\n    yield 2\nr = str(list(g()))',
    "lambda": 'f = lambda x, y=2: x + y\nr = f(1)',
    "class": 'class A:\n    def __init__(self, v):\n        self.v = v\n    def get(self):\n        return self.v\nr = A(4).get()',
    "class_inheritance": 'class A:\n    def f(self):\n        return 1\nclass B(A):\n    def f(self):\n        return super().f() + 1\nr = B().f()',
    "class_attribute": 'class A:\n    n = 3\nr = A.n + A().n',
    "decorator": 'def deco(f):\n    def w(*a, **k):\n        return f(*a, **k) + 1\n    return w\n@deco\ndef g():\n    return 1\nr = g()',
    "with": 'class C:\n    def __enter__(self):\n        return 5\n    def __exit__(self, *a):\n        return False\nwith C() as v:\n    r = v',
    "try_except": 'try:\n    {}["x"]\nexcept KeyError:\n    r = "k"',
    "try_except_as": 'try:\n    {}["x"]\nexcept KeyError as e:\n    r = "k"',
    "try_except_tuple": 'try:\n    {}["x"]\nexcept (ValueError, KeyError):\n    r = "k"',
    "try_except_bare": 'try:\n    {}["x"]\nexcept:\n    r = "k"',
    "try_else": 'try:\n    r = 1\nexcept ValueError:\n    r = 2\nelse:\n    r = 3',
    "try_finally": 'try:\n    r = 1\nfinally:\n    r = 2',
    "raise": 'try:\n    raise ValueError("x")\nexcept ValueError:\n    r = "v"',
    "raise_from": 'try:\n    try:\n        1 / 0\n    except ZeroDivisionError as e:\n        raise ValueError("x") from e\nexcept ValueError:\n    r = "ok"',
    "assert": 'assert 1 == 1, "m"\nr = "ok"',
    "global": 'g = 0\ndef f():\n    global g\n    g = 5\nf()\nr = g',
    "nonlocal": 'def f():\n    n = 0\n    def g():\n        nonlocal n\n        n += 1\n        return n\n    g()\n    return g()\nr = f()',
    "closure": 'def f(n):\n    def g():\n        return n + 1\n    return g\nr = f(1)()',
    "star_args": 'def f(*a, **k):\n    return len(a) + len(k)\nr = f(1, 2, x=3)',
    "star_call": 'def f(a, b):\n    return a + b\nr = f(*[1, 2]) + f(**{"a": 1, "b": 2})',
    "keyword_only": 'def f(a, *, b=2):\n    return a + b\nr = f(1, b=3)',
    "default_argument": 'def f(a, b=2):\n    return a + b\nr = f(1)',
    "call_keyword": 'def f(a, b=2):\n    return a + b\nr = f(1, b=3)',
    "annotation": 'def f(x: int, y: str = "a") -> str:\n    return y * x\nz: int = 3\nr = f(2)',
    "conditional_expression": 'r = "a" if 1 else "b"',
    "chained_comparison": 'r = 1 < 2 < 3',
    "augmented_assignment": 'a = 1\na += 2\na *= 3\na -= 1\nr = a',
    "tuple_unpack": 'a, b = 1, 2\na, b = b, a\nr = (a, b)',
    "star_unpack": 'a, *b = [1, 2, 3]\nr = str(b)',
    "walrus": 'if (n := 5) > 3:\n    r = n',
    "set_literal": 'r = len({1, 2, 2, 3})',
    "bytes_literal": 'r = b"ab" + b"c"',
    "operator_floor_divide": 'r = 7 // 2 + -7 // 2',
    "operator_modulo": 'r = 7 % 3 + -7 % 3',
    "operator_power": 'r = 2 ** 5 + 2 ** -1',
    "operator_bitwise": 'r = (5 & 3) | (1 << 4) ^ (255 >> 2) ^ ~1',
    "operator_in": 'r = ("a" in "abc", 2 in [1, 2], "k" in {"k": 1}, 3 not in [1])',
    "operator_is": 'r = (None is None, 1 is not None)',
    "string_repeat": 'r = "ab" * 3 + str([0] * 2)',
    "string_compare": 'r = ("a" < "b", "b" > "a", "a" == "a")',
    "float_literal": 'r = 2.5 + 1e3 + 1.5e-3',
    "non_ascii_string": 'r = str(len("é")) + "▁▂▃"[1]',
    "string_escape": 'r = "a\\tb\\n\\x41\\\\" ',
    "return_tuple": 'def f():\n    return 1, 2\na, b = f()\nr = a + b',
    "while_loop": 'n = 0\nwhile n < 3:\n    n += 1\nr = n',
    "for_loop": 'n = 0\nfor x in [1, 2]:\n    n += x\nr = n',
    "for_else": 'for i in range(2):\n    pass\nelse:\n    r = "e"',
    "break_continue": 'n = 0\nfor x in range(5):\n    if x == 1:\n        continue\n    if x == 4:\n        break\n    n += x\nr = n',
    "dict_order": 'd = {}\nfor k in ("zebra", "apple", "mango", "kiwi", "fig"):\n    d[k] = 1\nr = list(d)',
    "negative_index": 'r = [1, 2, 3][-1] + "abc".index("c")',
}
BUILTIN_CALLS = {
    "abs": "abs(-3)", "all": "all([1, 1])", "any": "any([0, 1])", "bin": "bin(5)", "bool": "bool(0)", "bytes": "bytes([65, 66])",
    "bytearray": 'bytearray(b"ab")', "callable": "callable(len)", "chr": "chr(65)", "dict": "dict(a=1)", "divmod": "divmod(7, 2)",
    "enumerate": 'list(enumerate("ab", 1))', "filter": "list(filter(None, [0, 1]))", "float": 'float("2.5")', "format": 'format(3.14159, ".2f")',
    "frozenset": "len(frozenset([1]))", "getattr": 'getattr("a", "upper")()', "hasattr": 'hasattr("a", "upper")', "hex": "hex(255)",
    "id": "id(1) == id(1)", "int": 'int("42")', "isinstance": "isinstance(1, int)", "iter": "next(iter([1]))", "len": "len([1, 2])",
    "list": 'list("ab")', "map": "list(map(str, [1, 2]))", "max": "max(1, 3, 2)", "min": "min([3, 1, 2])", "next": "next(iter([1]))",
    "oct": "oct(8)", "ord": 'ord("A")', "pow": "pow(2, 5)", "print": 'print("x", end="") or "ok"', "range": "list(range(3))",
    "repr": 'repr("a")', "reversed": "list(reversed([1, 2]))", "round": "round(2.5)", "set": "sorted(set([1, 1, 2]))",
    "sorted": "sorted([3, 1, 2])", "str": "str(12)", "sum": "sum([1, 2, 3])", "tuple": "tuple([1, 2])", "type": "type(1) is int",
    "zip": "list(zip([1], [2]))", "issubclass": "issubclass(bool, int)", "hash": "hash(1) == hash(1)", "vars": "type(vars()) is dict",
}
FORMS = {
    "int(text, base)": 'int("ff", 16)', "round(number, digits)": "round(21.55, 1)", "str(bytes, encoding)": 'str(b"ab", "utf-8")',
    "range(start, stop, step)": "list(range(1, 10, 3))", "isinstance(value, tuple)": "isinstance(1, (int, float))",
    "enumerate(items, start)": 'list(enumerate("ab", 1))',
}
KEYWORDS = {
    ("sorted", "key"): 'sorted(["bb", "a"], key=len)', ("sorted", "reverse"): "sorted([1, 2], reverse=True)",
    ("sort", "key"): "[3, 1, 2].sort(key=lambda v: -v) or 1", ("sort", "reverse"): "[3, 1].sort(reverse=True) or 1",
    ("max", "key"): 'max(["a", "bbb"], key=len)', ("min", "key"): 'min(["aa", "b"], key=len)', ("min", "default"): "min([], default=0)",
    ("max", "default"): "max([], default=0)", ("print", "end"): 'print("x", end="") or 1', ("print", "sep"): 'print("a", "b", sep="-") or 1',
    ("int", "base"): 'int("1f", base=16)',
}
STRING_METHODS = {
    "split": '"a b".split()', "rsplit": '"a b".rsplit()', "join": '",".join(["a", "b"])', "strip": '" a ".strip()', "lstrip": '" a".lstrip()',
    "rstrip": '"a ".rstrip()', "startswith": '"ab".startswith("a")', "endswith": '"ab".endswith("b")', "find": '"ab".find("b")',
    "rfind": '"ab".rfind("b")', "index": '"ab".index("b")', "rindex": '"ab".rindex("b")', "count": '"aba".count("a")',
    "replace": '"ab".replace("a", "c")', "upper": '"a".upper()', "lower": '"A".lower()', "title": '"ab cd".title()',
    "capitalize": '"ab".capitalize()', "swapcase": '"aB".swapcase()', "zfill": '"7".zfill(3)', "ljust": '"a".ljust(3)',
    "rjust": '"a".rjust(3)', "center": '"a".center(5)', "partition": '"a=b".partition("=")', "rpartition": '"a=b".rpartition("=")',
    "isdigit": '"1".isdigit()', "isalpha": '"a".isalpha()', "isalnum": '"a".isalnum()', "isspace": '" ".isspace()',
    "isupper": '"A".isupper()', "islower": '"a".islower()', "splitlines": '"a\\nb".splitlines()', "encode": '"a".encode()',
    "format": '"{}".format(1)', "isnumeric": '"1".isnumeric()', "isdecimal": '"1".isdecimal()', "removeprefix": '"ab".removeprefix("a")',
    "removesuffix": '"ab".removesuffix("b")', "casefold": '"A".casefold()', "expandtabs": '"a\\tb".expandtabs()',
}
LIST_METHODS = {
    "append": "[1].append(2)", "extend": "[1].extend([2])", "insert": "[1].insert(0, 2)", "pop": "[1, 2].pop()", "remove": "[1, 2].remove(2)",
    "index": "[3, 1].index(1)", "count": "[1, 1].count(1)", "sort": "[3, 1].sort()", "reverse": "[3, 1].reverse()", "copy": "[1].copy()",
    "clear": "[1].clear()",
}
DICT_METHODS = {
    "get": '{"a": 1}.get("a", 0)', "items": 'list({"a": 1}.items())', "keys": 'list({"a": 1}.keys())', "values": 'list({"a": 1}.values())',
    "update": '{"a": 1}.update({"b": 1})', "pop": '{"a": 1}.pop("a")', "popitem": '{"a": 1}.popitem()', "setdefault": '{"a": 1}.setdefault("z", 1)',
    "copy": '{"a": 1}.copy()', "clear": '{"a": 1}.clear()', "fromkeys": 'dict.fromkeys("a")',
}
BYTES_METHODS = {"decode": 'b"ab".decode()', "join": 'b"".join([b"a", b"b"])', "split": 'b"a b".split()', "startswith": 'b"ab".startswith(b"a")',
                 "hex": 'b"ab".hex()', "find": 'b"ab".find(b"b")', "strip": 'b" a ".strip()', "replace": 'b"ab".replace(b"a", b"c")'}
METHODS = {"str": STRING_METHODS, "list": LIST_METHODS, "dict": DICT_METHODS, "bytes": BYTES_METHODS}
# Methods of the mock's objects or of the lumilang module: the platform, not the language.
PLATFORM_METHODS = {"read", "close", "send", "recv", "feed", "end"}
MATH = {name: f"math.{name}({arguments})" for name, arguments in {
    "floor": "2.5", "ceil": "2.5", "sqrt": "2.0", "sin": "0.5", "cos": "0.5", "tan": "0.5", "atan": "0.5", "atan2": "1.0, 2.0", "exp": "1.0",
    "log": "2.0", "pow": "2.0, 3.0", "fabs": "-2.5", "fmod": "7.0, 3.0", "hypot": "3.0, 4.0", "isnan": "1.0", "isinf": "1.0",
    "trunc": "2.5", "degrees": "1.0", "radians": "90.0", "copysign": "1.0, -2.0", "log10": "100.0", "log2": "8.0", "asin": "0.5",
    "acos": "0.5", "isfinite": "1.0", "gcd": "12, 18", "factorial": "5", "modf": "2.5", "frexp": "8.0", "ldexp": "1.0, 3"}.items()}
MATH_ATTRIBUTES = {"pi": "math.pi", "e": "math.e", "inf": "math.inf", "nan": "math.nan"}
JSON = {
    "loads": 'json.loads(\'{"a": [1, 2.5, "x", true, null]}\')', "dumps": 'json.dumps({"a": [1, 2.5, "x", True, None]})',
    "load": "json.load is not None", "dump": "json.dump is not None",
}
EXCEPTION = 'try:\n    raise {name}("x")\nexcept {name}:\n    r = "ok"'
FORMAT_VALUE = {"d": "255", "x": "255", "X": "255", "o": "8", "b": "5", "c": "65", "f": "3.14159", "F": "3.14159", "e": "31415.9",
                "E": "31415.9", "g": "3.14159", "G": "3.14159", "%": "0.5", "s": '"ab"'}
# Construct key -> the MICROPY switch of port/mpconfigport.h that gives it (benchmarks/python-switches.yml names the cost); none: engine work.
SWITCH_OF = {
    "str.partition": "MICROPY_PY_BUILTINS_STR_PARTITION", "str.rpartition": "MICROPY_PY_BUILTINS_STR_PARTITION",
    "str.splitlines": "MICROPY_PY_BUILTINS_STR_SPLITLINES", "str.count": "MICROPY_PY_BUILTINS_STR_COUNT",
    "dict.fromkeys": "MICROPY_PY_BUILTINS_DICT_FROMKEYS", "builtin:reversed": "MICROPY_PY_BUILTINS_REVERSED",
    "builtin:enumerate": "MICROPY_PY_BUILTINS_ENUMERATE", "math.log10": "MICROPY_PY_MATH_SPECIAL_FUNCTIONS",
    "math.log2": "MICROPY_PY_MATH_SPECIAL_FUNCTIONS", "math.inf": "MICROPY_PY_MATH_CONSTANTS", "math.nan": "MICROPY_PY_MATH_CONSTANTS",
    "syntax:non_ascii_string": "MICROPY_PY_BUILTINS_STR_UNICODE", "import:struct": "MICROPY_PY_STRUCT", "import:errno": "MICROPY_PY_ERRNO", "percent": "MICROPY_PY_BUILTINS_STR_OP_MODULO",
}
