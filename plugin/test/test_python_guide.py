#!/usr/bin/env python3
"""test_python_guide - what docs/python says is so: every example runs as a panel runs it, and every table is made from the source.

    python3 plugin/test/test_python_guide.py [--write]     --write puts the tables into the pages

An example is a ```python block; a ```text block right after it is what it prints. In the fence's first line `taps="a 50 b c=1"` are events the
screen sends, milliseconds to wait and a value it writes, `frames="9"` runs an app without the network over so many frames, and `screen="n = 2 | on = 1"` is what the screen then has. `new` marks one the release of
1 January 2027 cannot run; `stored` one that runs as an installed app, twice with a restart between. https://api.example.org is a server in this file.
@req PLG-171
"""
import concurrent.futures
import http.server
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_cap_python_dev as session  # noqa: E402
import test_python_parts as installed  # noqa: E402

GUIDE = session.ROOT / "docs" / "python"
EXAMPLE = re.compile(r"^```python([^\n]*)\n(.*?)^```\n(?:```text\n(.*?)^```\n)?", re.M | re.S)
ANSWERS = {
    "/pulls.json": json.dumps({"items": [{"title": "Brighter icons", "user": {"login": "mia"}}, {"title": "Fix the clock", "user": {"login": "jo"}}]}),
    "/log.txt": "".join("ERROR no answer\n" if n % 100 == 0 else "INFO all is well\n" for n in range(2000)),
    "/weather.json": '{"place": "Berlin", "temperature": 21.5}',
}
MODULES = ("asyncio", "calendar", "collections", "datetime", "errno", "json", "lumilang", "math", "os", "random", "re", "struct", "sys", "time")
NETWORK = ("asyncio", "calendar", "datetime", "time")   # dir() names their contents; they come with newer firmware and the network
INSIDE = ("bounded", "core", "event", "funcs", "lock", "task", "task_failed", "top_level")   # asyncio's files and the panel's own hooks
BUILT_IN = """abs all any bin bool bytearray bytes callable chr classmethod dict dir divmod enumerate filter float format frozenset getattr hasattr hash hex
input int isinstance issubclass iter len list map max min next object oct open ord pow print property range repr reversed round set setattr slice sorted
staticmethod str sum super tuple type zip""".split()
DIFFERENCES = (   # a line, what to write here, and how the page shows code of more than one line
    ("print(len({1, 1, 2}))", "a dict: `len({1: 1, 2: 1})`"), ('print("{:*>5}".format("ab"))', "the same"), ('print(f"{21.5:.1f}")', "the same"),
    ('print("a-b".replace("-", " ").title())', "`upper()` of the first letter"), ('print("7".zfill(3))', '`"%03d" % 7`'),
    ('print("ab".ljust(4, "."))', '`"%-4s" % "ab"`, with spaces'), ('print([1, 2, 3, 4][::2])', "the same"),
    ("print(list(map(abs, [-1, 2])))", "the same"), ("print(list(filter(None, [0, 1])))", "`[x for x in items if x]`"), ("print(round(21.456, 1))", "the same"),
    ('print("ü".encode())', "the same"), ("match 1:\n    case 1: print(1)", "`if` and `elif`", "`match` with `case`"), ("print((n := 2) + n)", "an assignment on its own line"),
    ("size: int = 2; print(size)", "the same"), ("import random; print(random.choice([1]))", "`lumilang.uptime()` as a start"),
    ("from datetime import date; print(date(2027, 1, 2))", "the same", "`date` and `timedelta` from `datetime` (network, newer firmware)"),
    ('from datetime import datetime; print(datetime(2027, 1, 2).year)', "`date`, and `time.localtime()` for the hour"), ('print("MÜLL".lower())', "`casefold()` (network, newer firmware)"), ("print(sorted([3, 1], reverse=True))", "the same"),
    ('import json; print(json.loads("[1, null]"))', "the same"),
)
LIMITS = (
    ("The script", "CAP_PYTHON_SOURCE_MAX"), ("Memory for an app", "CAP_PYTHON_HEAP_BYTES"), ("Memory for an app with the network", "PYTHON_APP_HEAP_BYTES"),
    ("The top level", "CAP_PYTHON_START_BUDGET_MS"), ("One function for a tap or a timer", "CAP_PYTHON_CALL_BUDGET_MS"),
    ("With the network: each of these, or one step of a task", "PYTHON_APP_CALL_CPU_MS"), ("The shortest period of a timer", "CAP_PYTHON_EVERY_MIN_MS"),
    ("Timers", "CAP_PYTHON_TIMERS_MAX"), ("Events the app listens for", "CAP_PYTHON_VERBS_MAX"),
    ("Different names an app sets", "LUMILANG_LOCAL_SCRIPT_KEYS"),
    ("One text on the screen", "CAP_PYTHON_LITERAL_MAX"), ("Events one function sends", "CAP_PYTHON_EMITS_MAX"), ("One `read()` of an answer", "PYTHON_DEV_READ_MAX"),
)


