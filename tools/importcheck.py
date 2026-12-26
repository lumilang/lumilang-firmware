#!/usr/bin/env python3
"""importcheck - a name imported from a module of this tree is a name that module defines. @req CI-62

    importcheck.py check [--root DIR]   every `from <our module> import <name>` resolves
    importcheck.py selftest            each finding, planted and watched fail

A module that cannot be imported fails nothing today: a suite is run by a CI job gated on its own read list, so a
removal somewhere else leaves it dead until someone touches it. `panel/test/qemu_python.py` imported two helpers that
plugin/test/test_qemu.py had stopped defining, and the owner's install flows could not build an image for eight hours
with every job green. This reads the imports instead of running them, in under a second, with no ESP-IDF and no QEMU.

Out of scope: a third-party or generated module, a name made at runtime (`globals()[...]`, a star import), and a module
outside this tree - pip and ESP-IDF own those. A star import is reported once, because it hides exactly this fault.
"""
import argparse
import ast
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# Trees whose Python this repository does not own: a build tree, a dependency, and every submodule, each of which has
# its own copy of this check to run.
SKIP = ("managed_components", "build", "node_modules", ".git", "venv", "third_party", "idf")


def submodules(root):
    modules = root / ".gitmodules"
    if not modules.exists():
        return set()
    return {line.split("=", 1)[1].strip() for line in modules.read_text().splitlines() if line.strip().startswith("path")}


def our_files(root):
    skip = SKIP + tuple(submodules(root))
    return sorted(path for path in root.rglob("*.py")
                  if not any(part in skip for part in path.relative_to(root).parts))


def bound_by(target, names):
    """Every name one assignment target binds, `a, (b, *rest) = ...` included."""
    if isinstance(target, ast.Name):
        names.add(target.id)
    elif isinstance(target, ast.Starred):
        bound_by(target.value, names)
    elif isinstance(target, (ast.Tuple, ast.List)):
        for part in target.elts:
            bound_by(part, names)


def bodies_under(node):
    """The statement lists a module-level block hands on: a try/else, an if, a with, a loop."""
    if isinstance(node, (ast.If, ast.Try, ast.With, ast.AsyncWith, ast.For, ast.AsyncFor)):
        return [getattr(node, part, None) or [] for part in ("body", "orelse", "finalbody")] \
            + [handler.body for handler in getattr(node, "handlers", []) or []]
    return []


def names_bound_here(node, names):
    """Every name one module-level statement binds, the block it opens left to the caller."""
    if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
        names.add(node.name)
    elif isinstance(node, (ast.Assign, ast.AugAssign, ast.AnnAssign)):
        for target in getattr(node, "targets", None) or [node.target]:
            bound_by(target, names)
    elif isinstance(node, (ast.For, ast.AsyncFor)):
        bound_by(node.target, names)
    elif isinstance(node, (ast.Import, ast.ImportFrom)):
        names.update((alias.asname or alias.name.split(".")[0]) for alias in node.names)


def defined_names(tree):
    """Every module-level name a file binds: a def, a class, an assignment, an import, or a block around one."""
    names = set()
    waiting = [tree.body]
    while waiting:
        for node in waiting.pop():
            names_bound_here(node, names)
            waiting.extend(bodies_under(node))
    return names


def module_files(root):
    """The modules this tree offers under a bare name, as the `sys.path` inserts in these tests make them."""
    offered = {}
    for path in our_files(root):
        offered.setdefault(path.stem, []).append(path)
    return offered


def candidates(root, offered, module):
    """The files of this tree an import could mean. A dotted name is a package path, not one of these bare modules:
    `from http.server import ...` is the standard library whatever mcp/server.py holds."""
    if "." in module:
        dotted = root / (module.replace(".", "/") + ".py")
        return [dotted] if dotted.exists() else []
    return offered.get(module, [])


def names_of(source, read):
    """The module-level names of `source`, read once; None where it will not parse."""
    if source not in read:
        try:
            read[source] = defined_names(ast.parse(source.read_text(errors="replace"), str(source)))
        except SyntaxError:
            read[source] = None
    return read[source]


