"""reference_run.py SCRIPT OFFSET FRAMES KEY=LITERAL ...: an app on CPython under a mock `lumilang` that follows the
python capability's rules (state literals, 33 ms frames, every() timers, uptime wrapping at 2**30), then each
registered verb at frames 10 and 100; prints what runner.c prints, plus a VERBS line. @req PLG-172"""
import json
import sys
import traceback
import types

PATH, OFFSET, FRAMES = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
state, timers, handlers, emitted = {}, [], {}, []
now = [5000]


def literal(value):
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, str):
        return json.dumps(value, ensure_ascii=False)
    if isinstance(value, int):
        return str(value)
    return "%.6g" % value


def put(*arguments, **keywords):
    if arguments:
        keywords = {arguments[0]: arguments[1]}
    for key, value in keywords.items():
        state[key] = literal(value)


def get(key, *default):
    if key not in state:
        return None
    text = state[key]
    if text in ("true", "false"):
        return text == "true"
    return json.loads(text)


def emit(verb, value=None):
    emitted.append("EMIT %s" % verb if value is None else "EMIT %s %.6g" % (verb, value))


def every(milliseconds, handler):
    period = max(milliseconds, 33)
    timers.append([period, now[0] + period, handler])


lumilang = types.ModuleType("lumilang")
lumilang.set, lumilang.get, lumilang.emit, lumilang.every = put, get, emit, every
lumilang.on = lambda verb, handler: handlers.__setitem__(verb, handler)
lumilang.uptime = lambda: now[0] % (1 << 30)
sys.modules["lumilang"] = lumilang
for pair in sys.argv[4:]:
    key, _, text = pair.partition("=")
    state[key] = text


def failure(error):
    frames = [entry for entry in traceback.extract_tb(error.__traceback__) if entry.filename == PATH]
    line = frames[-1].lineno - OFFSET if frames else "?"
    return "%s: %s (line %s)" % (type(error).__name__, error, line)


def run():
    for frame in range(FRAMES):
        now[0] += 33
        for timer in timers:
            if now[0] - timer[1] >= 0:
                timer[1] = now[0] + timer[0] if now[0] - timer[1] >= timer[0] else timer[1] + timer[0]
                timer[2]()
        if frame in (10, 100):
            for verb in list(handlers):
                handlers[verb]()


report = ""
try:
    exec(compile(open(PATH).read(), PATH, "exec"), {"__name__": "__main__"})
    print("VERBS " + ",".join(handlers))
    run()
except Exception as error:
    report = failure(error)
print("RUNNING", 0 if report else 1)
for key, text in state.items():
    print("STATE %s=%s" % (key, text))
for line in emitted:
    print(line)
print("REPORT", report)
