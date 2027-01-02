#!/usr/bin/env python3
"""The panel's Python: which version and which ability each of its names came with, and what an app's script needs of it.

    python3 plugin/python_names.py <script.py> ...    what each script needs

caps/cap_python/names.json holds, for each name, "<version> <ability> <arguments>", with arguments it took later behind, "1-2@1.3"; and for each
way to write that is no name, such as `async`, the same. A version is major.minor: a minor adds, a major takes away or changes, and a panel
runs what was written for its major and its minor or a lower one. @req PLG-209"""
import ast
import json
import sys
from pathlib import Path

NAMES = Path(__file__).resolve().parent / "caps" / "cap_python" / "names.json"
FIRST = (1, 0)   # what the panels before PLG-209 have and do not say
CATCHES_MISSING = {"ImportError", "AttributeError", "NameError", "Exception", "BaseException"}


def version_of(text):
    """(1, 10) of "1.10"; ValueError for anything else."""
    major, _, minor = text.partition(".") if isinstance(text, str) else ("", "", "")   # a JSON number 1.10 is 1.1
    if not (major.isdigit() and minor.isdigit()):
        raise ValueError(f"{text!r} is no version: it is written major.minor, as a text")
    return int(major), int(minor)


def read(path=NAMES):
    return json.loads(path.read_text())


def fits(call, form, name):
    """Whether a call as it is written fits a name's arguments: "1-2", "0+,names" or "url,[body],[timeout=]"."""
    if any(isinstance(one, ast.Starred) for one in call.args) or any(one.arg is None for one in call.keywords):
        return True   # f(*all): what it holds, the code does not say
    count = len(call.args) + name.startswith(".")
    if form[0].isdigit():
        least, _, most = form.partition("-")
        return "+" in form or count <= int(most or least)
    places = [one.strip("[]") for one in form.split(",")]
    return count <= sum("=" not in one for one in places) and {one.arg for one in call.keywords} <= {one.strip("=") for one in places}


def own_members(tree):
    """The names of what the script's own objects have."""
    own = {node.attr for node in ast.walk(tree) if isinstance(node, ast.Attribute) and isinstance(node.ctx, ast.Store)}
    for part in [part for kind in ast.walk(tree) if isinstance(kind, ast.ClassDef) for part in kind.body]:
        if isinstance(part, (ast.FunctionDef, ast.AsyncFunctionDef)):
            own.add(part.name)
        elif isinstance(part, ast.Assign):
            own |= {target.id for target in part.targets if isinstance(target, ast.Name)}
    return own


