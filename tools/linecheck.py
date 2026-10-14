#!/usr/bin/env python3
"""linecheck — every console line type the page or the fleet API reads has a firmware that prints it.

A reader without an emitter waits for a line no board sends: `touch_bus` was read at four API sites for days and never
printed. This lists every type read as `.t === "x"` (and its Python and SQL forms) in the page (tools/fpflow.js), the
board-fingerprint package (lumilang-tools) and lumilang-fleet-api's boards and setups, and every `"t":"x"` a firmware source
prints (probe/, panel/main/, components/) or the page makes itself (`{t: 'sent'}` in tools/fpflow.js).

    linecheck.py check      fail on a type read and printed by nothing, or a RECORDED type the recorded runs lack
    linecheck.py list       every read type, its first reader and its emitter
    linecheck.py selftest   fixtures: proves `check` fails on a reader without an emitter

RECORDED names the types only the guided-run firmware printed; they are still read from its recorded runs
(probe/test/runs/). A check that finds no readers or no emitters has not run, and fails.  @req WEB-34 @req HW-34
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RECORDED = {"pin": "a pin's reading", "verdict": "the backlight verdict", "panel_class": "the declared panel class"}
EMITTER_DIRECTORIES = ("probe/main", "probe/components", "panel/main", "components")
PRINTED = re.compile(r'\\"t\\":\\"(\w+)\\"')
PAGE_MADE = re.compile(r"\{\s*t:\s*['\"](\w+)['\"]")
READS = (re.compile(r"(?<!typeof )(?:\b\w+\.)t\s*===?\s*['\"](\w+)['\"]"),
         re.compile(r"(?:\.get\(\"t\"\)|\[\"t\"\]|(?<![\w.])t)\s*==\s*\"(\w+)\""),
         re.compile(r"->>'t'\s*=\s*'(\w+)'"))


def readers(root):
    package = root / "lumilang-tools" / "packages" / "board-fingerprint"
    api = root / "lumilang-fleet-api" / "src"
    for need in (package, api):
        if not need.is_dir():
            raise SystemExit(f"linecheck: {need.relative_to(root)} is not checked out, so its readers cannot be read")
    files = [root / "tools" / "fpflow.js", *sorted(package.glob("*.js")), *sorted((package / "python").glob("board_*.py")),
             *sorted((api / "boards").rglob("*.ts")), *sorted((api / "setups").rglob("*.ts"))]
    found = {}
    for path in files:
        for number, text in enumerate(path.read_text().splitlines(), 1):
            for pattern in READS:
                for match in pattern.finditer(text):
                    found.setdefault(match[1], f"{path.relative_to(root)}:{number}")
    return found


def emitters(root):
    found = {}
    for base in EMITTER_DIRECTORIES:
        for path in sorted((root / base).rglob("*.c")):
            if "/test/" not in path.as_posix():
                for match in PRINTED.finditer(path.read_text(errors="replace")):
                    found.setdefault(match[1], str(path.relative_to(root)))
    for match in PAGE_MADE.finditer((root / "tools" / "fpflow.js").read_text()):
        found.setdefault(match[1], "tools/fpflow.js (the page's own)")
    return found


def recorded_types(root):
    text = "".join(path.read_text(errors="replace") for path in sorted((root / "probe" / "test" / "runs").glob("*.jsonl")))
    return {name for name in RECORDED if re.search(r'"t":\s*"%s"' % name, text)}


def problems(root):
    read, printed = readers(root), emitters(root)
    if len(read) < 5 or len(printed) < 10:
        return [f"found {len(read)} read types and {len(printed)} printed ones: the scan did not run"]
    found = [f"{name} is read at {where} and printed by nothing" for name, where in sorted(read.items())
             if name not in printed and name not in RECORDED]
    found += [f"{name} is allowed as recorded, and no recorded run holds it" for name in sorted(set(RECORDED) - recorded_types(root))]
    return found


def selftest():
    import tempfile
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        for relative, text in {
            "tools/fpflow.js": "if (line.t === 'hello') go(); loop.lines.push({t: 'sent'});\n" + "".join(f"if (l.t === 'r{index}') x();\n" for index in range(5)),
            "lumilang-tools/packages/board-fingerprint/rank.js": 'if (l.t === "touch_bus") inv.touch_bus = l;\nif (typeof o.t === "string") ok();\n',
            "lumilang-fleet-api/src/boards/routes.ts": "select body from setups.trace where body->>'t' = 'i2cscan'\n",
            "probe/main/console.c": "".join(f'probe_emitf("{{\\"t\\":\\"{name}\\"}}");\n' for name in ["hello", "i2cscan", *(f"r{index}" for index in range(5)), *(f"e{index}" for index in range(5))]),
            "probe/test/runs/run.jsonl": '{"t":"pin"}\n{"t":"verdict"}\n{"t":"panel_class"}\n',
        }.items():
            (root / relative).parent.mkdir(parents=True, exist_ok=True)
            (root / relative).write_text(text)
        (root / "lumilang-fleet-api/src/setups").mkdir(parents=True)
        found = problems(root)
        assert found == ["touch_bus is read at lumilang-tools/packages/board-fingerprint/rank.js:1 and printed by nothing"], found
        (root / "probe/main/console.c").write_text((root / "probe/main/console.c").read_text() + 'probe_emitf("{\\"t\\":\\"touch_bus\\"}");\n')
        assert problems(root) == [], problems(root)
        (root / "probe/test/runs/run.jsonl").write_text('{"t":"pin"}\n')
        assert problems(root) == ["panel_class is allowed as recorded, and no recorded run holds it",
                                  "verdict is allowed as recorded, and no recorded run holds it"], problems(root)
        (root / "probe/main/console.c").write_text("")
        assert problems(root)[0].endswith("the scan did not run"), problems(root)
    print("linecheck selftest: a reader without an emitter, a stale recorded type and an empty scan each fail")
    return 0


def main(argv):
    command = argv[1] if len(argv) > 1 else "check"
    if command in ("-h", "--help"):
        print(__doc__)
        return 0
    if command == "selftest":
        return selftest()
    if command == "list":
        printed = emitters(ROOT)
        for name, where in sorted(readers(ROOT).items()):
            print(f"{name:16} read at {where}; {printed.get(name) or ('recorded: ' + RECORDED[name] if name in RECORDED else 'NOT PRINTED')}")
        return 0
    if command != "check":
        print(__doc__, file=sys.stderr)
        return 2
    found = problems(ROOT)
    for problem in found:
        print(f"linecheck: {problem}")
    print(f"linecheck: {len(readers(ROOT))} read types, every one printed" if not found else
          "linecheck: a reader waits for a line no firmware prints: add the emitter in probe/ or remove the reader")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
