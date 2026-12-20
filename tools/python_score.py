#!/usr/bin/env python3
"""python_score - how close the panel's Python is to normal Python, on goals distilled from cold-written apps (PLG-172).

    python3 tools/python_score.py measure [--record --reason TEXT] [--switches FILE] [--top N]
    python3 tools/python_score.py check       the goals, the manifest and the stored rows agree (no build)

measure builds the python capability for the host (cap_python.c, python_vm.c, MicroPython's embed package: the firmware's own
sources, 64-bit) and reports, each against the row before it in benchmarks/python-score.jsonl:
  GOALS PASSED         the headline: goals (plugin/test/python_score/goals, one small script each, one construct or behaviour; a goal no app uses weighs nothing) whose
                       output on the panel is CPython's, as a count and weighted by the apps that use the goal, per area and in total
  APPS RUN             cross-check: the 58 cold-written apps that end in CPython's final state under the same mocks
  WEIGHTED CONSTRUCTS  (construct x apps using it) that run as on CPython, a construct nobody uses weighing nothing
  OLD PROBES           the 67 fixed one-line probes (legacy_probes.txt), a diagnostic that weighs nothing by use
A goal that imports lumilang runs as an app under the mocks and is judged on its final state and emits; any other goal is judged on its output.
It stops loudly when two CPython runs of a goal or app differ, when CPython rejects a goal, when a goal is missing from
goals/MANIFEST.json or when the runner is not the panel's interpreter.
record appends a row; a fall of GOALS PASSED, APPS RUN or the weighted share is refused without --reason.
"""
import argparse
import ast
import builtins
import collections
import concurrent.futures
import hashlib
import json
import re
import subprocess
import sys
import tempfile
from datetime import date
from pathlib import Path
from labcpu import cpu_quota  # the CPUs this container is granted, not the node's

ROOT = Path(__file__).resolve().parents[1]
CORPUS = ROOT / "plugin" / "test" / "python_score"
GOALS = CORPUS / "goals"
LEDGER = ROOT / "benchmarks" / "python-score.jsonl"
VERSION = 2   # bump when the census or a verdict rule changes: rows of another version are not compared
FRAMES = 4500   # 148.5 s of panel time: a 30 s and a 60 s timer fire
SECONDS = 60
sys.path.insert(0, str(CORPUS))
import constructs as probes  # noqa: E402
import mocks  # noqa: E402


def run_process(command: list) -> tuple[int, str, str]:
    try:
        done = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=SECONDS)
    except subprocess.TimeoutExpired:
        return 124, "", "timed out"
    return done.returncode, done.stdout, done.stderr


def build_runner(work: Path) -> Path:
    """runner.c linked with the python capability as the firmware compiles it (harness.python_real_parts)."""
    sys.path.insert(0, str(ROOT / "plugin" / "host"))
    import harness
    sources, includes, link, per_source = harness.python_real_parts(without_renderer=True)
    flags = ["-g", "-O1", *(f"-I{include}" for include in includes), f"-I{ROOT / 'plugin' / 'test'}"]

    def compile_one(source: Path) -> Path:
        target = work / f"{source.parent.name}_{source.stem}.o"
        code, _, errors = run_process(["cc", *flags, *per_source.get(source, ["-Wall", "-Werror"]), "-c", str(source), "-o", str(target)])
        if code:
            sys.exit(errors + "python_score: the runner did not compile")
        return target

    with concurrent.futures.ThreadPoolExecutor(min(cpu_quota(), 8)) as pool:
        objects = list(pool.map(compile_one, [*sources, CORPUS / "runner.c"]))
    binary = work / "runner"
    code, _, errors = run_process(["cc", "-o", str(binary), *map(str, objects), *link])
    if code:
        sys.exit(errors + "python_score: the runner did not link")
    return binary


def parse_outcome(text: str) -> dict:
    """What reference_run.py or runner.c printed."""
    verbs, report = re.search(r"^VERBS (.*)$", text, re.M), re.search(r"^REPORT (.*)$", text, re.M)
    return {"running": "RUNNING 1" in text, "verbs": verbs.group(1) if verbs else "", "report": report.group(1) if report else "no report",
            "state": dict(re.findall(r"^STATE ([^=\n]+)=(.*)$", text, re.M)), "emits": re.findall(r"^EMIT .*$", text, re.M)}


def same_literal(left: str, right: str) -> bool:
    """Equal text, or numbers within a single-precision float's error."""
    try:
        first, second = float(left), float(right)
    except ValueError:
        return left == right
    return abs(first - second) <= 1e-6 * max(abs(first), abs(second), 1)


def first_difference(reference: dict, panel: dict) -> str:
    for key in sorted(set(reference["state"]) | set(panel["state"])):
        want, got = reference["state"].get(key), panel["state"].get(key)
        if want is None or got is None or not same_literal(want, got):
            return f"{key}: CPython {want} / panel {got}"[:120]
    return "" if reference["emits"] == panel["emits"] else "emits differ"


LIMIT_WORDS = ("is the bound", "at most", "take UTF-8")   # the python capability's own bounds, said by its message


def error_summary(report: str) -> str:
    """'Class: message' of the last error a report names."""
    errors = re.findall(r"(\w*(?:Error|Exception)\w*): (.*?)\s*$", report)
    return f"{errors[-1][0]}: {errors[-1][1][:90]}" if errors else report[:90]


def failure_line(report: str, offset: int) -> tuple[str, bool]:
    """('Class: message (line N)', True when the panel's own bound stopped it): N is the innermost line of the app."""
    lines = [int(number) - offset for number in re.findall(r"line (-?\d+)", report) if int(number) > offset]
    return error_summary(report) + (f" (line {lines[-1]})" if lines else ""), any(word in report for word in LIMIT_WORDS)