class Reader(ast.NodeVisitor):
    """What a script uses without a guard, where a panel that lacks it is not expected."""

    def __init__(self, names, tree):
        self.names, self.guards, self.found, self.asked = names, 0, {}, set()
        self.bound = {}   # a variable: the module or name it stands for
        for node in ast.walk(tree):   # NEW = lumilang.version >= (1, 1), and then `if NEW:`
            if isinstance(node, ast.Assign) and self.asks(node.value):
                self.asked |= {target.id for target in node.targets if isinstance(target, ast.Name)}
        self.own = own_members(tree)

    def asks(self, test):
        """Whether an expression looks at what the panel has: hasattr(), getattr() with a third argument, lumilang.version, or a variable that holds one of them."""
        for node in ast.walk(test):
            if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and (node.func.id == "hasattr" or node.func.id == "getattr" and len(node.args) == 3):
                return True
            if isinstance(node, ast.Name) and node.id in self.asked:
                return True
            if isinstance(node, ast.Attribute) and node.attr == "version" and isinstance(node.value, ast.Name) and node.value.id == "lumilang":
                return True
        return False

    def use(self, name, call=None):
        """Notes a name, or the version whose arguments a call of it fits."""
        if self.guards or name not in self.names:
            return
        since, ability, *forms = self.names[name].split()
        later = [form.split("@") for form in forms[1:]] if call and forms and not fits(call, forms[0], name) else []
        for form, version in later:
            since = version
            if fits(call, form, name):
                break
        self.found[name, call] = (version_of(since), ability)

    def path_of(self, node):
        """"lumilang.http" of an expression that names it, through whatever it was imported as; "" for anything else."""
        if isinstance(node, ast.Name):
            return self.bound.get(node.id, "")
        inner = self.path_of(node.value) if isinstance(node, ast.Attribute) else ""
        return f"{inner}.{node.attr}" if inner else ""

    def guarded(self, nodes, guard):
        self.guards += guard
        for node in nodes:
            self.visit(node)
        self.guards -= guard

    def visit_Import(self, node):
        for alias in node.names:
            self.use(alias.name)
            self.bound[alias.asname or alias.name] = alias.name

    def visit_ImportFrom(self, node):
        self.use(node.module)
        for alias in node.names:
            self.use(f"{node.module}.{alias.name}")
            self.bound[alias.asname or alias.name] = f"{node.module}.{alias.name}"

    def visit_Attribute(self, node):
        path = self.path_of(node)
        self.use(path)
        if not path and node.attr not in self.own and version_of(self.names.get(f".{node.attr}", "1.0").split()[0]) > FIRST:   # a method: of what, the code does not say
            self.use(f".{node.attr}")
        self.visit(node.value)

    def visit_Name(self, node):   # a bound one was counted where it was bound
        if node.id not in self.bound and isinstance(node.ctx, ast.Load):
            self.use(f"builtins.{node.id}")

    def visit_Assign(self, node):
        self.visit(node.value)
        path = self.path_of(node.value)
        for target in node.targets:
            self.visit(target)
            if path and isinstance(target, ast.Name):   # opens = lumilang.json.stream
                self.bound[target.id] = path

    def visit_Call(self, node):
        path = self.path_of(node.func)
        if isinstance(node.func, ast.Name) and node.func.id == "getattr" and len(node.args) == 2 and isinstance(node.args[1], ast.Constant):
            self.use(f"{self.path_of(node.args[0])}.{node.args[1].value}")
        method = "" if path else getattr(node.func, "attr", "")
        if path or method not in self.own:
            self.use(path or f".{method}", node)
        self.generic_visit(node)

    def visit_Try(self, node):
        caught = {getattr(part, "id", "") for handler in node.handlers for part in (getattr(handler.type, "elts", None) or [handler.type])}
        self.guarded(node.body, bool(caught & CATCHES_MISSING) or any(handler.type is None for handler in node.handlers))
        self.guarded([*node.handlers, *node.orelse, *node.finalbody], False)

    def visit_ExceptHandler(self, node):
        self.guarded(node.body, False)

    def visit_If(self, node):
        self.guarded([node.test, *node.body, *node.orelse], self.asks(node.test))

    def visit_IfExp(self, node):
        self.guarded([node.test, node.body, node.orelse], self.asks(node.test))

    def visit_BoolOp(self, node):   # hasattr(lumilang, "storage") and lumilang.storage.get("a")
        self.guarded(node.values, self.asks(node))


def waits(tree):
    """Whether the script waits with `async` or `await`. No guard helps: a panel that cannot compile it refuses the whole script."""
    return any(isinstance(node, (ast.AsyncFunctionDef, ast.Await, ast.AsyncFor, ast.AsyncWith)) for node in ast.walk(tree))


def takes_filter(tree):
    """Whether one `.stream` may be given a jq filter: any but xml's and one called with a list as it stands. @req PLG-193"""
    nodes = list(ast.walk(tree))
    lists = {node.func for node in nodes if isinstance(node, ast.Call) and node.args and isinstance(node.args[0], (ast.List, ast.Tuple))}
    return any(isinstance(node, ast.Attribute) and node.attr == "stream" and node not in lists
               and "xml" not in (getattr(node.value, "attr", ""), getattr(node.value, "id", "")) for node in nodes)


def needs(source, stated=None):
    """(version, abilities) of a script. `stated`, the manifest's own version, stands in place of what the names say, never below the syntax."""
    tree, held = ast.parse(source), read()
    reader = Reader(held["names"], tree)
    reader.visit(tree)
    uses = list(reader.found.values())
    ways = {way: (version_of(entry.split()[0]), entry.split()[1]) for way, entry in held["ways"].items()}
    uses += [ways["async"]] * waits(tree) + [ways["json filter"]] * takes_filter(tree)
    least = ways["async"][0] if waits(tree) else FIRST
    abilities = {ability for _, ability in uses} - {"python"}
    if stated is None:
        return max([FIRST, *(version for version, _ in uses)]), abilities
    version = version_of(stated)
    if version < least:
        raise ValueError(f"its manifest states Python {stated}, and the script holds `async` or `await`, which only {least[0]}.{least[1]} can read")
    return version, abilities


def needs_as_caps(source, stated=None):
    """What a script needs, by the names a panel announces: python-net, python-1.1. That it needs 1.0 goes unsaid, as on the panels that have it."""
    version, abilities = needs(source, stated)
    return sorted(abilities) + [f"python-{version[0]}.{version[1]}"] * (version > FIRST)


if __name__ == "__main__":
    for script in sys.argv[1:]:
        print(script, *(needs_as_caps(Path(script).read_text()) or ["python 1.0"]))
