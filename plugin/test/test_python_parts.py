#!/usr/bin/env python3
"""http.Error and `async with`, lumilang.storage, casefold() and datetime, in scripts that run as installed apps (test_python_parts.c).
What Python has too is judged by Python: python_parts_program.py gives the same values here and there, from one seed after the other.

    python3 plugin/test/test_python_parts.py [--seeds N] [case ...]
@req PLG-205 @req PLG-206 @req PLG-207 @req PLG-208"""
import asyncio
import http.server
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import types
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import test_cap_python_dev as dev  # noqa: E402
from test_cap_python import SESSION_WRAPS, STOP_LINK, compile_and_link, sanitize, stop_flags, third_party  # noqa: E402

PROGRAM = (HERE / "python_parts_program.py").read_text()
failures: list = []
passed = 0


def check(what, held, seen=""):
    global passed
    passed += bool(held)
    if not held:
        failures.append(what)
        print(f"  FAIL  {what}\n        {str(seen)[:1800]}")


def build(out: Path) -> Path | None:
    package = dev.dev_package("CAP_PYTHON_SESSION")
    if not package:
        return None
    ours = [file for file in dev.session_sources() if "ble" not in file.name and "i2c" not in file.name and file.name != "fake_cap_keep.c"] \
        + [dev.CAPS / "cap_keep" / "cap_keep.c", dev.HOST / "platform" / "fake_nvs.c", *dev.harness.NUMBER_HOST, HERE / "test_python_parts.c"]
    includes = [dev.CAP / "port", package, dev.CAP / "include", dev.CAP, *(dev.CAPS / cap / "include" for cap in
                ("cap_i2c", "cap_https", "cap_tcp", "cap_network", "cap_ssdp", "cap_secret", "cap_keep", "cap_time")), dev.HOST / "fakes", dev.HOST / "shim",
                dev.HOST / "platform", dev.ROOT / "lumilang" / "engine", dev.ROOT / "lumilang" / "include", *dev.stream_includes()]
    flags = ["-std=gnu99", "-O1", "-g", "-pthread", "-DPANEL_PYTHON=1", "-DCAP_PYTHON_SESSION=1", '-DCAP_SSDP_ADDR="127.0.0.1"',
             *sanitize(), *stop_flags(package), *[f"-I{include}" for include in includes]]
    return compile_and_link(out, ours, third_party(package), flags, "test_python_parts", link=["-pthread", SESSION_WRAPS, *STOP_LINK],
                            libs=["-lcurl", "-lm"], threads=min(4, os.cpu_count() or 4))


class Server(http.server.BaseHTTPRequestHandler):
    """/status/<code> with its number as the body, /forever: a body without an end."""
    protocol_version = "HTTP/1.1"
    closed = 0

    def log_message(self, *_):
        pass

    def do_GET(self):
        kind, _, value = self.path[1:].partition("/")
        if kind == "status":
            self.send_response(int(value))
            self.send_header("X-Word", "kept")
            self.send_header("Content-Length", str(len(value)))
            self.end_headers()
            self.wfile.write(value.encode())
            return
        self.send_response(200)
        self.end_headers()
        self.close_connection = True
        try:
            while True:
                self.wfile.write(b"more " * 100)
                time.sleep(0.005)
        except OSError:
            Server.closed += 1


