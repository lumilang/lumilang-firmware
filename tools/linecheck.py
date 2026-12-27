#!/usr/bin/env python3
"""linecheck — every console line type the page or the fleet API reads has a firmware that prints it, and every source the panel reports is one the API stores.

A reader without an emitter waits for a line no board sends: `touch_bus` was read at four API sites for days and never
printed. This lists every type read as `.t === "x"` (and its Python and SQL forms) in the page (tools/fpflow.js and tools/mksite.py, which
holds the install flow's own switch), the
board-fingerprint package (lumilang-tools), the tid tally (tools/tidtally.py) and lumilang-fleet-api's boards and setups, and every `"t":"x"` a firmware source
prints (probe/, panel/main/, components/) or the page makes itself (`{t: 'sent'}` in tools/fpflow.js).

    linecheck.py check      fail on a type read and printed by nothing, or a panel source the API refuses (SRV-86)
                            --without-service: only what the page and the package read (the service's source is private)
    linecheck.py list       every read type, its first reader and its emitter
    linecheck.py selftest   fixtures: proves `check` fails on a reader without an emitter

A type only removed firmware printed has no reader. A check that finds no readers or no emitters has not run, and
fails.  @req WEB-34 @req HW-34 @req SRV-86
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EMITTER_DIRECTORIES = ("probe/main", "panel/main", "components")
PRINTED = re.compile(r'\\"t\\":\\"(\w+)\\"')
PAGE_MADE = re.compile(r"\{\s*t:\s*['\"](\w+)['\"]")
READS = (re.compile(r"(?<!typeof )(?:\b\w+\.)t\s*===?\s*['\"](\w+)['\"]"),
         re.compile(r"(?:\.get\(\"t\"\)|\[\"t\"\]|(?<![\w.])t)\s*[!=]=\s*\"(\w+)\""),
         re.compile(r"->>'t'\s*=\s*'(\w+)'"))


def readers(root, service=True):
    package = root / "lumilang-tools" / "packages" / "board-fingerprint"
    api = root / "lumilang-fleet-api" / "src"
    for need in (package, api) if service else (package,):
        if not need.is_dir():
            raise SystemExit(f"linecheck: {need.relative_to(root)} is not checked out, so its readers cannot be read")
    files = [root / "tools" / "fpflow.js", root / "tools" / "tidtally.py", *sorted(package.glob("*.js")), *sorted((package / "python").glob("board_*.py")),
             *(path for part in ("boards", "setups") if service for path in sorted((api / part).rglob("*.ts")))]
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


SOURCE_CALL = re.compile(r"\b(?:panel_settings_propose|panel_settings_try|panel_orient_confirm|trial_start)\(")
SOURCE_DEFINE = re.compile(r'^#define SOURCE\s+"(\w+)"', re.M)
API_SOURCES = re.compile(r"const Source = z\.enum\(\[([^\]]*)\]\)")


def panel_sources(root):
    """The source names the panel passes to a settings trial, which its confirmation report carries as `source`."""
    found = {}
    for path in sorted((root / "panel" / "main").glob("*.c")):
        text = path.read_text(errors="replace")
        for match in SOURCE_CALL.finditer(text):
            depth, end = 1, match.end()
            while depth and end < len(text):
                depth += {"(": 1, ")": -1}.get(text[end], 0)
                end += 1
            for name in re.findall(r'"(\w+)"', text[match.end():end]):
                found.setdefault(name, path.name)
        for name in SOURCE_DEFINE.findall(text):
            found.setdefault(name, path.name)
    return found


def api_sources(root):
    text = (root / "lumilang-fleet-api" / "src" / "setups" / "screens.ts").read_text()
    return set(re.findall(r'"(\w+)"', API_SOURCES.search(text)[1])) if API_SOURCES.search(text) else set()


def problems(root, service=True):
    """What the page, the package and, with `service`, the setup service read and nothing sends."""
    read, printed = readers(root, service), emitters(root)
    if len(read) < 5 or len(printed) < 10:
        return [f"found {len(read)} read types and {len(printed)} printed ones: the scan did not run"]
    unprinted = [f"{name} is read at {where} and printed by nothing" for name, where in sorted(read.items()) if name not in printed]
    if not service:
        return unprinted
    sent, stored = panel_sources(root), api_sources(root)
    if len(sent) < 5 or len(stored) < 5:
        return [f"found {len(sent)} panel sources and {len(stored)} the API stores: the scan did not run"]
    return unprinted + [f"source {name} (panel/main/{where}) is sent in a screen report and the API refuses it" for name, where in sorted(sent.items()) if name not in stored]


def selftest():
    import tempfile
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        for relative, text in {
            "tools/tidtally.py": 'if body.get("t") != "tid":\n    pass\n',
            "tools/fpflow.js": "if (line.t === 'hello') go(); loop.lines.push({t: 'sent'});\n" + "".join(f"if (l.t === 'r{index}') x();\n" for index in range(5)),
            "tools/mksite.py": "if (message.t === 'hello') onHello(message);\n",
            "lumilang-tools/packages/board-fingerprint/rank.js": 'if (l.t === "touch_bus") inv.touch_bus = l;\nif (typeof o.t === "string") ok();\n',
            "lumilang-fleet-api/src/boards/routes.ts": "select body from setups.trace where body->>'t' = 'i2cscan'\n",
            "panel/main/trial.c": 'panel_settings_propose(config, s_say ? "mqtt" : "serial", false);\ntrial_start("restore", false);\npanel_orient_confirm("settings");\n'
                                  'panel_settings_try(config, "touch", a, b);\nif (panel_settings_propose(config, "derived", false) != 0) { puts("not a source"); }\n',
            "lumilang-fleet-api/src/setups/screens.ts": 'const Source = z.enum(["serial", "mqtt", "restore", "settings", "touch", "ha"]);\n',
            "probe/main/console.c": "".join(f'probe_emitf("{{\\"t\\":\\"{name}\\"}}");\n' for name in ["hello", "i2cscan", *(f"r{index}" for index in range(5)), *(f"e{index}" for index in range(5))]),
        }.items():
            (root / relative).parent.mkdir(parents=True, exist_ok=True)
            (root / relative).write_text(text)
        found = problems(root)
        assert found == ["tid is read at tools/tidtally.py:1 and printed by nothing",
                         "touch_bus is read at lumilang-tools/packages/board-fingerprint/rank.js:1 and printed by nothing",
                         "source derived (panel/main/trial.c) is sent in a screen report and the API refuses it"], found
        assert problems(root, service=False) == found[:2], problems(root, service=False)
        screens = root / "lumilang-fleet-api/src/setups/screens.ts"
        screens.write_text(screens.read_text().replace('"touch",', '"touch", "derived",'))
        (root / "probe/main/console.c").write_text((root / "probe/main/console.c").read_text()
                                                   + "".join(f'probe_emitf("{{\\"t\\":\\"{name}\\"}}");\n' for name in ("touch_bus", "tid")))
        assert problems(root) == [], problems(root)
        (root / "probe/main/console.c").write_text("")
        assert problems(root)[0].endswith("the scan did not run"), problems(root)
    print("linecheck selftest: a reader without an emitter, a source the API refuses and an empty scan each fail")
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
            print(f"{name:16} read at {where}; {printed.get(name, 'NOT PRINTED')}")
        return 0
    if command != "check":
        print(__doc__, file=sys.stderr)
        return 2
    service = "--without-service" not in argv
    found = problems(ROOT, service)
    for problem in found:
        print(f"linecheck: {problem}")
    print(f"linecheck: {len(readers(ROOT, service))} read types, every one printed; "
          + ("every panel source stored" if service else "what the setup service reads and stores is left to tools/private_checks.sh") if not found else
          "linecheck: add the emitter or remove the reader, or let the API store the source (SRV-86)")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
