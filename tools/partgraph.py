#!/usr/bin/env python3
"""partgraph - which renderer part calls which, held to the layer map in lumilang/engine/CLAUDE.md.

    partgraph.py check                    fail on an upward call or forward declaration not in the baseline, or a baseline entry that is gone
    partgraph.py record                   rewrite the baseline to today's (a shrink; a raise needs a reviewed reason)
    partgraph.py show [--all]             the upward calls (--all: every cross-part call), one line per part pair
    partgraph.py layers                   each layer with its parts

lumilang.c is one translation unit built from `lumilang_*.inc` parts. The parts are ordered into layers
(table "Layers" in lumilang/engine/CLAUDE.md, the one copy of the map); a part may call its own layer and
lower ones. A call from a lower layer into a higher one is UPWARD: it needs a forward declaration. Both are
the coupling this tool counts, the upward call as `caller -> callee: symbol` and each forward declaration of a
part's static function as `forward: name`. The baseline (tools/partgraph-baseline.txt) holds one line each and only shrinks.

An edge is an identifier that another part defines, used as a call, as `&name`, or as a bare
callback argument; a name the part also declares as a local is not counted. Names are read from
token streams (tools/loopscan.py's lexer), so a comment never makes an edge.

Not seen: a call through a function pointer stored in a struct, a name built by a macro.

@req CI-31
"""
import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import loopscan  # noqa: E402  (the C lexer and function finder)

ROOT = Path(__file__).resolve().parent.parent
MAIN = ROOT / "lumilang" / "engine"
LAYER_DOCUMENT = MAIN / "CLAUDE.md"
BASELINE = ROOT / "tools" / "partgraph-baseline.txt"
ENTRY_PART = "lumilang.c"
INTERNAL_HEADER = "lumilang_internal.h"
LAYER_ROW = re.compile(r"^\|\s*(\d+)\s*\|\s*`?(\w+)`?\s*\|(.*)\|\s*$")
PART_NAME = re.compile(r"`(lumilang[\w.]*)`")
BEFORE_REFERENCE = {"=", ",", "("}
AFTER_REFERENCE = {",", ")", ";"}
AFTER_DECLARED_NAME = {"=", ";", ",", ")", "["}
NOT_A_TYPE = loopscan.KEYWORDS | {"case", "goto", "else"}


def read_layers():
    """({part file: (layer number, layer name)}, [layer names bottom first]) from the "Layers" table."""
    layer_of_part, layer_names = {}, []
    for line in LAYER_DOCUMENT.read_text().splitlines():
        row = LAYER_ROW.match(line)
        if not row:
            continue
        number, name = int(row.group(1)), row.group(2)
        layer_names.append(name)
        for part in PART_NAME.findall(row.group(3)):
            file = part if "." in part else part + ".inc"
            layer_of_part[file] = (number, name)
    return layer_of_part, layer_names


def read_tokens(file):
    return loopscan.lex((MAIN / file).read_text())[0]


def function_owners(tokens_of_part):
    """{function name: part file} over every part; the first definition wins."""
    owner = {}
    for file, tokens in tokens_of_part.items():
        for name, *_ in loopscan.definitions(tokens):
            owner.setdefault(name, file)
    return owner


def prototype_tokens(tokens):
    """Indexes of the tokens in file-scope statements with no `=`: prototypes and typedefs, which call nothing."""
    skipped, statement_start, index = set(), 0, 0
    while index < len(tokens):
        text = tokens[index][1]
        if text in "([{":
            index = loopscan.match_close(tokens, index)
            if text == "{":
                statement_start = index + 1
        elif text == ";":
            if not any(token[1] == "=" for token in tokens[statement_start:index]):
                skipped.update(range(statement_start, index + 1))
            statement_start = index + 1
        index += 1
    return skipped


def declared_locally(tokens, name):
    """Whether `name` is also a variable or parameter somewhere in these tokens: `type name` then a closer."""
    for index in range(1, len(tokens) - 1):
        if tokens[index][1] != name:
            continue
        before, after = tokens[index - 1], tokens[index + 1][1]
        if after in AFTER_DECLARED_NAME and (before[1] == "*" or (before[0] == "id" and before[1] not in NOT_A_TYPE)):
            return True
        if before[1] == "," and after == "=":   # the second declarator of `T a = x, name = y;`
            return True
    return False


def references(file, tokens, owner):
    """{callee name: owning part} for every other-part function this part uses."""
    found, shadowed, prototypes = {}, {}, prototype_tokens(tokens)
    for index, (kind, text, _) in enumerate(tokens):
        if kind != "id" or text not in owner or owner[text] == file or index in prototypes:
            continue
        before = tokens[index - 1][1] if index else ""
        after = tokens[index + 1][1] if index + 1 < len(tokens) else ""
        if before in (".", "->"):
            continue
        if after == "(":
            found[text] = owner[text]
        elif before == "&" or (before in BEFORE_REFERENCE and after in AFTER_REFERENCE):
            if text not in shadowed:
                shadowed[text] = declared_locally(tokens, text)
            if not shadowed[text]:
                found[text] = owner[text]
    return found


def forward_declarations(tokens_of_file, owner):
    """Names of the parts' static functions declared by a file-scope prototype, in a part or in lumilang_internal.h."""
    names = set()
    for tokens in tokens_of_file.values():
        for index in prototype_tokens(tokens):
            if tokens[index][1] == "(" and index and tokens[index - 1][1] in owner and tokens[index - 1][0] == "id":
                start = index
                while start and tokens[start - 1][1] not in (";", "}", "{"):
                    start -= 1
                if tokens[start][1] == "static":
                    names.add(tokens[index - 1][1])
    return names