def reference_app(work: Path, path: Path) -> tuple:
    """(script, offset, clock arguments, CPython's outcome) of an app under the mocks; two CPython runs must agree."""
    source, offset = mocks.compose(path.read_text(encoding="utf-8"))
    script = work / f"{path.stem}.py"
    script.write_text(source, encoding="utf-8")
    clock = [f"{key}={literal}" for key, literal in mocks.CLOCK.items()]
    command = [sys.executable, "-I", str(CORPUS / "reference_run.py"), str(script), str(offset), str(FRAMES), *clock]
    outcome, again = (parse_outcome(run_process(command)[1]) for _ in range(2))
    if outcome != again:
        sys.exit(f"python_score: {path.stem} ends differently in two CPython runs; its expected outcome is not fixed")
    return script, offset, clock, outcome


def run_app(binary: Path, work: Path, path: Path) -> dict:
    """One app on CPython and on the panel under the same mocks: ok, raises or limit (the panel stops where CPython does not), differs, or cpython."""
    script, offset, clock, reference = reference_app(work, path)
    panel = parse_outcome(run_process([str(binary), str(script), reference["verbs"], str(FRAMES), *clock])[1])
    result = {"app": path.stem, "detail": ""}
    if not reference["running"]:
        result.update(status="cpython", detail=reference["report"])
    elif not panel["running"]:
        detail, bound = failure_line(panel["report"], offset)
        result.update(status="limit" if bound else "raises", detail=detail)
    elif difference := first_difference(reference, panel):
        result.update(status="differs", detail=difference)
    else:
        result["status"] = "ok"
    return result


# ---- goals: one construct or behaviour each, a few lines, run alone ----

LUMILANG_IMPORT = re.compile(r"^\s*import lumilang\s*$", re.M)
GOAL_ID = re.compile(r"[a-z0-9_]+")


def manifest_problems(goals: list, manifest: dict) -> list:
    """Goals the manifest does not list, ids it lists that no file holds, a goal listed under another area, an id used twice."""
    listed = {identifier: area for area, identifiers in manifest.items() for identifier in identifiers}
    found = collections.Counter(goal["id"] for goal in goals)
    problems = [f"goal {identifier} is missing from goals/MANIFEST.json" for identifier in sorted(set(found) - set(listed))]
    problems += [f"goals/MANIFEST.json lists {identifier}, which no goal file holds" for identifier in sorted(set(listed) - set(found))]
    problems += [f"goal id {identifier} is repeated" for identifier, count in found.items() if count > 1]
    return problems + [f"goal {goal['id']} is listed under {listed[goal['id']]}, its file is {goal['area']}" for goal in goals if listed.get(goal["id"], goal["area"]) != goal["area"]]


def field_problems(goals: list) -> list:
    """A goal id that is not lower-case words and an app that is not in the corpus."""
    stems = {path.stem for path in corpus_paths()}
    problems = [f"goal {goal['id']} is not a lower-case id" for goal in goals if not GOAL_ID.fullmatch(goal["id"])]
    return problems + [f"goal {goal['id']} is used by {app}, which is not a corpus app" for goal in goals for app in goal["apps"] if app not in stems]


def read_goals() -> list:
    """Every goal of goals/*.json (area = the file's name) as {id, area, script, apps}; the manifest must name exactly these."""
    paths = [path for path in sorted(GOALS.glob("*.json")) if path.name != "MANIFEST.json"]
    goals = [dict(item, area=path.stem) for path in paths for item in json.loads(path.read_text(encoding="utf-8"))]
    manifest = json.loads((GOALS / "MANIFEST.json").read_text(encoding="utf-8"))["goals"]
    problems = manifest_problems(goals, manifest) + field_problems(goals)
    if problems:
        sys.exit("python_score: " + "; ".join(problems[:8]) + (f"; and {len(problems) - 8} more" if len(problems) > 8 else ""))
    return goals


def check_panel_interpreter(binary: Path, work: Path) -> None:
    """`import lumilang` runs on the panel's interpreter and is rejected by CPython; a runner that is CPython would fail it the other way."""
    script = work / "identity.py"
    script.write_text("import lumilang\nprint(lumilang.uptime() >= 0)\n", encoding="utf-8")
    panel, python = run_process([str(binary), str(script)]), run_process([sys.executable, "-I", str(script)])
    if panel[0] or panel[1] != "True\n" or not python[0]:
        sys.exit("python_score: the runner is not the panel's interpreter (a script that imports lumilang must run on it and fail on CPython)")


def judge_goal(binary: Path, work: Path, goal: dict) -> dict:
    """pass, different (the panel runs it to other output) or refused (the panel stops where CPython does not); a goal CPython rejects stops the tool."""
    source = work / f"{goal['id']}.txt"
    source.write_text(goal["script"], encoding="utf-8")
    result = {"id": goal["id"], "area": goal["area"], "apps": len(set(goal["apps"])), "detail": ""}
    if LUMILANG_IMPORT.search(goal["script"]):
        verdict = run_app(binary, work, source)
        if verdict["status"] == "cpython":
            sys.exit(f"python_score: CPython {interpreter()} rejects goal {goal['id']}: {verdict['detail']}")
        return {**result, "status": {"ok": "pass", "raises": "refused", "limit": "refused", "differs": "different"}[verdict["status"]], "detail": verdict["detail"]}
    script = work / f"{goal['id']}.py"
    script.write_text(goal["script"], encoding="utf-8")
    (code, expected, errors), again = (run_process([sys.executable, "-I", str(script)]) for _ in range(2))
    if code:
        sys.exit(f"python_score: CPython {interpreter()} rejects goal {goal['id']}: {error_summary(errors.strip())}")
    if (code, expected) != again[:2]:
        sys.exit(f"python_score: goal {goal['id']} prints differently in two CPython runs")
    code, panel, errors = run_process([str(binary), str(script)])
    if code:
        return {**result, "status": "refused", "detail": error_summary(errors.strip() or f"exit {code}")}
    if panel != expected:
        return {**result, "status": "different", "detail": f"CPython {expected.strip()[:60]!r} / panel {panel.strip()[:60]!r}"}
    return {**result, "status": "pass"}