def import_faults(path, node, where, read, root):
    """Every name one `from ... import ...` takes that no candidate module of this tree defines."""
    # Several files of this tree offer the same bare name and which one runs is sys.path's; a name none of them
    # defines is broken whichever it is, and that is the only thing this can say without guessing.
    known = [names for names in (names_of(source, read) for source in where) if names is not None]
    if not known:
        return []
    named = ", ".join(str(source.relative_to(root)) for source in where)
    out = []
    for alias in node.names:
        if alias.name == "*":
            out.append(f"{path.relative_to(root)}:{node.lineno}: `from {node.module} import *` hides whether a name is "
                       f"still there; name what it takes")
        elif all(alias.name not in one for one in known):
            out.append(f"{path.relative_to(root)}:{node.lineno}: imports `{alias.name}` from {named}, "
                       f"which does not define it")
    return out


def findings(root):
    """Every imported name its module does not define, in the words of whoever has to fix it."""
    offered = module_files(root)
    read = {}
    out = []
    for path in our_files(root):
        try:
            tree = ast.parse(path.read_text(errors="replace"), str(path))
        except SyntaxError as broken:
            out.append(f"{path.relative_to(root)}: will not parse: {broken.msg} at line {broken.lineno}")
            continue
        for node in ast.walk(tree):
            if not isinstance(node, ast.ImportFrom) or node.level or not node.module:
                continue
            where = [source for source in candidates(root, offered, node.module) if source != path]
            if where:
                out += import_faults(path, node, where, read, root)
    return out


def command_check(options):
    root = Path(options.root).resolve() if options.root else ROOT
    found = findings(root)
    for one in found:
        print("importcheck: " + one)
    files = len(our_files(root))
    if not files:
        print(f"importcheck: no Python under {root}, so nothing was checked")
        return 2
    print(f"importcheck: {files} file(s) read, " + ("every imported name is defined" if not found else f"{len(found)} broken import(s)"))
    return 1 if found else 0


FIXTURE_SOURCE = "import os\n\n\ndef helper():\n    return os.getcwd()\n\n\nVALUE = 3\nLEFT, RIGHT = 1, 2\n"
FIXTURE_CASES = (
    ("a name the module defines", "from fixture_source import helper\n", 0),
    ("a value the module defines", "from fixture_source import VALUE\n", 0),
    ("a name the module imports itself", "from fixture_source import os\n", 0),
    ("a name nobody defines", "from fixture_source import gone\n", 1),
    ("one good name beside a missing one", "from fixture_source import helper, gone\n", 1),
    ("a star import", "from fixture_source import *\n", 1),
    ("a module outside this tree", "from pathlib import Path\n", 0),
    ("a name bound by unpacking", "from fixture_source import LEFT\n", 0),
)


def command_selftest(options):
    """Every finding `check` claims, planted on purpose: a check nobody has watched fail is not a check."""
    import tempfile
    wrong = 0
    for what, reader, want in FIXTURE_CASES:
        with tempfile.TemporaryDirectory() as where:
            tree = Path(where)
            (tree / "fixture_source.py").write_text(FIXTURE_SOURCE)
            (tree / "fixture_reader.py").write_text(reader)
            got = len(findings(tree))
            right = bool(got) == bool(want)
            wrong += not right
            print(f"importcheck selftest: {'ok   ' if right else 'FAIL '} {what} -> {got} finding(s)")
    print(f"importcheck selftest: {len(FIXTURE_CASES) - wrong} of {len(FIXTURE_CASES)} as claimed")
    return 1 if wrong else 0


def main(argv):
    parser = argparse.ArgumentParser(prog="importcheck", description=__doc__.split("\n\n")[0],
                                    formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    verbs = parser.add_subparsers(dest="verb", required=True)
    for name, handler in (("check", command_check), ("selftest", command_selftest)):
        verb = verbs.add_parser(name)
        verb.set_defaults(handler=handler, root=None)
        if name == "check":
            verb.add_argument("--root", help="read this tree instead of the repository")
    options = parser.parse_args(argv)
    return options.handler(options)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
