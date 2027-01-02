"""`asyncio` as an app finds it: MicroPython's own files, unchanged, and what the panel puts around them. @req PLG-191"""
from . import core
from .core import CancelledError, TimeoutError, Task, current_task, get_event_loop, new_event_loop
from .event import Event
from . import funcs
from .funcs import wait_for, wait_for_ms
from .lock import Lock
from _panel import bounded, task_failed, top_level

_create_task = core.create_task


def create_task(coro):
    return _create_task(bounded(coro))


def _kept(task):  # gather() and wait_for() tell its error; one they no longer wait for is logged, and the app goes on
    task.kept = True
    return task


core.create_task = lambda coro: _kept(create_task(coro))  # theirs
core.Loop.create_task = create_task
core.Loop.default_exception_handler = task_failed
core.run_until_complete = top_level(core.run_until_complete)  # as run() and the loop reach it


async def sleep_ms(ms):  # a coroutine, as in Python: two made together are two, and each can be a task
    await core.sleep_ms(ms)


def sleep(seconds):
    return sleep_ms(int(seconds * 1000))


def gather(*aws, return_exceptions=False):
    for aw in aws:
        if isinstance(aw, Task):
            _kept(aw)
    return funcs.gather(*aws, return_exceptions=return_exceptions)


def run(coro):
    core.run_until_complete()  # refuses where the panel runs the loop, before the coroutine is a task
    return core.run(coro)

# ruff: noqa: F401 - what is imported here is what an app finds in `asyncio`
