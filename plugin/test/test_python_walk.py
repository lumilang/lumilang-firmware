#!/usr/bin/env python3
"""test_python_walk - nothing a script can reach may abort the panel, whatever it is handed.

    python3 plugin/test/test_python_walk.py                    every mode, one seed
    python3 plugin/test/test_python_walk.py --mode doc --rounds 20 --seed 7

A script lists what it reaches: every module, then every name `dir()` gives, so a function added later is walked without a word
here. Then each function is called with every value of VALUES, pairs of them, wrong counts and keywords, and objects are used in
random order, closed and cancelled ones too, what a call gave back being used in the next. It runs as a document's script, as an
app at its top level, in a task and in a timer's handler. ASan and UBSan are on. An abort, a sanitizer report, a failed check of
MicroPython (it stops a run once, the second restarts the panel) or a call a stop does not end is a failure; a Python error is not.
@req PLG-197
"""
import argparse
import concurrent.futures
import http.server
import os
import random
import re
import signal
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_cap_python as base  # noqa: E402
import test_cap_python_dev as dev  # noqa: E402

MODES = ("doc", "app", "task", "timer")
CORE = ["None", "True", "0", "1", "-1", "1073741823", "-1073741824", "1.5", "float('nan')", "''", "'a'", "b'ab'", "bytearray(b'abc')", "[]",
        "[1, 'a', None]", "()", "(1, 2)", "{}", "{'a': 1}", "lambda *a, **k: None", "len", "lumilang", "K()", "gen()"]
VALUES = CORE + ["2 ** 40", "-(2 ** 62)", "1e30", "float('inf')", "'a' * 300", "'%s%d'", "'{}{!r}'", "'.a[]'", "'/a/b'", "'\\0'", "b''", "ring()", "(1, 2, 3)", "set([1])",
                 "range(3)", "iter([1, 2])", "iter({1: 2}.items())", "lambda: 1 // 0", "str", "int", "type", "K", "Exception", "ValueError('x')", "object()", "slice(1)",
                 "K().m", "[].append", "U", "U + '/pulls.json'", "'GET'", "enumerate([1])", "map(len, [1])"]
MAKERS = ["co()", "asyncio.sleep(0)", "asyncio.Event()", "asyncio.Lock()", "asyncio.Event().wait()", "asyncio.create_task(co())", "asyncio.Task(co(), {})", "asyncio.TaskQueue()",
          "asyncio.gather(co())", "asyncio.wait_for(co(), 0)", "asyncio._task_queue", "asyncio._io_queue", "asyncio.cur_task", "asyncio.CancelledError()",
          "lumilang.http.request('GET', U + '/pulls.json')", "lumilang.http.fetch('GET', U + '/pulls.json')", "lumilang.json.stream('.items[]')", "lumilang.json.stream('.items[] | {id, title}')",
          "lumilang.json.stream(['/items/^/id'])", "lumilang.xml.stream(['/a/b'])"]