class Panel:
    def __init__(self, binary, port, scratch):
        self.binary, self.origin, self.scratch = binary, f"http://127.0.0.1:{port}", Path(scratch)

    def play(self, *words, ms=20000):
        """Scripts and what happens to the store between them: what each script set, in order."""
        given = []
        for at, word in enumerate(words):
            if isinstance(word, tuple):
                path = self.scratch / f"app{at}.py"
                path.write_text(word[1])
                word = f"{word[0]}={path}"
            given.append(word)
        made = subprocess.run([str(self.binary), str(ms), *given], capture_output=True, text=True, timeout=ms / 1000 * len(words) + 60)
        runs, now = [], {}
        for line in made.stdout.splitlines():
            kind, _, rest = line.partition(" ")
            if kind == "SET":
                name, _, value = rest.partition(" ")
                now[name] = json.loads(value)
            elif kind == "END":
                runs.append(dict(now, end=rest))
                now = {}
        check("the panel gets back what it lent", made.returncode == 0, f"{made.returncode} {made.stdout[-600:]} {made.stderr[-1500:]}")
        return runs

    def script(self, body):
        lines = "\n".join("    " + line for line in body.strip("\n").splitlines())
        return f"import asyncio, lumilang\nfrom lumilang import http, storage\nU = '{self.origin}'\nsay = lumilang.set\nasync def main():\n{lines}\n    say(done=1)\nasyncio.create_task(main())\n"

    def run(self, body, **more):
        return self.play(("scarf-hare", self.script(body)), **more)[0]


def in_cpython(script) -> dict:
    """What the program sets in this Python."""
    got: dict = {}
    fake = types.ModuleType("lumilang")
    fake.set = got.update
    sys.modules["lumilang"] = fake

    async def whole():
        scope = {"__name__": "program"}
        exec(compile(script, "program", "exec"), scope)   # noqa: S102 - this repository's own file
        await asyncio.gather(*[task for task in asyncio.all_tasks() if task is not asyncio.current_task()])

    asyncio.run(whole())
    return got


def case_python(panel, seeds):
    """Both Pythons, one program."""
    compared = 0
    for first in range(1, seeds + 1, 8):
        chosen = range(first, min(first + 8, seeds + 1))
        scripts = [PROGRAM.replace("SEED = 7919", f"SEED = {7919 * seed}", 1) for seed in chosen]
        runs = panel.play(*[("scarf-hare", script) for script in scripts], ms=60000)
        for seed, script, theirs in zip(chosen, scripts, runs, strict=True):
            ours = in_cpython(script)
            check(f"seed {seed} ran to its end", theirs.pop("end") == "done", theirs)
            wrong = [(name, ours[name], theirs.get(name)) for name in ours if ours[name] != theirs.get(name)]
            check(f"seed {seed}: as Python", not wrong, wrong[:3])
            compared += len(ours)
    print(f"        {seeds} seeds, {compared} groups of values compared with Python {sys.version.split()[0]}")


def case_http(panel, _seeds):
    said = panel.run("""
for code in (200, 399, 400, 404, 503):
    r = await http.fetch('GET', U + '/status/%d' % code)
    try:
        r.raise_for_status()
        say(**{'s%d' % code: 'none'})
    except http.Error as e:
        say(**{'s%d' % code: '%s|%d|%s|%s|%s' % (e, e.status, isinstance(e, OSError), repr(e), await r.text())})
try:
    (await http.fetch('GET', U + '/status/500')).raise_for_status()
except OSError as e:
    say(os=str(e))
try:
    await http.fetch('GET', 'http://127.0.0.1:1/')
except http.Error:
    say(refused='http.Error')
except OSError as e:
    say(refused='OSError')
e = http.Error(418)
try:
    e.status = 3
except AttributeError:
    say(fixed=str(e.status))
say(bare=str(http.Error()), other=str(http.Error('tea').status))
try:
    raise http.Error(404)
except (ValueError, http.Error) as e:
    say(own=e.args[0])
""")
    check("a status of 400 and more raises http.Error with it, and the body can still be read", said == {"s200": "none", "s399": "none", **{f"s{code}":
          f"HTTP {code}|{code}|True|Error({code},)|{code}" for code in (400, 404, 503)}, "os": "HTTP 500", "refused": "OSError", "fixed": "418", "bare": "HTTP None",
          "other": "tea", "own": 404, "done": 1, "end": "done"}, said)
    said = panel.run("raise http.Error(404)")
    check("one nobody caught ends the app with its line and status", said == {"end": "task main, line 6: http.Error: HTTP 404"}, said)