class Server(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.answer(ANSWERS.get(self.path, "").encode(), 200 if self.path in ANSWERS else 404)

    def do_POST(self):
        self.answer(self.rfile.read(int(self.headers["Content-Length"])), 200)

    def answer(self, body, status):
        self.send_response(status)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_):
        pass


def run(binary: Path, script: str, taps: str = "", frames: str = "") -> tuple:
    """(what it prints, {name: value} on the screen, whether it went well)"""
    with tempfile.NamedTemporaryFile("w", suffix=".py") as file:
        file.write(script)
        file.flush()
        done = subprocess.run([str(binary), "9", "script"], capture_output=True, text=True, errors="replace", timeout=60,
                              env=dict(os.environ, SCRIPT_FILE=file.name, DEV_DUMP="1", **{name: given for name, given in (("SCRIPT_TAPS", taps), ("SCRIPT_FRAMES", frames)) if given}))
    printed = done.stdout.partition("--- console of sf1 ---\n")[2].partition("\n---\n")[0].strip()
    shown = {name: value.strip('"') for name, value in re.findall(r"^screen: (\S+) = (.*)$", done.stdout, re.M)}
    return printed, shown, done.returncode == 0


def run_stored(binary: Path, script: str) -> tuple:
    """As run(), for an installed app: what the screen has after it ran, the panel restarted and it ran again."""
    with tempfile.TemporaryDirectory() as scratch:
        runs = installed.Panel(binary, 9, scratch).play(("app", script), "RESTART=", ("app", script), ms=1000)
    last = runs[-1] if runs else {"end": "never ran"}
    return "", {name: str(value) for name, value in last.items()}, len(runs) == 2 and last["end"] == "still running"


def wrong_with(binary: Path, store: Path, port: int, page: Path, example: re.Match) -> str:
    words, script, wanted = example.groups()
    given = dict(re.findall(r'(\w+)="([^"]*)"', words))
    script = script.replace("https://api.example.org", f"http://127.0.0.1:{port}")
    printed, shown, well = run_stored(store, script) if "stored" in words.split() else run(binary, script, given.get("taps", ""), given.get("frames", ""))
    place = f"{page.name}:{page.read_text()[:example.start()].count(chr(10)) + 1}"
    if not well or printed != (wanted or "").strip():
        return f"{place} prints\n{printed}\nnot\n{wanted}"
    missing = [want for want in given.get("screen", "").split(" | ") if want and shown.get(want.split(" = ")[0]) != want.split(" = ")[1]]
    return f"{place}: the screen has {shown}, not {missing}" if missing else ""


def version_table(_) -> str:
    config = (session.CAP / "port" / "mpconfigport.h").read_text()
    pin = re.search(r"v(\d+\.\d+(?:\.\d+)?)", (session.CAP / "micropython.json").read_text())[1]
    assert "MICROPY_PY_FSTRINGS                     (1)" in config
    return f"The panel runs MicroPython {pin}: Python 3 with f-strings, classes, generators and exceptions, and a small library."


def modules_table(binary: Path) -> str:
    rows = ["| Module | What is in it |", "|---|---|"]
    for name in MODULES:
        names = run(binary, f"import {name}\nprint(' '.join(n for n in dir({name}) if n[0] != '_' and n != '{name}'))")[0]
        if "ImportError" in names or not names:
            continue
        if name == "lumilang":
            names = "the screen, timers, the web, keys: the next pages"
        else:
            names = ", ".join(f"`{word}`" for word in sorted(names.split(), key=str.lower) if word not in INSIDE)
        if name == "errno":
            names = "the numbers of an `OSError`, such as `ETIMEDOUT`"
        rows.append(f"| `{name}`{' (network, newer firmware)' if name in NETWORK else ''} | {names} |")
    return "\n".join(rows)