KEYWORDS = ["headers", "body", "timeout_ms", "auth", "data", "json", "key", "default", "reverse", "sep", "end", "return_exceptions", "max", "limit"]
PRELUDE = '''import lumilang
U = "http://127.0.0.1:%(port)d"
class K:
    def m(self, *a): return self
def gen():
    yield 1
    yield 2
def ring():
    l = []
    l.append(l)
    return l
G = globals()
MODULES = %(modules)r
found = []
for name in MODULES:
    try:
        module = __import__(name)
    except (ImportError, ValueError):
        continue
    found.append((name, module))
    G[name] = module
%(coroutine)s
VALUES = [%(values)s]
CORE = %(core)d
MAKERS = [%(makers)s]
KEYWORDS = %(keywords)r
seed = %(seed)d
def rand(n):
    global seed
    seed = (seed * 1103 + 12345) %% 1048573
    return seed // 7 %% n
def made(at):
    try:
        return (VALUES + MAKERS)[at]()
    except BaseException:
        return None
def walked(say=lumilang.set): say(walked=1)
number = 0
def call(what, function, arguments, named, note):
    global number
    number += 1
    if number < %(start)d: return None
    print("CALL", number, what, note)
    try:
        return function(*arguments, **named)
    except BaseException as error:
        return error
'''
LIST = '''
def walk(path, thing, depth):
    for name in dir(thing):
        if name == "__class__": continue
        try:
            inner = getattr(thing, name)
        except BaseException:
            continue
        print("ITEM", path + "." + name, callable(inner) and 1 or 0)
        if depth and type(inner) in (type(lumilang), type): walk(path + "." + name, inner, depth - 1)
for name, module in found: walk(name, module, 2)
print("LISTED")
walked()
'''
ONE = '''
def work():
    count = len(VALUES)
    call(NAME, F, (), {}, "")
    for a in range(count): call(NAME, F, (made(a),), {}, a)
    for a in range(CORE):
        for b in range(CORE): call(NAME, F, (made(a), made(b)), {}, (a, b))
    for turn in range(260):
        chosen = [rand(count + len(MAKERS)) for each in range(1 + rand(6))]
        named = {}
        if turn %% 3 == 0: named = {KEYWORDS[rand(len(KEYWORDS))]: made(rand(count))}
        call(NAME, F, [made(at) for at in chosen], named, (chosen, list(named)))
    print("WALKED")
    walked()
'''
USES = '''
def nexts(o):
    o = iter(o)
    return [next(o), next(o), next(o)]
def enter(o):
    with o as inner: return inner
def put(o, a): o[a] = a
def cut(o): del o[0]
def drop(o, a): del o[a]
def throw(o, a): return o.throw(a)
OPS = [("str", lambda o, a: str(o)), ("repr", lambda o, a: repr(o)), ("len", lambda o, a: len(o)), ("iter", lambda o, a: nexts(o)), ("hash", lambda o, a: hash(o)),
       ("eq", lambda o, a: o == a), ("lt", lambda o, a: o < a), ("add", lambda o, a: o + a), ("mul", lambda o, a: o * a), ("mod", lambda o, a: o %% a), ("item", lambda o, a: o[a]),
       ("slice", lambda o, a: o[a:]), ("put", put), ("cut", lambda o, a: cut(o)), ("drop", drop), ("in", lambda o, a: a in o), ("call", lambda o, a: o(a)), ("with", lambda o, a: enter(o)),
       ("next", lambda o, a: next(o)), ("neg", lambda o, a: -o), ("bool", lambda o, a: not o), ("list", lambda o, a: list(o)), ("star", lambda o, a: K().m(*o)), ("isinstance", lambda o, a: isinstance(a, o)),
       ("iadd", lambda o, a: [o].extend(a)), ("raise", throw), ("dict", lambda o, a: dict(o)), ("sorted", lambda o, a: sorted(o))]
def pick(pool): return pool[rand(len(pool))]
names = {}
def names_of(o):
    kind = o in SKIP and 0 or str(type(o))
    if type(o) is type or type(o) is type(lumilang): return dir(o)
    if kind not in names: names[kind] = dir(o)
    return names[kind]
SKIP = ()
def work():
    pool = [module for name, module in found] + [made(at) for at in range(len(VALUES) + len(MAKERS))]
    first = len(pool)
    for turn in range(%(turns)d):
        o = pick(pool)
        if rand(3) == 0: o = made(len(VALUES) + rand(len(MAKERS)))
        way = rand(10)
        kind = type(o).__name__
        if way < 2:
            name, use = pick(OPS)
            given = call(kind + " " + name, use, (o, pick(pool)), {}, "")
        else:
            held = names_of(o)
            if not held: continue
            name = pick(held)
            if way == 2 and o not in (lumilang,):
                given = call(kind + " set " + name, setattr, (o, name, pick(pool)), {}, "")
            else:
                try:
                    inner = getattr(o, name)
                except BaseException:
                    continue
                if not callable(inner):
                    given = inner
                else:
                    given = call(kind + "." + name, inner, [pick(pool) for each in range(rand(4))], {}, "")
        if given is not None:
            if len(pool) < first + 40: pool.append(given)
            else: pool[first + rand(40)] = given
    print("WALKED")
    walked()
'''
RUN = {"doc": "work()\n", "app": "work()\n",
       "task": "async def main():\n    work()\nasyncio.create_task(main())\n",
       "timer": "once = []\ndef tick():\n    if not once:\n        once.append(1)\n        work()\nlumilang.every(20, tick)\n"}