def corpus_paths() -> list:
    return sorted((CORPUS / "apps").glob("*.txt"))


def corpus_hash() -> str:
    digest = hashlib.sha256()
    for path in [*corpus_paths(), *sorted(GOALS.glob("*.json")), CORPUS / "mocks.py", CORPUS / "reference_run.py", CORPUS / "runner.c", CORPUS / "constructs.py", CORPUS / "legacy_probes.txt"]:
        digest.update(path.name.encode() + path.read_bytes())
    return digest.hexdigest()[:12]


# ---- constructs: what the corpus uses, as one-line probes ----

SYNTAX_TESTS = {
    "fstring": lambda node: isinstance(node, ast.JoinedStr),
    "fstring_repr": lambda node: isinstance(node, ast.FormattedValue) and node.conversion == ord("r"),
    "slice": lambda node: isinstance(node, ast.Slice) and node.step is None,
    "slice_step": lambda node: isinstance(node, ast.Slice) and node.step is not None,
    "slice_assign": lambda node: isinstance(node, ast.Assign) and any(isinstance(target, ast.Subscript) and isinstance(target.slice, ast.Slice) for target in node.targets),
    "delete": lambda node: isinstance(node, ast.Delete),
    "list_comprehension": lambda node: isinstance(node, ast.ListComp),
    "dict_comprehension": lambda node: isinstance(node, ast.DictComp),
    "set_comprehension": lambda node: isinstance(node, ast.SetComp),
    "generator_expression": lambda node: isinstance(node, ast.GeneratorExp),
    "generator_function": lambda node: isinstance(node, (ast.Yield, ast.YieldFrom)),
    "lambda": lambda node: isinstance(node, ast.Lambda),
    "class": lambda node: isinstance(node, ast.ClassDef),
    "class_inheritance": lambda node: isinstance(node, ast.ClassDef) and bool(node.bases),
    "class_attribute": lambda node: isinstance(node, ast.ClassDef) and any(isinstance(item, ast.Assign) for item in node.body),
    "decorator": lambda node: isinstance(node, (ast.FunctionDef, ast.ClassDef)) and bool(node.decorator_list),
    "with": lambda node: isinstance(node, ast.With),
    "try_except": lambda node: isinstance(node, ast.Try) and bool(node.handlers),
    "try_except_as": lambda node: isinstance(node, ast.ExceptHandler) and bool(node.name),
    "try_except_tuple": lambda node: isinstance(node, ast.ExceptHandler) and isinstance(node.type, ast.Tuple),
    "try_except_bare": lambda node: isinstance(node, ast.ExceptHandler) and node.type is None,
    "try_else": lambda node: isinstance(node, ast.Try) and bool(node.orelse),
    "try_finally": lambda node: isinstance(node, ast.Try) and bool(node.finalbody),
    "raise": lambda node: isinstance(node, ast.Raise),
    "raise_from": lambda node: isinstance(node, ast.Raise) and node.cause is not None,
    "assert": lambda node: isinstance(node, ast.Assert),
    "global": lambda node: isinstance(node, ast.Global),
    "nonlocal": lambda node: isinstance(node, ast.Nonlocal),
    "closure": lambda node: isinstance(node, ast.FunctionDef) and any(isinstance(inner, ast.FunctionDef) for inner in ast.walk(node) if inner is not node),
    "star_args": lambda node: isinstance(node, ast.arguments) and (node.vararg or node.kwarg) is not None,
    "star_call": lambda node: isinstance(node, ast.Call) and (any(isinstance(argument, ast.Starred) for argument in node.args) or any(key.arg is None for key in node.keywords)),
    "keyword_only": lambda node: isinstance(node, ast.arguments) and bool(node.kwonlyargs),
    "default_argument": lambda node: isinstance(node, ast.arguments) and bool(node.defaults),
    "call_keyword": lambda node: isinstance(node, ast.Call) and any(key.arg for key in node.keywords),
    "annotation": lambda node: isinstance(node, (ast.AnnAssign, ast.arg)) and getattr(node, "annotation", None) is not None,
    "conditional_expression": lambda node: isinstance(node, ast.IfExp),
    "chained_comparison": lambda node: isinstance(node, ast.Compare) and len(node.ops) > 1,
    "augmented_assignment": lambda node: isinstance(node, ast.AugAssign),
    "tuple_unpack": lambda node: isinstance(node, ast.Assign) and any(isinstance(target, ast.Tuple) for target in node.targets),
    "star_unpack": lambda node: isinstance(node, ast.Starred) and isinstance(node.ctx, ast.Store),
    "walrus": lambda node: isinstance(node, ast.NamedExpr),
    "set_literal": lambda node: isinstance(node, ast.Set),
    "bytes_literal": lambda node: isinstance(node, ast.Constant) and isinstance(node.value, bytes),
    "operator_floor_divide": lambda node: isinstance(node, ast.BinOp) and isinstance(node.op, ast.FloorDiv),
    "string_repeat": lambda node: isinstance(node, ast.BinOp) and isinstance(node.op, ast.Mult) and any(isinstance(side, ast.List) or (isinstance(side, ast.Constant) and isinstance(side.value, str)) for side in (node.left, node.right)),
    "operator_power": lambda node: isinstance(node, ast.BinOp) and isinstance(node.op, ast.Pow),
    "operator_bitwise": lambda node: isinstance(node, (ast.BinOp, ast.UnaryOp)) and isinstance(node.op, (ast.BitAnd, ast.BitOr, ast.BitXor, ast.LShift, ast.RShift, ast.Invert)),
    "operator_in": lambda node: isinstance(node, ast.Compare) and any(isinstance(symbol, (ast.In, ast.NotIn)) for symbol in node.ops),
    "operator_is": lambda node: isinstance(node, ast.Compare) and any(isinstance(symbol, (ast.Is, ast.IsNot)) for symbol in node.ops),
    "string_compare": lambda node: isinstance(node, ast.Compare) and isinstance(node.ops[0], (ast.Lt, ast.Gt, ast.LtE, ast.GtE)) and any(isinstance(side, ast.Constant) and isinstance(side.value, str) for side in [node.left, *node.comparators]),
    "float_literal": lambda node: isinstance(node, ast.Constant) and isinstance(node.value, float),
    "non_ascii_string": lambda node: isinstance(node, ast.Constant) and isinstance(node.value, str) and not node.value.isascii(),
    "string_escape": lambda node: isinstance(node, ast.Constant) and isinstance(node.value, str) and ("\n" in node.value or "\t" in node.value) and len(node.value) < 40,
    "return_tuple": lambda node: isinstance(node, ast.Return) and isinstance(node.value, ast.Tuple),
    "while_loop": lambda node: isinstance(node, ast.While),
    "for_loop": lambda node: isinstance(node, ast.For),
    "for_else": lambda node: isinstance(node, ast.For) and bool(node.orelse),
    "break_continue": lambda node: isinstance(node, (ast.Break, ast.Continue)),
    "negative_index": lambda node: isinstance(node, ast.Subscript) and isinstance(node.slice, ast.UnaryOp) and isinstance(node.slice.op, ast.USub),
    "dict_order": lambda node: isinstance(node, (ast.For, ast.comprehension)) and isinstance(node.iter, ast.Call) and isinstance(node.iter.func, ast.Attribute) and node.iter.func.attr in ("items", "keys", "values"),
}
STRING_RETURNING = {"join", "strip", "lstrip", "rstrip", "lower", "upper", "replace", "format", "title", "zfill", "ljust", "rjust", "center", "decode"}
PERCENT_CONVERSION = re.compile(r"%(\([^)]*\))?[-+ #0]*\d*(?:\.\d+)?[a-zA-Z%]")
FORMAT_FIELD = re.compile(r"\{([^{}]*)\}")


