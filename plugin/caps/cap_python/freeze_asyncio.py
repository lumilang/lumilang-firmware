#!/usr/bin/env python3
"""freeze_asyncio - MicroPython's asyncio, edited for a panel and frozen into one C file for cap_python's session.

    python3 plugin/caps/cap_python/freeze_asyncio.py <micropython tree>   print the module as it is frozen

genembed.py calls freeze() and scheduler() for a session's package. extmod/modasyncio.c (its task queue and tasks) has one edit;
core.py, funcs.py, event.py and lock.py become one module, since a relative import and a file import are off here. Not used:
task.py (modasyncio.c is its C form), stream.py (sockets), __init__.py (loads those files lazily) and uasyncio.py (the old name).
EDITS is every difference from upstream: a row whose old text is not in its file exactly as often as stated stops the build,
so a MicroPython update shows what moved. The files are MIT licensed, Copyright (c) 2019-2022 Damien P. George
(the tree's LICENSE goes into the generated C).

@req PLG-191
"""
import re
import subprocess
import sys
from pathlib import Path

FILES = ("core", "funcs", "event", "lock")
ORIGIN = "/* Frozen from MicroPython's extmod/asyncio/{core,funcs,event,lock}.py by freeze_asyncio.py. Its licence:\n"


class Moved(Exception):
    """An edit no longer matches upstream."""


# (file, old text, new text, times, why). `old` as (from, to): everything from the first text up to the second, which stays.
EDITS = [
    ("core", "from time import ticks_ms as ticks, ticks_diff, ticks_add\nimport sys, select\n",
     "from _panel import ticks, ticks_diff, ticks_add, io_queue as _io_queue, step, task_failed\n", 1,
     "an app has no ticks, no sys and no select; python_dev_async.c gives the loop its clock, its waits and its reporter"),
    ("core", "try:\n    from _asyncio import TaskQueue, Task\nexcept:\n    from .task import TaskQueue, Task\n",
     "from _asyncio import TaskQueue, Task\n", 1, "the C half is always there; a relative import is off"),
    ("core", ("# Use a SingletonGenerator to do it", "    sgen.state = ticks_add("), "def sleep_ms(t):\n    sgen = SingletonGenerator()\n", 1,
     "upstream hands out one shared pause and guards it by an assert, which -O2 drops: two pauses made together mixed up"),
    ("core", "def run_until_complete(main_task=None):\n", "def _loop(main_task=None):\n", 1, "the panel's: an app that called it ran a second loop in a handler"),
    ("core", "t.coro.send(None)\n", "step(t, None)\n", 1, "the bound on a step's time holds inside the step alone"),
    ("core", "t.coro.throw(exc)\n", "step(t, exc)\n", 1, "the same"),
    ("core", ("# Used when calling Loop.call_exception_handler\n", "\n\n####"), "", 1, "the reporter takes the task and its exception"),
    ("core", ("class IOQueue:\n", "\n\n####"), "", 1, "an app waits for requests, not sockets: python_dev_async.c's io_queue"),
    ("core", ("                # Create exception context and call the exception handler.\n", "            # If it's the main task then"),
     "                task_failed(t, exc)\n", 1, "the panel reports it and ends the app"),
    ("core", "def run(coro):\n    return run_until_complete(create_task(coro))\n",
     'def run(coro):\n    raise RuntimeError("the panel runs the loop: use asyncio.create_task(...)")\n', 1,
     "the panel's serve() steps the loop; every tutorial has run()"),
    ("core", ("async def _stopper():\n", "cur_task = None\n"), "", 1, "only Loop.stop() used it"),
    ("core", ("_stop_task = None\n\n\nclass Loop:\n", "def current_task():"), "", 1, "no Loop object: the panel owns the one loop"),
    ("core", ("def new_event_loop():\n", None), "_task_queue = TaskQueue()\n", 1, "one loop, made by the import"),
    ("event", ("# MicroPython-extension: This can be set from outside", None), "", 1, "ThreadSafeFlag is a stream, which needs io"),
    *((name, "from . import core\n", "", 1, "one module") for name in FILES[1:]),
    ("modasyncio", """    while (mp_obj_is_subclass_fast(MP_OBJ_FROM_PTR(mp_obj_get_type(self->data)), MP_OBJ_FROM_PTR(&task_type))) {
        self = MP_OBJ_TO_PTR(self->data);
""", """    mp_obj_task_t *half = self;   // follows at half the speed: met again, the tasks form a ring
    bool odd = false;
    while (mp_obj_is_subclass_fast(MP_OBJ_FROM_PTR(mp_obj_get_type(self->data)), MP_OBJ_FROM_PTR(&task_type))) {
        self = MP_OBJ_TO_PTR(self->data);
        if (odd) {
            half = MP_OBJ_TO_PTR(half->data);
        }
        odd = !odd;
        if (self == half) {
            mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("can't cancel: these tasks wait on each other"));
        }
""", 1, "tasks that wait on each other kept cancel() in this loop for good, out of reach of a stop"),
    ("funcs", "core.", "", 12, "one module"),
    ("event", "core.", "", 4, "one module"),
    ("lock", "core.", "", 6, "one module"),
]


def edited(name: str, text: str) -> str:
    for file, old, new, times, why in EDITS:
        if file != name:
            continue
        if isinstance(old, tuple):
            start, end = old
            first = text.find(start)
            last = len(text) if end is None else text.find(end, first + len(start))
            if text.count(start) != times or last < 0:
                raise Moved(f"asyncio's {name}: {start!r} .. {end!r} is not there {times} time(s) ({why})")
            text = text[:first] + new + text[last:]
        elif text.count(old) != times:
            raise Moved(f"asyncio's {name}: {old!r} is there {text.count(old)} times, not {times} ({why})")
        else:
            text = text.replace(old, new)
    return text


def module(tree: Path) -> str:
    return "".join(edited(name, (tree / "extmod/asyncio" / f"{name}.py").read_text()) for name in FILES)


def scheduler(tree: Path) -> str:
    return edited("modasyncio", (tree / "extmod/modasyncio.c").read_text())


def freeze(tree: Path, mpy_cross: Path, qstrs: Path, work: Path) -> str:
    """The C file, its strings those `qstrs` (genhdr/qstrdefs.preprocessed.h) lacks. -O2: no asserts, line numbers kept."""
    (work / "asyncio.py").write_text(module(tree))
    for command in ([mpy_cross, "-O2", "-msmall-int-bits=31", "-o", "asyncio.mpy", "asyncio.py"],
                    [sys.executable, tree / "tools/mpy-tool.py", "-f", "-mlongint-impl", "longlong", "-q", qstrs, "asyncio.mpy"]):
        run = subprocess.run([str(part) for part in command], cwd=work, capture_output=True, text=True)
        if run.returncode:
            raise Moved(f"{Path(str(command[0])).name}: {run.stdout}{run.stderr}")
    text, guards = re.subn(r"#if MICROPY_LONGINT_IMPL != \d+\n#error [^\n]*\n#endif\n", "", run.stdout)
    if guards != 1 or "mp_type_int" in text:   # it holds no integer past a small one, so a 64-bit host's build may take it
        raise Moved("mpy-tool.py: its check of the long integers is not the one known, or the module holds one")
    return ORIGIN + (tree / "LICENSE").read_text().split("\n--")[0] + " */\n" + text


if __name__ == "__main__":
    print(module(Path(sys.argv[1])))