class Quiet(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address):
        pass


class Walk:
    show = False

    def __init__(self, binary, port, work, modules, tasks):
        self.binary, self.port, self.work, self.modules, self.tasks = binary, port, work, modules, tasks

    def script(self, mode, body, seed=1, start=0, turns=0):
        coroutines = self.tasks and mode != "doc"
        lambdas = lambda values: ", ".join(f"lambda: {value}" for value in values)   # noqa: E731
        coroutine = "async def co(*a):\n    await asyncio.sleep(0)" if coroutines else "co = gen"
        fields = {"port": self.port, "modules": self.modules, "values": lambdas(VALUES), "makers": lambdas(MAKERS), "core": len(CORE), "keywords": KEYWORDS,
                  "seed": seed, "start": start, "turns": turns, "coroutine": coroutine}
        return (PRELUDE + body) % fields

    def run(self, name, mode, script):
        path = self.work / f"{name}.py"
        path.write_text(script)
        try:
            run = subprocess.run([str(self.binary), str(self.port), "walk", "doc" if mode == "doc" else "app", str(path)], capture_output=True, text=True, errors="replace",
                                 timeout=120, env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=0:allocator_may_return_null=1"))
            return run.returncode, run.stdout + "\n" + run.stderr
        except subprocess.TimeoutExpired as late:
            return -signal.SIGALRM, ((late.stdout or b"") + (late.stderr or b"")).decode(errors="replace") + "\nno end within 120 s"

    def items(self, mode):
        code, said = self.run(f"list_{mode}", mode, self.script(mode, LIST))
        if "LISTED" not in said:
            raise SystemExit(f"test_python_walk: {mode} lists nothing: exit {code}\n{said[-1500:]}")
        return sorted(set(re.findall(r"ITEM (\S+) 1", said)))

    def walked(self, label, mode, body, seed, turns=0):
        """What one script ran into: [(the call, what happened)]. Goes on behind a call that ended the run; a
        random order (`turns`) cannot, and goes on with another seed."""
        faults, start, name = [], 0, re.sub(r"\W", "_", f"{mode}_{label}_{seed}")
        for _ in range(60):
            code, said = self.run(name, mode, self.script(mode, body + RUN[mode], seed, start, turns))
            calls = re.findall(r"CALL (\d+) (.*)", said)
            last = calls[-1] if calls else ("0", "nothing was called")
            fault = trouble(code, said)
            if self.show:
                over = re.search(r"WALKOVER .*", said)
                print(f"{mode} {label} {seed}: calls {calls[0][0] if calls else 0}..{last[0]}, {'walked' if 'WALKED' in said else 'cut'}, {over[0] if over else code}")
            if fault:
                faults.append((f"{mode} {label} seed {seed}: {last[1]}", fault))
            if "WALKED" in said and not fault or not calls:
                break
            if turns and (seed := seed + 1000) > 12000:
                break
            start = 0 if turns else int(last[0]) + 1
        return faults


def trouble(code, said):
    report = re.search(r"(\S+: runtime error: .*|ERROR: AddressSanitizer: .*)", said)
    check = re.search(r"MicroPython check \S*.*|.*Assertion .*failed.*", said)
    if report or code < 0 or code not in (0, 1):
        place = re.search(r"#[0-4] \S+ in (?!__asan|__interceptor|__ubsan)(\S+ \S+)", said)
        return f"ABORT exit {code}: {(report or check or [said.strip()[-200:]])[0]} {place[1] if place else ''}"
    if "WALKSTUCK" in said:
        return "STUCK: a stop did not end it"
    return f"CHECK: {check[0]}" if check else ""


def build(out):
    plain = base.sanitize
    base.sanitize = dev.sanitize = lambda: [*plain(), "-fno-sanitize=nonnull-attribute", *base.ADDRESS_SANITIZER]   # memcpy(NULL, NULL, 0) in py/
    try:
        return dev.build(out)
    finally:
        base.sanitize = dev.sanitize = plain


def modules_of(package):
    """Every module the interpreter has, and the names LumiLang's own import answers."""
    text = "".join(path.read_text(errors="replace") for path in [*package.rglob("*.c"), *package.rglob("*.h"), *(ROOT / "plugin/caps").rglob("*.c")])
    held = set(re.findall(r"MP_REGISTER_(?:EXTENSIBLE_)?MODULE\(MP_QSTR_(\w+)", text))
    return sorted((held | {"asyncio", "_asyncio", "_panel", "time", "calendar", "json", "sys", "gc", "io", "micropython", "uasyncio"}) - {"lumilang", "__main__"}) + ["lumilang"]


def command_line():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mode", choices=MODES, action="append")
    parser.add_argument("--rounds", type=int, default=4)
    parser.add_argument("--turns", type=int, default=600)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--only", default="")
    parser.add_argument("--show", action="store_true", help="what each walk called and why it ended")
    return parser.parse_args()


def jobs_of(walk, arguments, tasks):
    """One walk for each function and type in reach, then the longer ones that mix them, in a fixed random order."""
    jobs = []
    for mode in arguments.mode or [mode for mode in MODES if tasks or mode != "task"]:
        items = [item for item in walk.items(mode) if arguments.only in item]
        print(f"  {mode}: {len(items)} functions and types in reach", flush=True)
        jobs += [(item, mode, f"\nNAME, F = {item!r}, {item}\n" + ONE, arguments.seed) for item in items]
        jobs += [("uses", mode, USES, arguments.seed + turn, arguments.turns) for turn in range(arguments.rounds)]
    random.Random(1).shuffle(jobs)
    return jobs


def told_by_kind(faults):
    """The faults by what was said, addresses aside, each kind printed with its first place."""
    kinds = {}
    for where, what in faults:
        kinds.setdefault(re.sub(r"0x[0-9a-f]+|exit -?\d+", "", what), []).append(where)
    for what, places in sorted(kinds.items()):
        print(f"  {len(places)} x {what}\n        first: {places[0]}")
    return kinds


def main():
    arguments = command_line()
    dev.start_ssdp_responders()
    server = Quiet(("127.0.0.1", 0), dev.Server)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    faults, count = [], 0
    with tempfile.TemporaryDirectory() as temporary:
        work = Path(temporary)
        binary, package = build(work), dev.dev_package()
        if not binary or not package:
            return 1
        tasks = (base.CAP / "python_dev_async.c").exists()
        walk = Walk(binary, server.server_address[1], work, modules_of(package), tasks)
        walk.show = arguments.show
        jobs = jobs_of(walk, arguments, tasks)
        with concurrent.futures.ThreadPoolExecutor(os.cpu_count() or 4) as pool:
            for found in pool.map(lambda job: walk.walked(*job), jobs):
                count += 1
                for where, what in found:
                    faults.append((where, what))
                    print(f"  FAIL  {where}\n        {what}", flush=True)
    kinds = told_by_kind(faults)
    print(f"test_python_walk: {count} walks, {len(faults)} faults of {len(kinds)} kinds")
    return 1 if faults or not count else 0


if __name__ == "__main__":
    sys.exit(main())