def receiver_type(node, kinds: dict) -> str | None:
    """str, bytes, list or dict when the node's type is plain from its shape or from a name assigned one kind only."""
    if isinstance(node, ast.Constant):
        return {str: "str", bytes: "bytes"}.get(type(node.value))
    shapes = {ast.JoinedStr: "str", ast.List: "list", ast.ListComp: "list", ast.Dict: "dict", ast.DictComp: "dict"}
    if type(node) in shapes:
        return shapes[type(node)]
    if isinstance(node, ast.Name):
        return kinds.get(node.id)
    if isinstance(node, ast.BinOp):
        return receiver_type(node.left, kinds)
    if isinstance(node, ast.Call) and isinstance(node.func, ast.Name):
        return {"str": "str", "list": "list", "dict": "dict", "sorted": "list"}.get(node.func.id)
    if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr in STRING_RETURNING:
        return "str"
    return None


def assigned_kinds(tree) -> dict:
    """name -> type for names every assignment of which has the same plain type."""
    seen = collections.defaultdict(set)
    for node in ast.walk(tree):
        if isinstance(node, ast.Assign):
            for target in node.targets:
                if isinstance(target, ast.Name):
                    seen[target.id].add(receiver_type(node.value, {}))
    return {name: kinds.pop() for name, kinds in seen.items() if len(kinds) == 1 and None not in kinds}


def defined_names(tree) -> set:
    names = set()
    for node in ast.walk(tree):
        if isinstance(node, (ast.FunctionDef, ast.ClassDef)):
            names.add(node.name)
        elif isinstance(node, ast.Name) and isinstance(node.ctx, ast.Store):
            names.add(node.id)
        elif isinstance(node, ast.arg):
            names.add(node.arg)
        elif isinstance(node, (ast.Import, ast.ImportFrom)):
            names.update((alias.asname or alias.name).split(".")[0] for alias in node.names)
    return names


def method_keys(call, kinds: dict, own_methods: set) -> list:
    """The probe keys of `receiver.method(...)`."""
    method = call.func.attr
    if method in probes.PLATFORM_METHODS or method in own_methods or method.startswith("__"):
        return []
    kind = receiver_type(call.func.value, kinds)
    if kind:
        return [f"{kind}.{method}"]
    owners = [kind for kind, table in probes.METHODS.items() if method in table]
    return [f"{owners[0]}.{method}"] if len(owners) == 1 else [f"method.{method}"]


def format_keys(call) -> list:
    """Fields of a "...".format() string: auto, indexed, named and each format layout."""
    keys = []
    for field in FORMAT_FIELD.findall(call.func.value.value):
        name, _, layout = field.partition(":")
        name = name.split("!")[0]
        keys.append("format:named" if name and not name.isdigit() else "format:indexed" if name else "format:auto")
        if layout:
            keys.append(f"format:{layout}")
    return keys


def attribute_root(node) -> str:
    while isinstance(node, ast.Attribute):
        node = node.value
    return node.id if isinstance(node, ast.Name) else ""


FORM_SHAPES = {("int", 2): "int(text, base)", ("round", 2): "round(number, digits)", ("str", 2): "str(bytes, encoding)",
               ("range", 3): "range(start, stop, step)", ("enumerate", 2): "enumerate(items, start)"}


def name_call_keys(call, defined: set) -> list:
    """The probe keys of `name(...)` for a builtin: its multi-argument form."""
    name = call.func.id
    keys = [f"form:{FORM_SHAPES[(name, len(call.args))]}"] if name not in defined and (name, len(call.args)) in FORM_SHAPES else []
    if name == "isinstance" and len(call.args) == 2 and isinstance(call.args[1], ast.Tuple):
        keys.append("form:isinstance(value, tuple)")
    return keys