def case_with(panel, _seeds):
    Server.closed = 0
    said = panel.run("""
async with http.fetch('GET', U + '/status/200') as r:
    say(body=await r.text(), status=r.status)
say(after=r.status, word=r.header('X-Word'))
n = 0
for at in range(12):   # more than the panel holds at once: each is closed as its block is left
    async with http.fetch('GET', U + '/forever') as r:
        async for piece in r:
            n += 1
            break
say(pieces=n)
async def caught(how):
    try:
        await how()
    except Exception as e:
        return type(e).__name__ + ' ' + str(e)
async def leaves():
    async with http.fetch('GET', U + '/forever') as r:
        raise ValueError('mine')
async def returns():
    async with http.fetch('GET', U + '/forever') as r:
        return 'value'
async def status():
    async with http.fetch('GET', U + '/status/404') as r:
        r.raise_for_status()
async def waits():
    async with http.fetch('GET', U + '/forever') as r:
        await asyncio.sleep(9)
async def unreachable():
    async with http.fetch('GET', 'http://127.0.0.1:1/') as r:
        say(wrong=1)
async def answer():
    r = await http.fetch('GET', U + '/forever')
    async with r as same:
        say(same=same is r)
    await r.text()
async def text():
    r = await http.fetch('GET', U + '/status/200')
    async with r.text() as t:
        say(wrong=2)
async def twice():
    f = http.fetch('GET', U + '/status/200')
    async with f as r:
        pass
    async with f as r:
        say(wrong=3)
async def late():
    await asyncio.wait_for(waits(), 0.3)
say(leaves=await caught(leaves), returns=await returns(), status404=await caught(status), late=await caught(late), unreachable=(await caught(unreachable))[:7],
    answer=await caught(answer), text=await caught(text), twice=(await caught(twice))[:9])
task = asyncio.create_task(waits())
await asyncio.sleep(0.3)
task.cancel()
await asyncio.sleep(0.5)
async with http.fetch('GET', U + '/status/201') as r:
    say(last=r.status)
""")
    check("async with gives the answer and closes it however its block is left", said == {"body": "200", "status": 200, "after": 200, "word": "kept", "pieces": 12,
          "leaves": "ValueError mine", "returns": "value", "status404": "Error HTTP 404", "late": "TimeoutError ", "unreachable": "OSError", "same": True,
          "answer": "RuntimeError http: this answer's body was read already, or closed", "text": "TypeError http: 'async with' takes a fetch() or its answer",
          "twice": "TypeError", "last": 201, "done": 1, "end": "done"}, said)
    for _ in range(100):
        if Server.closed >= 17:
            break
        time.sleep(0.02)
    check("and the server saw each endless one hung up on", Server.closed == 17, Server.closed)


PLAN = {"days": {"Rest": ["2027-01-04", "2027-02-01"], "Öl \"x\"": []}, "end": None, "n": [1, 2.5, -3, True, False, "ß😀"]}