def builtins_table(binary: Path) -> str:
    probe = "".join(f"try:\n    {name}\n    print('{name}')\nexcept NameError:\n    pass\n" for name in BUILT_IN)
    there = run(binary, probe)[0].split()
    return (", ".join(f"`{name}`" for name in there) + ".\n\nNot there: " + ", ".join(f"`{name}`" for name in BUILT_IN if name not in there) + ".")


def limits_table(_) -> str:
    source = "".join(path.read_text() for path in (session.CAP / "include" / "cap_python.h", session.CAP / "python_dev.h",
                                                         session.ROOT / "lumilang" / "engine" / "lumilang_local.inc"))
    rows = ["| | At most |", "|---|---|"]
    for label, name in LIMITS:
        value = eval(re.search(rf"#define {name}\s+\(?([\d u*]+)", source)[1].replace("u", ""))   # a number or a product in our own header
        unit = (f"{value:,} ms" if value < 1000 else f"{value // 1000} s") if name.endswith("_MS") else f"{value // 1024} KB" if "HEAP" in name else \
            f"{value:,} bytes" if re.search("SOURCE|LITERAL|READ", name) else str(value)
        rows.append(f"| {label} | {unit} |" if "EVERY" not in name else f"| {label} | not below {unit} |")
    return "\n".join(rows)


def differences_table(binary: Path) -> str:
    rows, same = ["| Code | Here | On a computer | Write here |", "|---|---|---|---|"], []
    for code, instead, *shown in DIFFERENCES:
        here = run(binary, code)[0].splitlines()
        there = subprocess.run([sys.executable, "-I", "-c", code], capture_output=True, text=True, check=True).stdout.strip()
        found = here[-1] if here else ""
        line = shown[0] if shown else f"`{code}`"
        assert "\n" not in line, code
        if found == there:
            same.append(f"- {line}")
        else:
            rows.append(f"| {line} | `{found.split(':')[0]}` | `{there}` | {instead} |")
        if (found == there) != (instead == "the same"):
            rows.append(f"WRONG: the test's list says otherwise of {line}")
    return "\n".join([*rows, "", "The same on both:", "", *same])


TABLES = {"version": version_table, "modules": modules_table, "builtins": builtins_table, "limits": limits_table, "differences": differences_table}


def page_faults(page: Path, binary: Path, write: bool) -> list:
    """What is wrong with a page's screens, links and tables; `write` puts the tables in."""
    text, faults = page.read_text(), []
    for screen in re.findall(r"^```json\n(.*?)^```", text, re.M | re.S):
        json.loads(screen)
    faults += [f"{page.name}: no page {link}" for link in re.findall(r"\]\((\w[\w-]*\.md)\)", text) if not (GUIDE / link).exists()]
    made = re.sub(r"(<!-- generated: (\w+) -->\n).*?(<!-- end -->)", lambda part: f"{part[1]}{TABLES[part[2]](binary)}\n{part[3]}", text, flags=re.S)
    faults += [f"{page.name}: {line}" for line in made.splitlines() if line.startswith("WRONG")]
    if made != text:
        faults.append(f"{page.name}: a table is not what the source gives; --write puts it in")
        if write:
            page.write_text(made)
    return faults


def main() -> int:
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Server)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    pages = sorted(GUIDE.glob("*.md"))
    with tempfile.TemporaryDirectory() as temp, concurrent.futures.ThreadPoolExecutor(4) as pool:
        (Path(temp) / "installed").mkdir()
        binary, store = session.build(Path(temp)), installed.build(Path(temp) / "installed")
        runs = [pool.submit(wrong_with, binary, store, server.server_port, page, example) for page in pages for example in EXAMPLE.finditer(page.read_text())]
        faults = [fault for fault in (one.result() for one in runs) if fault]
        faults += [fault for page in pages for fault in page_faults(page, binary, "--write" in sys.argv)]
    print("".join(f"  FAIL  {fault}\n" for fault in faults) + f"test_python_guide: {len(runs)} examples, {len(faults)} failed")
    return 1 if faults or not runs else 0


if __name__ == "__main__":
    sys.exit(main())