def attribute_call_keys(call, kinds: dict, own_methods: set) -> list:
    function = call.func
    if attribute_root(function) == "lumilang":
        return []
    if isinstance(function.value, ast.Name) and function.value.id in ("json", "math"):
        return [f"{function.value.id}.{function.attr}"]
    keys = method_keys(call, kinds, own_methods)
    if function.attr == "format" and isinstance(function.value, ast.Constant) and isinstance(function.value.value, str):
        keys += format_keys(call)
    return keys


def call_keys(call, defined: set, kinds: dict, own_methods: set) -> list:
    function = call.func
    keys = name_call_keys(call, defined) if isinstance(function, ast.Name) else attribute_call_keys(call, kinds, own_methods) if isinstance(function, ast.Attribute) else []
    name = function.id if isinstance(function, ast.Name) else function.attr if isinstance(function, ast.Attribute) else ""
    return keys + [f"kwarg:{name}.{keyword.arg}" for keyword in call.keywords if (name, keyword.arg) in probes.KEYWORDS]


def string_keys(node) -> list:
    """Format specs of an f-string and the conversions of a %-formatted constant."""
    if isinstance(node, ast.FormattedValue) and isinstance(node.format_spec, ast.JoinedStr):
        texts = [part.value for part in node.format_spec.values if isinstance(part, ast.Constant)]
        dynamic = len(texts) != len(node.format_spec.values)
        return ["fspec:dynamic" if dynamic else f"fspec:{''.join(texts)}"]
    if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Mod) and isinstance(node.left, ast.Constant) and isinstance(node.left.value, str):
        return [f"percent:{layout.group(0)}" for layout in PERCENT_CONVERSION.finditer(node.left.value)]
    return []


def import_keys(tree) -> set:
    modules = {alias.name for node in ast.walk(tree) if isinstance(node, ast.Import) for alias in node.names} - {"lumilang"}
    names = {f"from:{node.module}" for node in ast.walk(tree) if isinstance(node, ast.ImportFrom) and node.module != "lumilang"}
    return {f"import:{module}" for module in modules} | names


def name_keys(node, defined: set) -> set:
    """A builtin the app reads, or a constant of the math module."""
    if isinstance(node, ast.Attribute) and isinstance(node.value, ast.Name) and node.value.id == "math" and node.attr in probes.MATH_ATTRIBUTES:
        return {f"math.{node.attr}"}
    if isinstance(node, ast.Name) and isinstance(node.ctx, ast.Load) and node.id not in defined and hasattr(builtins, node.id):
        return {f"builtin:{node.id}"}
    return set()


def node_keys(node, defined: set, kinds: dict, own_methods: set) -> set:
    """The probe keys one syntax node stands for."""
    keys = {f"syntax:{name}" for name, test in SYNTAX_TESTS.items() if test(node)}
    keys |= set(string_keys(node))
    if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Mod) and not string_keys(node) and receiver_type(node.left, kinds) != "str":
        keys.add("syntax:operator_modulo")
    if isinstance(node, ast.Call):
        keys |= set(call_keys(node, defined, kinds, own_methods))
    return keys | name_keys(node, defined)


def census(source: str) -> set:
    """The probe keys one app uses."""
    tree = ast.parse(source)
    defined, kinds = defined_names(tree), assigned_kinds(tree)
    own_methods = {node.name for node in ast.walk(tree) if isinstance(node, ast.FunctionDef)}
    keys = import_keys(tree)
    for node in ast.walk(tree):
        keys |= node_keys(node, defined, kinds, own_methods)
    return keys - {"builtin:True", "builtin:False", "builtin:None", "builtin:__name__"}


def variants(key: str) -> tuple[list, bool]:
    """(snippets that must all agree, True when the probe only checks that the name exists)."""
    kind, _, name = key.partition(":")
    if kind == "syntax":
        return [probes.SYNTAX[name]], False
    if kind == "builtin":
        if name in probes.BUILTIN_CALLS:
            return [f"r = {probes.BUILTIN_CALLS[name]}"], False
        if isinstance(getattr(builtins, name), type) and issubclass(getattr(builtins, name), BaseException):
            return [probes.EXCEPTION.format(name=name)], False
        return [f"r = {name} is not None"], True
    if kind == "import":
        return [f"import {name}\nr = 'ok'"], False
    if kind == "from":
        return [f"from {name} import *\nr = 'ok'"], False
    if kind == "form":
        return [f"r = {probes.FORMS[name]}"], False
    if kind == "kwarg":
        function, _, keyword = name.partition(".")
        return [f"r = {probes.KEYWORDS[(function, keyword)]}"], False
    if kind in ("fspec", "format", "percent"):
        return string_variants(kind, name), False
    return attribute_variants(key)


def string_variants(kind: str, layout: str) -> list:
    """`r = ...` lines that use one format layout of an f-string, a "...".format() field or a % conversion."""
    fixed = {"fspec:dynamic": 'w = 5\nr = f"{3.5:{w}.1f}"', "format:named": 'r = "{a}-{b}".format(a=1, b=2)',
             "format:indexed": 'r = "{1}{0}".format(1, 2)', "format:auto": 'r = "{}{}".format(1, 2)'}
    if f"{kind}:{layout}" in fixed:
        return [fixed[f"{kind}:{layout}"]]
    if kind == "percent":
        typed_value = probes.FORMAT_VALUE.get(layout[-1], '"ab"')
        value = '{"a": 1}' if layout.startswith("%(") else "()" if layout == "%%" else f"({typed_value},)"
        return [f'r = "{layout}" % {value}']
    typed = layout[-1:] in probes.FORMAT_VALUE
    values = [probes.FORMAT_VALUE[layout[-1]]] if typed else ["7", '"ab"']
    template = 'r = f"{{{value}:{layout}}}"' if kind == "fspec" else 'r = "{{:{layout}}}".format({value})'
    return [template.format(value=value, layout=layout) for value in values]