def case_storage(panel, _seeds):
    write = panel.script(f"storage['plan'] = {PLAN!r}\nstorage['n'] = 5\nstorage['gone'] = 'x'\ndel storage['gone']\nsay(plan=storage['plan'] == {PLAN!r}, n=storage.get('n'))")
    read = panel.script("""
try:
    storage['none']
except KeyError as e:
    say(missing=str(e))
say(plan=storage.get('plan') == %r, n=storage['n'] if storage.get('n') else 0, none=storage.get('none') is None, other=storage.get('none', 7), gone=storage.get('gone', 0))
""" % PLAN)
    empty = {"missing": "none", "plan": False, "n": 0, "none": True, "other": 7, "gone": 0, "done": 1, "end": "done"}
    full = dict(empty, plan=True, n=5)
    runs = panel.play(("scarf-hare", write), ("scarf-hare", read), "RESTART=1", ("scarf-hare", read), ("other", read), "FORGET=scarf-hare", ("scarf-hare", read))
    check("what an app stores it finds again, after a restart too; no other app does, nor itself once removed",
          runs == [{"plan": True, "n": 5, "done": 1, "end": "done"}, full, full, empty, empty], runs)
    for what, damage in (("no JSON", "PUT=scarf-hare,plan,{\"days\": "), ("bytes", "PUT=scarf-hare,plan,\x01\xfe\xff"), ("two values", "PUT=scarf-hare,plan,1 2")):
        got = panel.play(damage, ("scarf-hare", panel.script("say(got=storage.get('plan', 'default'))\nstorage['plan'] = [1]\nsay(now=storage['plan'])")))[0]
        check(f"{what} in the store reads as nothing, and is written over", got == {"got": "default", "now": [1], "done": 1, "end": "done"}, got)
    got = panel.play("DAMAGE=1", ("scarf-hare", panel.script("storage['plan'] = {'a': ['2027-01-04'] * 50}\nsay(ok=storage.get('plan') is not 3)")))[0]
    check("a bit that flips on its way ends nothing", got.get("ok") is True and got["end"] == "done", got)
    for cut in range(4):
        runs = panel.play(("scarf-hare", panel.script("storage['plan'] = 'old'")), f"CUT={cut}", ("scarf-hare", panel.script("try:\n    storage['plan'] = 'new'\nexcept OSError as e:\n    say(said=str(e))")),
                          "RESTART=1", ("scarf-hare", panel.script("say(plan=storage.get('plan'))")))
        check(f"a power cut after {cut} writes leaves the old value or the new one", runs[2].get("plan") in ("old", "new"), runs)
    refusals = """
def says(f):
    try:
        f()
        return 'none'
    except Exception as e:
        return type(e).__name__ + ' ' + str(e)
def put(name, value):
    storage[name] = value
"""
    got = panel.run(refusals + """
def nested():
    one = []
    for _ in range(60):
        one = [one]
    return one
put('plan', 'old')
say(name=says(lambda: put('x' * 16, 1)), empty=says(lambda: put('', 1)), nul=says(lambda: put('a' + chr(0) + 'b', 1)), number=says(lambda: put(5, 1))[:9], get=says(lambda: storage.get(5))[:9])
say(big=says(lambda: put('plan', 'x' * 4000)), quota=says(lambda: put('b', 'x' * 3993)), keys=says(lambda: put('plan', {1: 2}))[:9], object=says(lambda: put('plan', say))[:9], nan=says(lambda: put('plan', float('nan')))[:10])
say(long=says(lambda: put('plan', [1, {'a': 10 ** 18}])), longest=says(lambda: put('plan', -(10 ** 18))), wide=says(lambda: put('b', 10 ** 18 - 1)))
say(deep=says(lambda: put('plan', nested()))[:10], plan=storage['plan'], fits=says(lambda: put('b', 'x' * 3900)))
""")
    check("what cannot be stored is refused by name, and the value before it stays", got == {"name": "ValueError storage: a name is 1 to 15 bytes", "empty": "ValueError storage: a name is 1 to 15 bytes",
          "nul": "ValueError storage: a name is 1 to 15 bytes", "number": "TypeError", "get": "TypeError", "big": "ValueError json: over 4000 bytes",
          "quota": "OSError storage: full, 4000 bytes and 32 names an app", "keys": "TypeError", "object": "TypeError", "nan": "ValueError", "deep": "ValueError", "plan": "old", "fits": "none",
          "long": "ValueError storage: a whole number over 18 digits", "longest": "ValueError storage: a whole number over 18 digits", "wide": "none",
          "done": 1, "end": "done"}, got)
    got = panel.play(("scarf-hare", panel.script("storage['plan'] = 'old'")), "LEFT=40", ("scarf-hare", panel.script(refusals + "say(full=says(lambda: put('plan', 'new')), plan=storage['plan'])")))[1]
    check("a panel whose flash is full refuses, and the old value stays", got == {"full": "OSError storage: the panel is full", "plan": "old", "done": 1, "end": "done"}, got)
    pieces = panel.script("""
keep = []
try:
    while True:
        keep.append(bytes(2000))
except MemoryError:
    pass
for at in range(0, len(keep), 2):
    keep[at] = None
try:
    bytes(4001)
    say(row=1)
except MemoryError:
    say(row=0)
storage['n'] = 6
say(n=storage['n'], held=len(keep) > 20)
""")
    got = panel.play(("scarf-hare", pieces))[0]
    check("a small value is stored by an app whose heap has no 4,001 bytes in a row", got == {"row": 0, "n": 6, "held": True, "done": 1, "end": "done"}, got)
    got = panel.play(("-", panel.script(refusals + "say(put=says(lambda: put('plan', 1)), get=says(lambda: storage.get('plan')))")))[0]
    check("a script that is no installed app has no store", got == {"put": "OSError storage: for installed apps", "get": "OSError storage: for installed apps", "done": 1, "end": "done"}, got)
    got = panel.run("""
good = bad = 0
for at in range(400):
    try:
        storage['n'] = 'x' * 1000 + str(at)
        good += 1
    except OSError as e:
        bad += 1
        last = str(e)
    await asyncio.sleep(0)
for at in range(400):
    storage['n'] = storage['n']
say(good=good, bad=bad, last=last, kept=storage['n'][1000:])
""", ms=60000)
    check("a loop writes what the flash stands for and is told the rest", 6 <= got.get("good", 0) <= 8 and got["good"] + got["bad"] == 400
          and got["last"] == "storage: written too often" and int(got["kept"]) < 20, got)