def build_graph():
    """(layers, calls, forwards): calls = sorted [(caller part, callee part, symbol)] over every cross-part use."""
    layer_of_part, _ = read_layers()
    files = sorted(set(layer_of_part) | {ENTRY_PART} | {path.name for path in MAIN.glob("lumilang_*.inc")})
    missing = [file for file in files if file not in layer_of_part]
    if missing:
        sys.exit(f"partgraph: not in the Layers table of lumilang/engine/CLAUDE.md: {', '.join(missing)}")
    tokens_of_part = {file: read_tokens(file) for file in files}
    owner = function_owners(tokens_of_part)
    calls = []
    for file, tokens in tokens_of_part.items():
        for name, part in references(file, tokens, owner).items():
            calls.append((file, part, name))
    tokens_of_file = dict(tokens_of_part)
    if (MAIN / INTERNAL_HEADER).exists():
        tokens_of_file[INTERNAL_HEADER] = read_tokens(INTERNAL_HEADER)
    return layer_of_part, sorted(calls), sorted(forward_declarations(tokens_of_file, owner))


def calls_to_higher_layers(layer_of_part, calls):
    return [call for call in calls if layer_of_part[call[1]][0] > layer_of_part[call[0]][0]]


def call_line(call):
    caller, callee, symbol = call
    return f"{caller} -> {callee}: {symbol}"


def read_baseline():
    if not BASELINE.exists():
        return set()
    lines = (line.split(" # ")[0].strip() for line in BASELINE.read_text().splitlines())   # a raise's reason follows " # "
    return {line for line in lines if line and not line.startswith("#")}


HEADER = """# Upward calls of the renderer's parts (a lower layer calling a higher one, lumilang/engine/CLAUDE.md "Layers") and the
# forward declarations of their static functions. `python3 tools/partgraph.py check`; this file only shrinks.
# A raise is a hand-added line with `# <reason>`.
"""


def current_lines(layer_of_part, calls, forwards):
    return {call_line(call) for call in calls_to_higher_layers(layer_of_part, calls)} | {f"forward: {name}" for name in forwards}


def command_check():
    layer_of_part, calls, forwards = build_graph()
    now = current_lines(layer_of_part, calls, forwards)
    baseline = read_baseline()
    new, gone = sorted(now - baseline), sorted(baseline - now)
    for line in new:
        print(f"NEW {'forward declaration' if line.startswith('forward:') else 'upward call'}: {line}")
    for line in gone:
        print(f"GONE from the code, still in the baseline: {line}")
    if new:
        print("partgraph: a lower layer now calls a higher one, or a function needs a forward declaration; "
              "define it below its callers, or pass it in (lumilang/engine/CLAUDE.md, Layers)")
    if gone:
        print("partgraph: run `python3 tools/partgraph.py record` to lower the baseline")
    if new or gone:
        return 1
    higher_call_count = sum(1 for line in now if not line.startswith("forward:"))
    print(f"partgraph: {higher_call_count} upward calls and {len(now) - higher_call_count} forward declarations, none new")
    return 0


def command_record():
    layer_of_part, calls, forwards = build_graph()
    now = sorted(current_lines(layer_of_part, calls, forwards))
    held = BASELINE.read_text().splitlines() if BASELINE.exists() else []
    reasons = {line.split("#")[0].strip(): line for line in held if "#" in line and not line.startswith("#")}
    BASELINE.write_text(HEADER + "\n".join(reasons.get(line, line) for line in now) + "\n")
    print(f"partgraph: wrote {len(now)} lines to {BASELINE.name}")
    return 0


def command_show(show_all):
    layer_of_part, calls, forwards = build_graph()
    symbols_of_pair = {}
    for caller, callee, symbol in (calls if show_all else calls_to_higher_layers(layer_of_part, calls)):
        symbols_of_pair.setdefault((caller, callee), []).append(symbol)
    for (caller, callee), symbols in sorted(symbols_of_pair.items(), key=lambda pair: (layer_of_part[pair[0][0]][0], pair[0])):
        caller_layer, callee_layer = layer_of_part[caller][0], layer_of_part[callee][0]
        arrow = "^" if callee_layer > caller_layer else "v" if callee_layer < caller_layer else "="
        print(f"{layer_of_part[caller][1]}/{caller} {arrow} {layer_of_part[callee][1]}/{callee}: {' '.join(sorted(symbols))}")
    call_count = sum(len(symbols) for symbols in symbols_of_pair.values())
    print(f"{call_count} calls over {len(symbols_of_pair)} part pairs; {len(forwards)} forward declarations")
    return 0


def command_layers():
    layer_of_part, layer_names = read_layers()
    for number, name in enumerate(layer_names):
        members = sorted(file for file, (layer, _) in layer_of_part.items() if layer == number)
        print(f"{number} {name}: {' '.join(members)}")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    subcommands = parser.add_subparsers(dest="command", required=True)
    subcommands.add_parser("check")
    subcommands.add_parser("record")
    show = subcommands.add_parser("show")
    show.add_argument("--all", action="store_true")
    subcommands.add_parser("layers")
    arguments = parser.parse_args()
    if arguments.command == "check":
        return command_check()
    if arguments.command == "record":
        return command_record()
    if arguments.command == "show":
        return command_show(arguments.all)
    return command_layers()


if __name__ == "__main__":
    sys.exit(main())