def attribute_variants(key: str) -> tuple[list, bool]:
    """`type.method`, `method.name` (every type's), `math.name`, `json.name`."""
    owner, _, name = key.partition(".")
    if owner == "math":
        return [f"import math\nr = {probes.MATH.get(name) or probes.MATH_ATTRIBUTES.get(name) or f'math.{name} is not None'}"], False
    if owner == "json":
        return [f"import json\nr = {probes.JSON.get(name) or f'json.{name} is not None'}"], False
    tables = [table for kind, table in probes.METHODS.items() if kind == owner or owner == "method"]
    found = [f"r = {table[name]}" for table in tables if name in table]
    samples = {"str": '""', "list": "[]", "dict": "{}", "bytes": 'b""'}
    objects = samples[owner] if owner in samples else ", ".join(samples.values())
    return (found or [f"r = [hasattr(x, '{name}') for x in ({objects},)]\nassert any(r)"], not found)


def probe_agrees(binary: Path, work: Path, tag: str, snippet: str) -> tuple[str, str]:
    """('ok' | 'cpython' | 'refused' | 'differs', first line of the panel's complaint)."""
    script = work / f"{tag}.py"
    script.write_text(snippet + "\nprint(r)\n", encoding="utf-8")
    code, reference, _ = run_process([sys.executable, "-I", str(script)])
    if code:
        return "cpython", ""
    code, panel, errors = run_process([str(binary), str(script)])
    if code:
        return "refused", error_summary(errors.strip() or f"exit {code}")
    return ("ok", "") if panel == reference else ("differs", f"CPython {reference.strip()[:40]} / panel {panel.strip()[:40]}")


def judge_construct(binary: Path, work: Path, key: str) -> dict:
    snippets, weak = variants(key)
    verdicts = [probe_agrees(binary, work, f"{hashlib.sha256(key.encode()).hexdigest()[:8]}_{index}", snippet) for index, snippet in enumerate(snippets)]
    kept = [verdict for verdict in verdicts if verdict[0] != "cpython"]
    bad = [verdict for verdict in kept if verdict[0] != "ok"]
    status = "cpython" if not kept else bad[0][0] if bad else "ok"
    return {"key": key, "status": status, "detail": bad[0][1] if bad else "", "existence_only": weak}


def read_switches(path: str | None) -> dict:
    """MICROPY switch -> its flash cost per chip, from python-switches.yml: --switches, the tree's copy, or PR 5085's branch."""
    copy = Path(path) if path else ROOT / "benchmarks" / "python-switches.yml"
    text = copy.read_text() if copy.exists() else run_process(["git", "-C", str(ROOT), "show", "origin/python-language-switches:benchmarks/python-switches.yml"])[1]
    rows = re.findall(r"^\s+(MICROPY_\w+)\s+([+-][\d,]+) / ([+-][\d,]+), ([+-][\d,]+) / ([+-][\d,]+)", text, re.M)
    return {name: f"esp32s3 {figures[0]} / {figures[1]}, esp32p4 {figures[2]} / {figures[3]} B (code / rodata)" for name, *figures in rows}


def fix_for(key: str, switches: dict) -> str:
    name = probes.SWITCH_OF.get(key) or (probes.SWITCH_OF["percent"] if key.startswith("percent:") else "")
    if not name:
        return "engine work"
    return f"{name}: {switches[name]}" if name in switches else f"{name} (no cost row)"


# ---- the old fixed probes, the corpus, the ledger ----

def legacy_probes() -> dict:
    found, name = {}, None
    for line in (CORPUS / "legacy_probes.txt").read_text(encoding="utf-8").splitlines(keepends=True):
        if line.startswith("#### "):
            name = line[5:].strip()
            found[name] = ""
        else:
            found[name] += line
    return found


def legacy_verdict(binary: Path, work: Path, name: str, source: str) -> str:
    script = work / f"legacy_{name}.py"
    script.write_text(source, encoding="utf-8")
    code, reference, _ = run_process([sys.executable, "-I", str(script)])
    if code:
        return "cpython"
    panel_code, panel, _ = run_process([str(binary), str(script)])
    return "ok" if panel_code == 0 and panel == reference else "differs"


def git_line(*arguments: str) -> str:
    return run_process(["git", "-C", str(ROOT), *arguments])[1].strip()


def measure(switches_file: str | None) -> dict:
    """Build the runner, run the goals, the apps, the constructs and the old probes; the figures and what failed."""
    switches = read_switches(switches_file)
    goals = read_goals()
    paths = corpus_paths()
    usage = {path.stem: census(path.read_text(encoding="utf-8")) for path in paths}
    weights = collections.Counter(key for keys in usage.values() for key in keys)
    with tempfile.TemporaryDirectory() as directory, concurrent.futures.ThreadPoolExecutor(min(cpu_quota(), 8)) as pool:
        work = Path(directory)
        binary = build_runner(work)
        check_panel_interpreter(binary, work)
        judged_goals = list(pool.map(lambda goal: judge_goal(binary, work, goal), goals))
        apps = list(pool.map(lambda path: run_app(binary, work, path), paths))
        judged = list(pool.map(lambda key: judge_construct(binary, work, key), sorted(weights)))
        old = legacy_probes()
        verdicts = dict(zip(old, pool.map(lambda name: legacy_verdict(binary, work, name, old[name]), old)))
    failing = [dict(item, apps=weights[item["key"]], fix=fix_for(item["key"], switches)) for item in judged if item["status"] not in ("ok", "cpython")]
    total = sum(weights[item["key"]] for item in judged)
    return {"goals": judged_goals, "apps": apps, "constructs": judged, "failing": sorted(failing, key=lambda item: (-item["apps"], item["key"])), "weights": weights, "usage": usage,
            "pass_weight": sum(weights[item["key"]] for item in judged if item["status"] == "ok"), "total_weight": total,
            "cpython_weight": sum(weights[item["key"]] for item in judged if item["status"] == "cpython"), "legacy": verdicts}