def case_memory(panel, _seeds):
    """Each part with the heap nearly full, at many fillings: it works or raises MemoryError, and works again once there is room."""
    got = panel.run("""
import datetime
ok = short = 0
wrong = ''
storage['plan'] = ['2027-01-04'] * 30
def days():
    return str(datetime.date.fromisoformat('2027-01-04') + datetime.timedelta(7)) == '2027-01-11'
def fold():
    return ('MÜLL' * 20).casefold() == 'müll' * 20
def read():
    return len(storage['plan']) == 30
def write():
    storage['plan'] = ['2027-01-04'] * 30
    return True
def error():
    try:
        raise http.Error(404)
    except http.Error as e:
        return e.status == 404
def fill(rest):
    hog = None
    size = 4096
    while size >= 16:
        try:
            hog = (hog, b'x' * size)
        except MemoryError:
            size //= 2
    for _ in range(rest):
        hog = hog and hog[0]
    return hog
def attempt(f, rest):
    hog = fill(rest)
    try:
        return 1 if f() else 2
    except MemoryError:
        return 0
for f in (days, fold, read, write, error):
    for rest in range(0, 24):
        got = attempt(f, rest)
        ok += got == 1
        short += got == 0
        if got == 2 or not f():
            wrong += '%s %d;' % (f.__name__ if hasattr(f, '__name__') else '?', rest)
        await asyncio.sleep(0)
say(ok=ok, short=short, wrong=wrong)
""", ms=90000)
    check("with the heap full a part raises MemoryError, never a wrong value, and then goes on", got.get("end") == "done" and got["wrong"] == "" and got["short"] > 10 and got["ok"] > 10, got)
    print(f"        {got.get('ok')} went through, {got.get('short')} raised MemoryError")


CASES = {name[5:]: case for name, case in globals().items() if name.startswith("case_")}


def main() -> int:
    wanted = [arg for arg in sys.argv[1:] if arg in CASES] or list(CASES)
    seeds = int(sys.argv[sys.argv.index("--seeds") + 1]) if "--seeds" in sys.argv else 8
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Server)
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
    with tempfile.TemporaryDirectory() as scratch:
        binary = build(Path(scratch))
        if not binary:
            return 1
        panel = Panel(binary, server.server_address[1], scratch)
        for name in wanted:
            print(f"== {name}", flush=True)
            CASES[name](panel, seeds)
    print(f"test_python_parts: {passed} checks held, {len(failures)} did not")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