def interpreter() -> str:
    """CPython's major.minor: its str and json behaviour is the reference, so rows compare only within one."""
    return f"{sys.version_info[0]}.{sys.version_info[1]}"


def goal_figures(goals: list) -> dict:
    """Passed goals and usage weight (apps using the goal, summed) per area and in total: [passed, total, weight passed, weight total]."""
    figures = collections.defaultdict(lambda: [0, 0, 0, 0])
    for goal in goals:
        for key in (goal["area"], "all"):
            figures[key][1] += 1
            figures[key][3] += goal["apps"]
            if goal["status"] == "pass":
                figures[key][0] += 1
                figures[key][2] += goal["apps"]
    return dict(sorted(figures.items()))


def ledger_row(result: dict, reason: str) -> dict:
    statuses = collections.Counter(item["status"] for item in result["apps"])
    figures = goal_figures(result["goals"])
    row = {"sha": git_line("rev-parse", "--short=8", "origin/main"), "tool_version": VERSION, "corpus": corpus_hash(),
           "interpreter": interpreter(), "tier": f"host, x86-64, CPython {interpreter()}", "date": date.today().isoformat(),
           "goals_ok": figures["all"][0], "goals_total": figures["all"][1], "goals_weight_ok": figures["all"][2], "goals_weight_total": figures["all"][3],
           "goals_by_area": {area: values for area, values in figures.items() if area != "all"},
           "failing_goals": {item["id"]: item["apps"] for item in sorted(result["goals"], key=lambda item: item["id"]) if item["status"] != "pass"},
           "apps_ok": statuses["ok"], "apps_total": len(result["apps"]), "apps_ceiling": len(result["apps"]) - statuses["cpython"], "apps_limit": statuses["limit"],
           "constructs_pass": result["pass_weight"], "constructs_total": result["total_weight"],
           "constructs_ceiling": result["total_weight"] - result["cpython_weight"],
           "old_probes_ok": sum(verdict == "ok" for verdict in result["legacy"].values()), "old_probes_total": len(result["legacy"]),
           "old_probes_ceiling": sum(verdict != "cpython" for verdict in result["legacy"].values()),
           "failing_apps": sorted(item["app"] for item in result["apps"] if item["status"] not in ("ok", "cpython")),
           "failing_constructs": {item["key"]: item["apps"] for item in result["failing"]}}
    return {**row, "reason": reason} if reason else row


def read_ledger() -> list:
    return [json.loads(line) for line in LEDGER.read_text().splitlines() if line.strip()] if LEDGER.exists() else []


def silent_drops(row: dict, before: dict | None) -> list:
    """What fell against the row before, when the two measure the same corpus with the same tool under the same CPython."""
    keys = ("corpus", "tool_version", "interpreter")
    if not before or [before.get(key) for key in keys] != [row[key] for key in keys]:
        return []
    drops = [f"{name} fell {before[name]} -> {row[name]}" for name in ("goals_ok", "goals_weight_ok", "apps_ok", "constructs_pass", "old_probes_ok") if row[name] < before[name]]
    drops += [f"{name} newly fails" for name in sorted(set(row["failing_apps"]) - set(before["failing_apps"]))]
    return drops + [f"goal {name} newly fails" for name in sorted(set(row["failing_goals"]) - set(before["failing_goals"]))]


def percent(part: int, whole: int) -> str:
    return f"{100 * part / whole:.1f} %" if whole else "n/a"


def figure(title: str, of_what: str, row: dict, before: dict | None, ok: str, total: str, ceiling: str) -> str:
    base = f"{before['sha']} -> {row['sha']}: {before[ok]} -> {row[ok]}" if before and before["corpus"] == row["corpus"] else f"{row['sha']} (level, no earlier row on this corpus): {row[ok]}"
    change = f" ({row[ok] - before[ok]:+d}, {percent(row[ok] - before[ok], row[total])} of {row[total]})" if before and before["corpus"] == row["corpus"] else ""
    return (f"{title}: {of_what} [{row['tier']}] {base} of {row[total]}{change} = {percent(row[ok], row[total])}; "
            f"ceiling {row[ceiling]} of {row[total]} ({percent(row[ceiling], row[total])}), CPython rejects {row[total] - row[ceiling]}")


def by_fix(result: dict) -> list:
    """(fix, apps using any construct it passes, those constructs, first failure) by apps, most first; engine work stays one row per construct."""
    groups = collections.defaultdict(list)
    for item in result["failing"]:
        groups[item["fix"] if item["fix"] != "engine work" else f"engine work ({item['key']})"].append(item)
    rows = [(fix, {app for app, keys in result["usage"].items() if keys & {item["key"] for item in items}}, [item["key"] for item in items],
             f"{items[0]['status']}: {items[0]['detail']}") for fix, items in groups.items()]
    return sorted(rows, key=lambda row: (-len(row[1]), row[0]))


def render_goals(result: dict, row: dict, before: dict | None) -> list:
    """The headline and its per-area table; the failing goals by area, most used first."""
    same = bool(before) and (before["corpus"], before["tool_version"]) == (row["corpus"], row["tool_version"])
    base = f"{before['sha']} -> {row['sha']}: {before['goals_ok']} -> {row['goals_ok']}" if same else f"{row['sha']} (level, no earlier row on this goal set): {row['goals_ok']}"
    lines = [f"GOALS PASSED: goals whose output on the panel is CPython's, counted per goal, summed over the {row['goals_total']} goals [{row['tier']}] {base} of {row['goals_total']} "
             f"= {percent(row['goals_ok'], row['goals_total'])}; usage-weighted share (each goal weighs the apps that use it, of {len(result['apps'])}) "
             f"{percent(row['goals_weight_ok'], row['goals_weight_total'])} = {row['goals_weight_ok']} of {row['goals_weight_total']} app uses",
             "  area                passed  goals   weighted share   share of the lost weight"]
    lost = row["goals_weight_total"] - row["goals_weight_ok"]
    for area, (passed, total, weight, weight_total) in row["goals_by_area"].items():
        lines.append(f"  {area:<19s} {passed:6d} {total:6d}   {percent(weight, weight_total):>14s}   {percent(weight_total - weight, lost):>8s}")
    failing = sorted((goal for goal in result["goals"] if goal["status"] != "pass"), key=lambda goal: (goal["area"], -goal["apps"], goal["id"]))
    lines.append(f"FAILING GOALS, {len(failing)} of {row['goals_total']}, by area, apps using the goal first:")
    lines += [f"  {goal['area']}: {goal['id']} ({goal['apps']} apps) {goal['status']}: {goal['detail'][:110]}" for goal in failing]
    return lines


def render(result: dict, row: dict, before: dict | None, top: int) -> str:
    apps, lines = result["apps"], render_goals(result, row, before)
    lines.append("CROSS-CHECK, the end-to-end apps:")
    lines.append(figure("APPS RUN", f"corpus apps ending in CPython's final state, summed over the {row['apps_total']} apps, 4,500 frames of 33 ms", row, before,
                        "apps_ok", "apps_total", "apps_ceiling"))
    lines.append(figure("WEIGHTED CONSTRUCTS", "(construct x apps using it) that run as on CPython, summed over the corpus", row, before,
                        "constructs_pass", "constructs_total", "constructs_ceiling"))
    lines.append(figure("OLD PROBES", "the fixed one-line probes (diagnostic), counted per probe", row, before,
                        "old_probes_ok", "old_probes_total", "old_probes_ceiling"))
    counts = collections.Counter(item["status"] for item in apps)
    lines.append(f"APPS THAT DO NOT RUN, of {len(apps)}: {counts['raises']} raise, {counts['limit']} stop on a bound of the document build "
                 f"(1024-byte value as JSON text, 64 keys a handler, 64 verbs; a network app's differ, unproved), {counts['differs']} end different, {counts['cpython']} CPython rejects")
    lines += [f"  {item['app']}: {item['status']}: {item['detail']}" for item in apps if item["status"] != "ok"]
    lines.append(f"FAILING CONSTRUCTS GROUPED BY THE FIX THAT PASSES THEM, by distinct apps using any of them (top {top} of {len(by_fix(result))}):")
    lines += [f"  {len(users):3d} apps  {fix}: {', '.join(keys)}  [{detail}]" for fix, users, keys, detail in by_fix(result)[:top]]
    modules = sorted(item["key"] for item in result["failing"] if item["key"].startswith("import:"))
    lines.append(f"CEILING: constructs CPython itself rejects {sum(item['status'] == 'cpython' for item in result['constructs'])}, modules the panel cannot import: {', '.join(modules) or 'none (the corpus imports only lumilang, json, math)'}")
    unprobed = sorted(item["key"] for item in result["constructs"] if item["existence_only"])
    lines.append(f"existence-only probes (name checked, behaviour not): {', '.join(unprobed) or 'none'}")
    return "\n".join(lines)


def command_measure(arguments) -> int:
    result = measure(arguments.switches)
    rows = read_ledger()
    row = ledger_row(result, arguments.reason or "")
    before = rows[-1] if rows else None
    print(render(result, row, before, arguments.top))
    drops = silent_drops(row, before)
    if arguments.record:
        if drops and not arguments.reason:
            print("python_score: refused, a fall needs --reason: " + "; ".join(drops))
            return 1
        LEDGER.parent.mkdir(exist_ok=True)
        with LEDGER.open("a") as ledger:
            ledger.write(json.dumps(row, separators=(",", ":")) + "\n")
        print(f"recorded in {LEDGER.relative_to(ROOT)}")
    elif drops:
        print("python_score: FELL against the last row: " + "; ".join(drops))
        return 1
    return 0


def command_check(_arguments) -> int:
    rows, problems = read_ledger(), []
    if not rows:
        problems.append("benchmarks/python-score.jsonl has no row")
    elif rows[-1]["corpus"] != corpus_hash():
        problems.append("the corpus, its mocks or its runner changed since the last row: run `measure --record --reason ...`")
    read_goals()
    manifest = json.loads((CORPUS / "MANIFEST.json").read_text())["apps"]
    if sorted(item["app"] for item in manifest) != [path.stem for path in corpus_paths()]:
        problems.append("MANIFEST.json and apps/ list different apps")
    print("\n".join(problems) or f"python_score: {len(rows)} rows, corpus {corpus_hash()} as in the last row")
    return int(bool(problems))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__.split("\n\n", 1)[1])
    commands = parser.add_subparsers(dest="command", required=True)
    measuring = commands.add_parser("measure", help="build, run, print the goals passed and the cross-checks")
    measuring.add_argument("--record", action="store_true", help="append the row to benchmarks/python-score.jsonl")
    measuring.add_argument("--reason", help="why a number fell or the corpus changed (recorded in the row)")
    measuring.add_argument("--switches", help="python-switches.yml to read flash costs from (default: the tree's, else PR 5085's branch)")
    measuring.add_argument("--top", type=int, default=15, help="failing constructs to list")
    measuring.set_defaults(run=command_measure)
    commands.add_parser("check", help="the goals, the manifest and the last row agree with the corpus (no build)").set_defaults(run=command_check)
    arguments = parser.parse_args()
    return arguments.run(arguments)


if __name__ == "__main__":
    sys.exit(main())
