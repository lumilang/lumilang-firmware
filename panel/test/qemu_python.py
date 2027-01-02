#!/usr/bin/env python3
"""A Python app's script, and an app pushed as a plugin, on QEMU esp32s3 with quad PSRAM.

    python3 panel/test/qemu_python.py [--no-build] [--seconds 12] [--cycles N | --apps | --faults | --redraw | --stall [top|timer|tap]]

espsim boots only the esp32c3, which has no PSRAM and so no `python`; this builds the launcher, lumilang-remote and
mqtt-link for esp32s3 with PANEL_SIM=1 (the QEMU backend and LUMILANG verb), PANEL_PSRAM=quad, the OpenCores NIC and
the plugin receiver (PANEL_MQTT_PLUG), boots it under qemu-system-xtensa with -m 8M and an SDL dummy display, and
drives the console. Proves (PLG-102): `python` comes up from PSRAM; every() moves a label in the widget tree dump; an
over-budget handler is stopped and the panel answers; a script nested past the bound is refused and one at the bound
compiles, neither panicking. Proves (PLG-103), in a full lab with a broker: Scarf Hare
(plugin/plugins/scarf-hare) pushed over dn/plug gets a home-screen tile, opens on python-host, and a tap moves its score
label; its handler cost is read from the stop line. Proves (PLG-119): a script's json.loads and json.dumps, 16 deep.
Then the same image boots without PSRAM, announces no `python`, and refuses the push naming it. Proves (PLG-107, no
broker needed): a store served at PANEL_STORE_ORIGIN_OVERRIDE on the lab's loopback (10.0.2.2) lists Scarf Hare in the
plugin manager; a tap on Install against a file whose bytes differ from apps.json's sha256 installs nothing; the same
tap against the real file installs it, the home screen gets the tile, Scarf Hare opens and its score moves, from the
bundle the store serves (PLG-126), which its host reads as it is stored (PLG-130); the panel's own screens inflate from their bundle (FMT-31);
the internal RAM free at the fetch is read from the log. The Sonos app (PLG-125), on a fresh flash and a boot of its
own, installs from the same list with one tap, asks for the network at its first open (PLG-150), runs as a
network-granted app after a yes, and one tap removes it. The no-PSRAM boot lists no store app and never asks for apps.json. Under
-icount shift=3 a microsecond is 125 instructions; a board's time is not measured here. `--cycles N` runs only this
instead: the Sonos app installed, then opened and closed N times, HEALTH's internal and PSRAM free read before the first
open and after each close: the first close gives back what the open took, and the later closes hold steady (PLG-124).
`--apps` runs only this instead: every app the store lists installed from its bundle, then from its former one-file form, each opened,
tapped, closed and removed, with the free memory before the open and after the close (PLG-130).
`--stall` (a PANEL_CRASH_TEST=1 image; PLG-140) boots one document per boot that makes one long built-in call, which its budget ends (PLG-197), from its top
level, a timer or a tap: the display loop keeps passing and nothing restarts the panel; where it froze, `WDOG fire` ends the stall
and the same document is put up again, as a retained one is, to show whether it loops (this QEMU keeps no RTC memory across the reset: the guard's strikes are unseen).
`--faults` boots only PLG-136's proof: a failed MicroPython check in a top level, then in a handler, each stops its script
with a line naming file and line while the panel answers and the next script runs; a second in one boot reboots, its report
naming the code that asserted; the image's assert wrapper is in IRAM, and every sequence repetition in the image goes
through cap_python's size check (PLG-139). CI's scheduled run runs it.

`--redraw` boots only SEC-28's proof: taps on a screen whose script handler redraws it (lumilang.set) each reach the script, in
order, with the panel answering and no panic.

@req PLG-102 @req PLG-103 @req PLG-107 @req PLG-119 @req PLG-126 @req PLG-130 @req PLG-136 @req PLG-139 @req PLG-150 @req FMT-31 @req SEC-28
"""
import argparse
import hashlib
import json
import os
import queue
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "test"))
sys.path.insert(0, str(ROOT / "plugin" / "test"))
sys.path.insert(0, str(ROOT / "plugin"))
from test_blend_pie import qemu_bin, sh  # noqa: E402  - the QEMU esp32s3 harness
from test_cap_python import repetition_gaps  # noqa: E402  - the host test's reading of a linked binary
import plugc  # noqa: E402
sys.path.insert(0, str(ROOT / "panel" / "tools"))
import espsim  # noqa: E402

STORE_PORT = 8097
STORE_DIRECTORY = Path("/tmp/qemu_python_store")
STORE_LOG = Path("/tmp/qemu_python_store.log")
ORIGIN = f"http://10.0.2.2:{STORE_PORT}/q3wnp/"   # the bench origin: the guest reaches this lab at 10.0.2.2
SET = "pysim"
BUILD = ROOT / "panel" / "sets" / "esp32s3" / SET / "build"
fails = []

COUNTER = {
    "lumilang": 1, "id": "pycount",
    "script": "n = 0\ndef tick():\n    global n\n    n += 1\n    lumilang.set(word='tick ' + str(n))\nlumilang.every(100, tick)\n"
              "def spin():\n    while True:\n        pass\nlumilang.on('spin', spin)\n",
    "root": {"type": "col", "id": "root", "width": "fill", "height": "fill", "on": {"tap": "spin"},
             "children": [{"type": "label", "id": "count", "text": "{word}"}]},
}

# A tap whose handler redraws the screen at once (SEC-28): the event reaches the script after the input call returns.
REDRAW = {"lumilang": 1, "id": "pyredraw",
          "script": "n = 0\ndef bump():\n    global n\n    n += 1\n    lumilang.set(word='bumped ' + str(n))\nlumilang.on('bump', bump)\n",
          "root": {"type": "col", "id": "root", "width": "fill", "height": "fill", "on": {"tap": "bump"},
                   "children": [{"type": "label", "id": "count", "text": "{word}"}]}}

# super() over a tuple of classes fails MicroPython v1.29's own check at py/objtype.c:1358 (PLG-136).
FAULTY_TOP = {"lumilang": 1, "id": "pyfaulttop", "script": "lumilang.set(word='before')\nsuper((object,), 1).x\n",
              "root": {"type": "label", "id": "count", "text": "{word}"}}
RAISING_TOP = {**FAULTY_TOP, "id": "pyraisetop", "script": "lumilang.set(word='before')\nraise ValueError('x')\n"}
FAULTY_TAP = {"lumilang": 1, "id": "pyfaulttap", "script": "lumilang.on('boom', lambda: super((object,), 1).x)\n",
              "root": {"type": "col", "id": "root", "width": "fill", "height": "fill", "on": {"tap": "boom"},
                       "children": [{"type": "label", "id": "count", "text": "armed"}]}}
STOPPED = r"python: MicroPython failed its check at py/objtype\.c:1358: script stopped"

# One built-in call no budget reaches (PLG-140), from the top level, a timer (30 s of guest time in, past the guard's 15 s) and a tap.
LONG_CALL = "def long():\n    max(range(10**9))\n"
STALL_ROOT = {"type": "col", "id": "root", "width": "fill", "height": "fill", "on": {"tap": "long"},
              "children": [{"type": "label", "id": "count", "text": "{word}"}]}
STALLS = {
    "top": {"lumilang": 1, "id": "pystalltop", "script": "lumilang.set(word='before')\nmax(range(10**9))\n", "root": STALL_ROOT},
    "timer": {"lumilang": 1, "id": "pystalltimer", "root": STALL_ROOT,
              "script": LONG_CALL + "n = 0\ndef tick():\n    global n\n    n += 1\n    if n == 300:\n        long()\n"
                        "lumilang.every(100, tick)\nlumilang.on('long', long)\n"},
    "tap": {"lumilang": 1, "id": "pystalltap", "root": STALL_ROOT, "script": LONG_CALL + "lumilang.on('long', long)\n"},
}


def scripted(name, script):
    """COUNTER's screen under another script."""
    return COUNTER | {"id": name, "script": script}


# 192 brackets overflowed the 16 KB interpreter stack and panicked the panel before the nesting bound (PLG-102).
TOO_DEEP = scripted("pydeep", "x = " + "[" * 192 + "]" * 192 + "\n")
# At the bound of 48 parse nodes: `try` with `except` and `finally` (the most stack a node takes), calls, a power chain.
AT_BOUND = scripted("pybound", "".join(" " * level + "try:\n" for level in range(44)) + " " * 44 + "pass\n"
                    + "".join(" " * level + "except a as b: pass\n" + " " * level + "finally: pass\n" for level in range(43, -1, -1))
                    + "if 0:\n x = " + "len(" * 22 + "1" + ")" * 22 + "\n"
                    + "if 0:\n x = " + "a**" * 45 + "a\n"
                    + "lumilang.set(word='at the bound')\n")
JSON_APP = {
    "lumilang": 1, "id": "pyjson",
    "script": "import json\nv = json.loads('{\"a\": [1, 2.5, \"\\\\u00e4\"], \"b\": null}')\n"
              "deep = json.dumps(json.loads('[' * 16 + ']' * 16))\n"
              "lumilang.set(word=json.dumps([v['a'][0], v['a'][1], len(v['a'][2]), v['b'], len(deep)]))\n",
    "root": {"type": "col", "id": "root", "width": "fill", "height": "fill",
             "children": [{"type": "label", "id": "out", "text": "{word}"}]},
}


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    if not ok:
        fails.append(what)


class Panel:
    """qemu-system-xtensa -M esp32s3 on the merged flash, its console as lines."""

    def __init__(self, flash, psram=True, icount="shift=3,sleep=off", reboot=True, extra=(), network="user"):
        env = dict(os.environ, SDL_VIDEODRIVER="dummy")
        self.process = subprocess.Popen(
            [qemu_bin(), "-M", "esp32s3", *(["-m", "8M"] if psram else []), *(["-icount", icount] if icount else []),
             *([] if reboot else ["-no-reboot"]), "-display", "sdl", "-serial", "stdio", "-nic", f"{network},model=open_eth",
             "-drive", f"file={flash},if=mtd,format=raw", *extra],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, text=True, bufsize=1,
            errors="replace")   # the ROM prints bytes that are not UTF-8
        self.lines = queue.Queue()
        self.log = []
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        for line in self.process.stdout:
            self.lines.put(line.rstrip("\r\n"))

    def send(self, line):
        self.process.stdin.write(line + "\n")
        self.process.stdin.flush()

    def wait(self, pattern, timeout):
        """The first console line matching `pattern` within `timeout` s, else None; every line kept in `log`."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            try:
                line = self.lines.get(timeout=max(0.05, deadline - time.monotonic()))
            except queue.Empty:
                return None
            self.log.append(line)
            if re.search(pattern, line):
                return line
        return None

    def drain(self, seconds):
        self.wait(r"(?!)", seconds)

    def tree(self):
        """The @@W widget lines a TREE answers."""
        self.send("TREE")
        start = len(self.log)
        self.wait(r"^@@TREE_END|^@@ENDTREE|^@@W_END|^@@ERR TREE", 30)
        return [line for line in self.log[start:] if line.startswith("@@W")]

    def push(self, app):
        """`app`'s document up with its `script` beside it, as python-host opens one; a document without one, alone."""
        doc = {name: value for name, value in app.items() if name != "script"}
        if "script" in app:
            self.send("APPSCRIPT " + app["script"].encode().hex())
            if self.wait(r"@@OK APPSCRIPT", 30) is None:
                return None
        self.send("LUMILANG " + json.dumps(doc, separators=(",", ":")))
        return self.wait(r"@@LUMILANG ", 60)

    def stop(self):
        self.process.kill()


def build():
    env = dict(os.environ, PANEL_SIM="1", PANEL_PSRAM="quad", PLUG_LINK="openeth", PANEL_MQTT_OTA="1",
               PANEL_MQTT_PLUG="1", PANEL_STORE_ORIGIN=ORIGIN, PANEL_TREE_DUMP="1")   # every check reads the tree
    subprocess.run([sys.executable, str(ROOT / "plugin/plugc.py"), "--target", "esp32s3", "build", "launcher",
                    "plugin-manager", "lumilang-remote", "mqtt-link", "--name", SET], env=env, check=True)


def merged(build=BUILD):
    out = build / "flash16.bin"
    made = sh(f"cd {build} && esptool.py --chip esp32s3 merge_bin --fill-flash-size 16MB -o {out} @flash_args",
              capture_output=True, text=True)
    if made.returncode:
        sys.exit(f"qemu_python: merge failed\n{made.stdout[-2000:]}{made.stderr[-2000:]}")
    return out


def label_text(widgets, node_id):
    for line in widgets:
        if f'"name":"{node_id}"' in line:
            found = re.search(r'"text":"([^"]*)"', line)
            return found[1] if found else None
    return None


def counter_proof(panel):
    """every() moves a bound label; a runaway on() handler is stopped and the panel still answers."""
    check(panel.push(COUNTER) is not None, "an app's document and script go up")
    panel.drain(2)
    first = label_text(panel.tree(), "count")
    panel.drain(2)
    widgets = panel.tree()
    second = label_text(widgets, "count")
    print("  tree:", next((line[:160] for line in widgets if '"name":"count"' in line), "(no count node)"))
    check(bool(first) and bool(second) and first != second and second.startswith("tick "),
          f"every() moved the bound label: {first!r} then {second!r}")
    panel.send("TAP 160 120")
    stopped = panel.wait(r"python: .*on\(\"spin\"\) ran past its 20 ms budget", 30)
    check(stopped is not None, "a handler past its budget is stopped and said")
    panel.send("ALIVE")
    check(panel.wait(r"@@HERE", 10) is not None, "and the panel still answers")


def design_proof(panel):
    """A design that carries a `script`, as one could until 2027-01: shown, none of it run, said once. @req PLG-130"""
    start = len(panel.log)
    panel.send("FSTATE " + json.dumps({"word": "drawn"}))
    panel.send("LUMILANG " + json.dumps(COUNTER | {"id": "pydesign"}, separators=(",", ":")))
    check(panel.wait(r'@@LUMILANG \{"ok":true', 60) is not None, "a design that carries a script goes up")
    panel.drain(3)
    shown = label_text(panel.tree(), "count")
    check(shown == "drawn", f"its screen shows and its script does not run: {shown!r}")
    said = [line for line in panel.log[start:] if re.search(r"lumilang: (F121\b|script: a design runs none)", line)]   # an image logs the message's number
    check(len(said) == 1, f"and the log says so once: {said}")
    panel.send("FSTATE {}")


def json_proof(panel):
    """json.loads and json.dumps in an app's script, 16 containers deep, on the target's floats. @req PLG-119"""
    check(panel.push(JSON_APP) is not None, "an app whose script uses json goes up")
    panel.drain(2)
    text = label_text(panel.tree(), "out")
    check(text == "[1, 2.5, 1, null, 32]", f"loads then dumps on the panel: {text!r}")


def redraw_proof(panel):
    """Taps on a screen whose handler redraws it each reach the script, in order. @req SEC-28"""
    check(panel.push(REDRAW) is not None, "an app whose handler redraws its screen goes up")
    panel.drain(2)
    tap_awake(panel)
    for tap in range(1, 6):
        if tap > 1:
            panel.send("TAP 160 120")
        panel.drain(2)
        shown = label_text(panel.tree(), "count")
        check(shown == f"bumped {tap}", f"tap {tap} reached the handler, which redrew the screen: {shown!r}")
    panel.send("ALIVE")
    check(panel.wait(r"@@HERE", 10) is not None, "and the panel still answers")


def nesting_proof(panel):
    """A script nested past the bound is refused and said and one at the bound compiles, neither a panic. @req PLG-102"""
    start = len(panel.log)
    check(panel.push(TOO_DEEP) is not None, "an app whose script nests 192 brackets goes up")
    refusal = r"python: the script does not compile: .*line 1 nests more than 48 levels deep"
    check(any(re.search(refusal, line) for line in panel.log[start:]), "its script is refused, naming line and bound")
    check(panel.push(AT_BOUND) is not None, "the pybound document goes up")
    panel.drain(1)
    check(label_text(panel.tree(), "count") == "at the bound", "a script at the bound compiles and runs")
    panel.send("ALIVE")
    check(panel.wait(r"@@HERE", 10) is not None, "and the panel still answers")


def ticking(panel):
    """The counter's every() moving its label: the script after a stop runs."""
    check(panel.push(COUNTER) is not None, "the next app goes up")
    panel.drain(2)
    first = label_text(panel.tree(), "count")
    panel.drain(2)
    second = label_text(panel.tree(), "count")
    check(bool(first) and bool(second) and first != second, f"and its every() moves the label: {first!r} then {second!r}")


def free_ram(panel):
    """Internal heap and PSRAM free, from one HEALTH answer."""
    panel.send("HEALTH")
    line = panel.wait(r"^@@HEALTH \{", 30)
    fields = json.loads(line.split(" ", 1)[1]) if line else {}
    return fields.get("heap_int"), fields.get("psram")


def tap_awake(panel):
    """A tap the document gets: an idle panel takes its first tap as a wake."""
    panel.send("WAKE")
    panel.wait(r"^@@WAKE ", 10)
    panel.send("TAP 160 120")


def stop_proof(panel, doc, tap):
    """One failed check stops its script, said with file and line; the panel answers and the next script runs."""
    start = len(panel.log)
    check(panel.push(doc) is not None, f"{doc['id']} goes up")
    if tap:
        tap_awake(panel)
    stopped = next((line for line in panel.log[start:] if re.search(STOPPED, line)), None) or panel.wait(STOPPED, 30)
    print(f"  {doc['id']}: {stopped}")
    check(stopped is not None, f"{doc['id']}'s failed check stops the script, naming py/objtype.c:1358")
    panel.send("ALIVE")
    check(panel.wait(r"@@HERE", 10) is not None, "and the panel still answers")
    ticking(panel)


def display_pass_age_ms(panel):
    """Guest milliseconds since the display loop last passed, from the watchdog verb of a PANEL_CRASH_TEST image."""
    panel.send("WDOG state")
    line = panel.wait(r'@@WDOG \{"taken"', 15)
    found = re.search(r'"pass_age_ms":(\d+)', line or "")
    return int(found[1]) if found else None


def guest_up_ms(panel):
    panel.send("HEALTH")
    line = panel.wait(r"^@@HEALTH \{", 30)
    return json.loads(line.split(" ", 1)[1]).get("up_ms") if line else None


def watch_after_call(panel, where, start):
    """'stayed up' once the log says the script stopped and the loop passes, 'frozen after the stall' when it does not,
    None when the loop stopped passing and nothing stopped the call."""
    deadline = time.monotonic() + 600
    while time.monotonic() < deadline:
        panel.drain(3)
        age = display_pass_age_ms(panel)
        if any("interpreter stalled" in line or "ms budget" in line for line in panel.log[start:]):
            panel.drain(3)
            age = display_pass_age_ms(panel)
            print(f"  {where}: stall said; the display loop last passed {age} ms ago")
            return "stayed up" if age is not None and age < 5000 else "frozen after the stall"
        if age is not None and age >= 5000:
            print(f"  {where}: the display loop has not passed for {age} ms")
            return None
    return "no verdict"


def stall_once(panel, where):
    """The document `where` goes up and makes its call. 'barred', 'stayed up' (the loop passes again within seconds of the
    stall) or 'reset' (frozen until the watchdog's expiry, which QEMU only delivers by `WDOG fire`)."""
    start = len(panel.log)   # a top level that stalls says so while it loads
    reply = panel.push(STALLS[where])   # and one that never returns gives no reply
    if "barred" in (reply or ""):
        return "barred"
    if reply is None and where != "top":
        return "no answer"
    if where == "tap":
        up_then = guest_up_ms(panel) or 0
        while (guest_up_ms(panel) or 0) - up_then < 16000:   # past doc_guard's 15 s forgiveness
            panel.drain(2)
        tap_awake(panel)
    verdict = watch_after_call(panel, where, start)
    if verdict:
        return verdict
    while (display_pass_age_ms(panel) or 0) < 30000:
        panel.drain(5)
    panel.send("WDOG fire")
    return "reset" if panel.wait(r"@@READY", 300) else "no reset"


def stall_proofs(flash, only):
    """PLG-140 on its own boots, one document each: what one long built-in call does to the screen; a document that
    froze it is put up again, as a retained one is, up to three times."""
    for where in [only] if only else STALLS:
        panel = Panel(flash)
        try:
            check(panel.wait(r"@@READY", 300) is not None, f"the esp32s3 image boots to @@READY under QEMU ({where})")
            if any("mqtt-link: broker from build" in line for line in panel.log):
                panel.wait(r'^@@MQTT \{"up":true', 120)
            outcomes = []
            for _ in range(3):
                outcomes.append(stall_once(panel, where))
                if outcomes[-1] != "reset":
                    break
                panel.drain(5)
            print(f"  {where}: outcome of each time the document went up: {outcomes}")
            check(outcomes == ["stayed up"], f"{where}: the display loop keeps passing after the call and nothing restarts the panel")
            panel.send("TREE")
            check(panel.wait(r"^@@W", 30) is not None, f"{where}: the screen still answers a tree")
            check(not [line for line in panel.log if "Guru Meditation" in line], f"{where}: no panic")
        finally:
            panel.stop()
            Path(f"/tmp/qemu_python_stall_{where}.log").write_text("\n".join(panel.log) + "\n")


def toolchain_output(tool, arguments):
    """The esp32s3 toolchain's `tool` over this build's ELF, as text."""
    return sh(f"xtensa-esp32s3-elf-{tool} {arguments}", capture_output=True, text=True).stdout


def wrapper_in_iram():
    """IRAM code asserts with the flash cache off, so the wrapper in front of IDF's assert is in IRAM. @req PLG-136"""
    found = re.search(r"^([0-9a-f]+) T __wrap___assert_func$", toolchain_output("nm", BUILD / "panel.elf"), re.M)
    check(bool(found) and 0x40370000 <= int(found[1], 16) < 0x403E0000,
          f"the assert wrapper is in IRAM (at {found and found[1]})")


def repetition_checked():
    """A linker redirect covers calls between object files only, so the image itself is read. @req PLG-139"""
    gaps = repetition_gaps(toolchain_output("objdump", f"-d --no-show-raw-insn {BUILD / 'panel.elf'}"))
    check(not gaps, f"every sequence repetition in the image goes through the size check {gaps}")


def names_asserting_code(report):
    """QEMU reports the cache off, so IDF's report holds an address: it is the check's, not the wrapper's. @req PLG-136"""
    address = re.search(r"assert failed: (0x[0-9a-f]+) ", report or "")
    where = toolchain_output("addr2line", f"-fi -e {BUILD / 'panel.elf'} {address[1]}") if address else ""
    check("objtype.c:1358" in where, f"the report's address is in the code that asserted ({' '.join(where.split()) or report})")


def fault_proofs(flash):
    """PLG-136 on its own boots: a top level, then a handler, each stopped; a second failed check in one boot reboots."""
    panel = Panel(flash)
    try:
        check(panel.wait(r"@@READY", 300) is not None, "the esp32s3 image boots to @@READY under QEMU")
        if any("mqtt-link: broker from build" in line for line in panel.log):   # a lab's image: its session takes heap once
            panel.wait(r'^@@MQTT \{"up":true', 120)
        ticking(panel)
        free_ram(panel)   # the first HEALTH takes its own line buffer
        figures = []
        for doc in (RAISING_TOP, RAISING_TOP, FAULTY_TOP):   # a script that raised twice, then the failed check
            if doc is FAULTY_TOP:
                stop_proof(panel, doc, tap=False)
            else:
                check(panel.push(doc) is not None, f"{doc['id']} goes up")
                ticking(panel)
            figures.append(free_ram(panel))
        print(f"  heap_int and psram free with the counter up, after a raise, a raise, the failed check: {figures}")
        spread = [max(abs(second - first), 1024) for first, second in zip(*figures[:2])] if None not in sum(figures, ()) else []
        check(bool(spread) and all(abs(after - before) <= bound for before, after, bound in zip(figures[1], figures[2], spread)),
              f"internal heap and PSRAM free after the failed check are within a normal stop's spread {spread}")
        check(panel.push(FAULTY_TAP) is not None, "a second faulty script goes up")
        tap_awake(panel)
        aborted = panel.wait(r"assert failed: .*:1358 ", 30)
        print(f"  second: {aborted}")
        check(aborted is not None, "a second failed check in one boot reaches IDF's assert, naming the line")
        names_asserting_code(aborted)
        check(panel.wait(r"@@READY", 300) is not None, "and the panel reboots")
        stop_proof(panel, FAULTY_TAP, tap=True)
        errors = [line for line in panel.log if "Guru Meditation" in line]
        check(not errors, "no other panic")
    finally:
        panel.stop()
        Path("/tmp/qemu_python_faults.log").write_text("\n".join(panel.log) + "\n")


def node_centre(widgets, node_id):
    for line in widgets:
        if f'"name":"{node_id}"' in line:
            found = re.search(r'"cx":(-?\d+),"cy":(-?\d+)', line)
            return (int(found[1]), int(found[2])) if found else None
    return None


# The plugin push over MQTT, which only this file still drives: plugin/test/test_qemu.py dropped its own MQTT cases
# with WAMR (#199) and took these with them, leaving this module importing two names nobody defined. They live with
# their one caller now. tools/otaflash.py's Conn and chunks() do the wire: a second offset-prefix encoder is a second
# place for the one arithmetic bug that shows at neither end. @req CI-62


def mqtt_env_missing():
    """None when this lab can run the case; otherwise why not."""
    need = ("MQTT_HOST", "MQTT_USERNAME", "MQTT_PASSWORD")
    missing = [name for name in need if not os.environ.get(name)]
    return f"not a full lab with a broker (unset: {', '.join(missing)})" if missing else None


def broker_session(tag):
    """A broker connection as `server`, the credential a lab holds and the one the ACL lets write a device's dn/."""
    # `tag` only separates client identifiers: a broker drops the older session when two share one [MQTT-3.1.4-2].
    sys.path.insert(0, str(ROOT / "tools"))
    from otaflash import Conn

    return Conn(os.environ["MQTT_HOST"], int(os.environ.get("MQTT_PORT", "1883")),
                os.environ["MQTT_USERNAME"], os.environ["MQTT_PASSWORD"],
                f"qemupython-{tag}-{os.getpid()}")


def plugin_session(device, tag, *extra_topics):
    """broker_session(), subscribed to this board's up/plug and any `extra_topics`."""
    session = broker_session(tag)
    session.subscribe(f"disp/{device}/up/plug", *extra_topics)
    return session


def mqtt_push(device, blob, plugin_id, timeout=60, done=None, extra=None):
    """Approve `device` and push `blob` over dn/plug/{begin,data,end}; None when it took, else why not."""
    sys.path.insert(0, str(ROOT / "tools"))
    from otaflash import chunks

    session = plugin_session(device, "push", f"disp/{device}/up/ota")
    base = f"disp/{device}/dn/plug/"
    replies = []

    def sink(message):
        replies.append(message[1])   # otaflash.Conn.pump() already decodes a PUBLISH payload to str

    # `approve` is the one message this device cannot yet be subscribed to receive, because its own MQTT reconnect runs
    # on a schedule nothing here controls. So it is retried alone until anything answers - proof the session is up.
    end = time.time() + timeout
    while not replies:
        if time.time() > end:
            session.close()
            return f"no reply at all after {timeout}s - is the board's own MQTT session ever up?"
        session.publish(f"disp/{device}/dn/ota/approve", device.encode(), qos=1, sink=sink)
        for message in session.pump(3.0):
            sink(message)

    digest = hashlib.sha256(blob).hexdigest()
    header = json.dumps({"id": plugin_id, "size": len(blob), "sha256": digest, "version": "pushed-472",
                         **(extra or {})}, separators=(",", ":"))   # extra: a python app's kind and caps (PLG-103)
    # "pushed bytes" is in both of do_end()'s success lines and in neither failure line; "installed:" alone also matches
    # its "written to pluginfs - not part of this image's linked set", which is not a push this case may call good.
    took = done or (lambda reply: "pushed bytes" in reply and "running" in reply)
    # Time-budgeted, not a fixed count: do_end() runs the digest check and a real plug_init() inside the same MQTT
    # callback as the render loop's other work, and a short fixed wait was seen to time out a good push.
    push_end = time.time() + 30.0
    while time.time() < push_end:
        replies.clear()
        session.publish(base + "begin", header.encode(), qos=1, sink=sink)
        for _, payload in chunks(blob, 512):
            session.publish(base + "data", payload, qos=1, sink=sink)
        session.publish(base + "end", b"", qos=1, sink=sink)
        for message in session.pump(8.0):
            sink(message)
        if any(took(reply) for reply in replies):
            session.close()
            return None
    session.close()
    return f"no matching reply on up/plug after 30s (replies seen: {replies!r})"


def push_scarf(done):
    """Scarf Hare's bytes over dn/plug as a python app; the reply `done` accepts, or why not."""
    extra = {"kind": "python", "caps": ["python"]}
    return mqtt_push(espsim.panel_ident(), plugc.python_app_bytes("scarf-hare"), "scarf-hare",
                     timeout=120, done=done, extra=extra)


def go_home(panel):
    """Leave the app on screen and come to the home screen, whose tiles are read from storage when it is drawn."""
    panel.send("NEXTAPP")
    panel.drain(2)
    panel.send("SWIPE 160 239 160 140 200")
    panel.drain(3)
    return panel.tree()


def scarf_proof(panel, seconds):
    """Scarf Hare's tile on the home screen, opened, tapped: the score label moves. @req PLG-103"""
    widgets = go_home(panel)
    tile = node_centre(widgets, "open_scarf-hare")
    check(tile is not None, "the home screen has a Scarf Hare tile")
    if tile is None:
        return
    panel.send(f"TAP {tile[0]} {tile[1]}")
    opened = panel.wait(r'@@OPEN \{"id":"scarf-hare","stored":true,"host":"python-host"', 30)
    print(f"  open: {opened}")
    check(opened is not None, "the tile opens Scarf Hare on python-host")
    panel.drain(2)
    seen = [label_text(panel.tree(), "score")]
    began = time.monotonic()
    while time.monotonic() - began < seconds:
        panel.send("TAP 160 120")
        panel.drain(0.5)
        seen.append(label_text(panel.tree(), "score"))
    print(f"  score labels: {seen}")
    check(any(text not in (None, "") for text in seen) and len(set(seen)) > 1, "a tap moves the score label")
    before = len(panel.log)
    panel.send("SWIPE 160 239 160 140 200")   # leaving Scarf Hare stops its script and prints its handler cost
    pattern = r"python: stopped after \d+ handler calls"
    cost = panel.wait(pattern, 30) or next((line for line in panel.log[before:] if re.search(pattern, line)), None)
    print(f"  scarf-hare: {cost}")
    check(cost is not None, "Scarf Hare's handler cost is reported when it stops")


def install_proof(panel, seconds):
    """Scarf Hare pushed over the broker, then opened as scarf_proof does. @req PLG-103"""
    try:
        refusal = push_scarf(lambda reply: "not part of this image's linked set" in reply)
    except SystemExit as stopped:   # espsim.panel_ident() exits when the panel never named its id
        refusal = str(stopped)
    check(refusal is None, f"Scarf Hare is pushed into the panel's plugin storage ({refusal or 'stored'})")
    if refusal is not None:
        return
    scarf_proof(panel, seconds)


def serve_store():
    """tools/mkstore.py's real store, served on the lab's loopback; returns the server and the app file's path."""
    shutil.rmtree(STORE_DIRECTORY, ignore_errors=True)
    made = subprocess.run([sys.executable, str(ROOT / "tools" / "mkstore.py"), str(STORE_DIRECTORY)],
                          capture_output=True, text=True)
    if made.returncode:
        sys.exit(f"qemu_python: mkstore failed\n{made.stdout[-1500:]}{made.stderr[-1500:]}")
    server = subprocess.Popen([sys.executable, str(ROOT / "tools" / "storeserve.py"), str(STORE_DIRECTORY), str(STORE_PORT)],
                              stderr=STORE_LOG.open("w"))
    time.sleep(2)
    return server, STORE_DIRECTORY / "q3wnp" / "apps" / "scarf-hare.fbnd"


def store_requests():
    return STORE_LOG.read_text().splitlines() if STORE_LOG.exists() else []


def open_plugin_manager(panel, listed=True):
    """The plugin manager from the home screen, once its fetches have landed: a store-apps row (`listed`) or the store's reply."""
    asked = sum("device.json" in line for line in store_requests())
    widgets = go_home(panel)
    tile = node_centre(widgets, "open_plugin-manager")
    check(tile is not None, "the home screen has a plugin manager tile")
    if tile is None:
        return []
    panel.send(f"TAP {tile[0]} {tile[1]}")
    check(panel.wait(r'@@OPEN \{"id":"plugin-manager"', 30) is not None, "the tile opens the plugin manager")
    for _ in range(30):
        panel.drain(2)
        if listed:
            widgets = panel.tree()
            if any('"name":"pm_get_' in line for line in widgets):
                return widgets
        elif sum("device.json" in line for line in store_requests()) > asked:
            for _ in range(30):   # until the reply replaces "asking the store...": a fixed 6 s was shorter than a loaded node's answer
                panel.drain(2)
                if not any("asking the store" in line for line in panel.tree()):
                    break
            return panel.tree()
    return panel.tree()


def tap_node(panel, widgets, node_id):
    centre = node_centre(widgets, node_id)
    check(centre is not None, f"the screen has {node_id}")
    if centre is None:
        return False
    panel.send(f"SCROLLTO {node_id}")   # a button below the fold takes no tap; one on the glass stays where it is
    if panel.wait(r"@@SCROLLTO \{", 10):
        centre = node_centre(panel.tree(), node_id) or centre
    panel.send(f"TAP {centre[0]} {centre[1]}")
    return True


def heap_figures(panel):
    """The installer's own log of internal RAM free at the start and end of the fetch, as (when, free, lowest)."""
    found = [re.search(r"plugstore: (fetch start|fetch end): heap_int (\d+) heap_int_min (\d+)", line) for line in panel.log]
    return [(match[1], int(match[2]), int(match[3])) for match in found if match]


def store_proof(panel, app_file, seconds):
    """Scarf Hare from the store: a wrong file installs nothing, the real one installs, gets a tile, opens and scores. @req PLG-107"""
    widgets = open_plugin_manager(panel)
    check(any('"name":"pm_get_scarf-hare"' in line for line in widgets), "the plugin manager lists Scarf Hare from apps.json")
    real = app_file.read_bytes()
    app_file.write_bytes(real[:-2] + bytes([real[-2] ^ 1]) + real[-1:])       # same length, one byte different
    if tap_node(panel, widgets, "pm_get_scarf-hare"):
        refused = panel.wait(r"plugstore: install refused: .*sha256", 120)
        print(f"  tampered: {refused}")
        check(refused is not None, "a file that differs from apps.json's sha256 is refused, naming the hash")
    panel.drain(3)
    widgets = panel.tree()
    check(any('"name":"pm_get_scarf-hare"' in line for line in widgets) and not any('"name":"pm_del_scarf-hare"' in line for line in widgets),
          "and nothing is installed")
    app_file.write_bytes(real)
    if tap_node(panel, widgets, "pm_get_scarf-hare"):
        done = panel.wait(r"plugstore: install done", 180)
        print(f"  installed: {done}")
        check(done is not None, "the real file installs")
    panel.drain(3)
    check(any('"name":"pm_del_scarf-hare"' in line for line in panel.tree()), "the plugin manager now offers Remove")
    figures = heap_figures(panel)
    print(f"  internal RAM free at the fetch (when, free, lowest): {figures}")
    check(len(figures) >= 2, "heap_int is logged at the start and end of the install")
    requests = store_requests()
    check(sum("apps.json" in line for line in requests) >= 2 and sum("apps/scarf-hare.fbnd" in line for line in requests) >= 2,
          "the store saw apps.json and the app's bundle requested by the panel")
    scarf_proof(panel, seconds)
    check(lent_bytes(panel, "scarf-hare")[-1:] == [len(real)], "the host is lent the bundle as it is stored, nothing joined (PLG-130)")


def former_proof(panel, app_file, seconds):
    """The store row without its bundle: Scarf Hare removed and installed again comes in its former form and opens. @req PLG-126"""
    listing_path = app_file.parent.parent / "apps.json"
    listing = json.loads(listing_path.read_text())
    for row in listing["apps"]:
        row.pop("bundle", None)
    listing_path.write_text(json.dumps(listing, separators=(",", ":")) + "\n")
    widgets = open_plugin_manager(panel, listed=False)
    for _ in range(3):   # a tap while the screen rebuilds from a fetch can land on the old screen
        if not tap_node(panel, widgets, "pm_del_scarf-hare"):
            break
        panel.drain(4)
        widgets = panel.tree()
        if any('"name":"pm_get_scarf-hare"' in line for line in widgets):
            break
    if tap_node(panel, widgets, "pm_get_scarf-hare"):
        check(panel.wait(r"plugstore: install done", 180) is not None, "the former form installs from the store")
    panel.drain(3)
    scarf_proof(panel, seconds)
    check(lent_bytes(panel, "scarf-hare")[-1:] == [len(plugc.python_app_bytes("scarf-hare"))], "the host is lent the former form as it is stored (PLG-126)")


def lent_bytes(panel, app):
    """How many bytes the host was lent at each open of stored `app`, from the @@STORED lines. @req PLG-130"""
    stored = [json.loads(line.split("@@STORED ", 1)[1]) for line in panel.log if "@@STORED {" in line]
    return [line["len"] for line in stored if line["id"] == app]


def open_sonos(panel):
    """The Sonos tile on the home screen tapped; True once python-host has it open."""
    if not tap_node(panel, go_home(panel), "open_sonos-app"):
        return False
    opened = panel.wait(r'@@OPEN \{"id":"sonos-app","stored":true,"host":"python-host"', 30) is not None
    check(opened, "its tile opens it on python-host")
    panel.drain(3)
    return opened


def asks(panel):
    return any('"name":"python_host_ask_title"' in line and '"hidden":false' in line for line in panel.tree())


def consent_proof(panel):
    """The installed Sonos app opened three times: refused, then allowed, then unasked. @req PLG-150"""
    if open_sonos(panel):
        check(asks(panel), "the first open asks for the network")
        if tap_node(panel, panel.tree(), "python_host_deny"):
            panel.drain(10)
            check(any('"name":"python_host_refused_title"' in line and '"hidden":false' in line for line in panel.tree())
                  and not asks(panel) and not any("pyapp: " in line for line in panel.log),
                  "after Deny the panel's note is shown and no session worker runs the app")
    if open_sonos(panel):
        check(asks(panel), "a refused app asks again")
        if tap_node(panel, panel.tree(), "python_host_allow"):
            check(panel.wait(r"pyapp: sonos app up: 0 rooms", 60) is not None, "after Allow it runs on the session worker")
            panel.drain(3)
            check(any("Keine Lautsprecher gefunden" in line for line in panel.tree()), "and shows that no speaker answers")
    if tap_node(panel, go_home(panel), "open_sonos-app"):
        check(panel.wait(r"pyapp: sonos app up", 60) is not None, "the yes is kept: the next open runs it")
        check(not asks(panel), "and asks nothing")


def sonos_proof(panel):
    """The Sonos app from the store: the list names its reach, the first open asks, a no shows the panel's note, a yes
    runs it on the session worker (no speaker answers under QEMU: the offline state) and is kept, and one tap removes it.
    @req PLG-124 @req PLG-125 @req PLG-150"""
    widgets = open_plugin_manager(panel)
    check(any('"name":"pm_get_sonos-app"' in line for line in widgets), "the plugin manager lists the Sonos app")
    check(any("can reach your home network and internet" in line for line in widgets), "and says what it may reach")
    if tap_node(panel, widgets, "pm_get_sonos-app"):
        check(panel.wait(r"plugstore: install done", 180) is not None, "one tap installs it")
    panel.drain(3)
    consent_proof(panel)
    widgets = open_plugin_manager(panel)
    panel.send("TAP 160 8")   # the panel dims while the store loads; a tap on the header wakes it, not on a button
    panel.drain(2)
    if tap_node(panel, widgets, "pm_del_sonos-app"):
        panel.drain(3)
        widgets = panel.tree()
        check(any("removed sonos-app" in line for line in widgets) and any('"name":"pm_get_sonos-app"' in line for line in widgets),
              "one tap removes it and the row offers Install again")
    check(not any('"name":"open_sonos-app"' in line for line in go_home(panel)), "and the home screen has no Sonos tile")


def free_figures(panel):
    """HEALTH's internal and PSRAM free in bytes, (heap_int, psram); None for a lost answer."""
    panel.send("HEALTH")
    line = panel.wait(r"^@@HEALTH \{", 30)
    internal, psram = (re.search(rf'"{name}":(\d+)', line or "") for name in ("heap_int", "psram"))
    return (int(internal[1]), int(psram[1])) if internal and psram else None


def ends_said(panel):
    return sum("pyapp: the app ended" in line for line in panel.log)


def cycles_proof(panel, cycles):
    """The Sonos app installed, then opened and closed `cycles` times: what each close leaves free. @req PLG-124"""
    widgets = open_plugin_manager(panel)
    if tap_node(panel, widgets, "pm_get_sonos-app"):
        check(panel.wait(r"plugstore: install done", 180) is not None, "one tap installs the Sonos app")
    go_home(panel)
    panel.drain(5)
    before, after = free_figures(panel), []
    for cycle in range(cycles):
        if not tap_node(panel, go_home(panel), "open_sonos-app"):
            break
        if cycle == 0:   # asked once (PLG-150); no drain on later opens, it would eat the line waited for
            panel.drain(3)
            if not tap_node(panel, panel.tree(), "python_host_allow"):
                break
        if panel.wait(r"pyapp: sonos app up", 90) is None:
            break
        ended = ends_said(panel)
        go_home(panel)   # its document goes, and with it the app
        if ends_said(panel) == ended and panel.wait(r"pyapp: the app ended", 30) is None:
            break
        panel.drain(3)
        after.append(free_figures(panel))
    check(before is not None and len(after) == cycles and None not in after, f"the Sonos app opened and closed {cycles} times")
    if before is not None and after and None not in after:
        judge_closes(before, after)


def app_round(panel, app, manifest, size):
    """`app` installed from the store, opened, tapped, closed and removed; its free figures before and after."""
    widgets = open_plugin_manager(panel)
    if not tap_node(panel, widgets, f"pm_get_{app}"):
        return
    check(panel.wait(r"plugstore: install done", 180) is not None, f"{app}: one tap installs it")
    go_home(panel)
    panel.drain(4)
    before = free_figures(panel)
    if tap_node(panel, go_home(panel), f"open_{app}"):
        opened = panel.wait(rf'@@OPEN \{{"id":"{app}","stored":true,"host":"python-host"', 30)
        check(opened is not None, f"{app}: its tile opens it on python-host")
        check(lent_bytes(panel, app)[-1:] == [size], f"{app}: the host is lent the {size} stored bytes")
        panel.drain(3)
        if (manifest.get("hardware") or {}).get("network"):
            check(asks(panel), f"{app}: it asks for the network")
            tap_node(panel, panel.tree(), "python_host_allow")
            panel.drain(8)
        first = panel.tree()
        check(len(first) > 1 and not asks(panel) and not any("python_host" in line for line in first), f"{app}: its own screen is up ({len(first)} nodes)")
        for _ in range(3):
            panel.send("TAP 160 120")
            panel.drain(1)
        during = free_figures(panel)
        start = len(panel.log)
        go_home(panel)
        panel.drain(4)
        stopped = [line for line in panel.log[start:] if re.search(r"python: .*stopped after|pyapp: the app ended", line)]
        script = (manifest["dir"] / manifest["script"]).read_text()
        if re.search(r"lumilang\.(on|every|on_frame)\(|async def", script):   # a store app that is only a picture has a script of one comment
            check(bool(stopped), f"{app}: its script ends with its screen: {stopped[:1]}")
        after = free_figures(panel)
        print(f"  {app}: internal, PSRAM free before {before}, open {during}, closed {after}")
        check(None not in (before, after) and before[0] - after[0] <= 1024 and before[1] - after[1] <= 2048, f"{app}: its close gives the memory back")
    tap_node(panel, open_plugin_manager(panel), f"pm_del_{app}")
    panel.drain(3)


def apps_proof(panel):
    """Every shipped app in both forms the store has. @req PLG-130 @req PLG-126"""
    apps = {app: manifest for app, manifest in plugc.python_apps().items() if not manifest.get("android_only")}
    listing_path = STORE_DIRECTORY / "q3wnp" / "apps.json"
    listing = json.loads(listing_path.read_text())
    for form in ("bundle", "former"):
        print(f"{form} form")
        for app in sorted(apps):
            app_round(panel, app, apps[app], len(plugc.python_app_bundle(app) if form == "bundle" else plugc.python_app_bytes(app)))
        for row in listing["apps"]:
            row.pop("bundle", None)
        listing_path.write_text(json.dumps(listing, separators=(",", ":")) + "\n")


def judge_closes(before, after):
    """Each close's free figures against before the first open; the first close's and the spread of the rest held."""
    print(f"  before the first open (internal, PSRAM free): {before}")
    for close, (internal, psram) in enumerate(after, start=1):
        print(f"  after close {close}: {(internal, psram)}, {internal - before[0]:+} B internal and {psram - before[1]:+} B PSRAM"
              " against before the first open")
    internal, psram = zip(*after)
    later_internal, later_psram = internal[1:] or internal, psram[1:] or psram
    check(abs(internal[0] - before[0]) <= 64 and abs(psram[0] - before[1]) <= 1024,
          "the first close gives back what the open took, within 64 B of internal RAM and 1 KB of PSRAM")
    check(max(later_internal) - min(later_internal) <= 128 and max(later_psram) - min(later_psram) <= 1024,
          "the closes after it hold steady, within 128 B of internal RAM and 1 KB of PSRAM")


def refusal_proof(flash, broker):
    """The same image without PSRAM announces no `python`: it refuses Scarf Hare naming it and lists no store app. @req PLG-103 @req PLG-107"""
    panel = Panel(flash, psram=False)
    asked_before = sum("apps.json" in line for line in store_requests())
    try:
        check(panel.wait(r"@@READY", 300) is not None, "the image boots without PSRAM")
        check(any("`python` is not announced" in line for line in panel.log), "and says `python` is not announced")
        if not broker:
            try:
                refusal = push_scarf(lambda reply: "needs the capability 'python'" in reply)
            except SystemExit as stopped:   # espsim.panel_ident() exits when the panel never named its id
                refusal = str(stopped)
            check(refusal is None, f"a panel without `python` refuses Scarf Hare naming the capability ({refusal or 'refused'})")
        widgets = open_plugin_manager(panel, listed=False)
        check(any('"name":"pm_reload"' in line for line in widgets), "and its plugin manager is drawn")
        check(not any('"name":"pm_get_' in line for line in widgets), "and lists no store app")
        check(sum("apps.json" in line for line in store_requests()) == asked_before, "and never asks the store for apps.json")
    finally:
        panel.stop()
        Path("/tmp/qemu_python_nopsram.log").write_text("\n".join(panel.log) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--seconds", type=float, default=12, help="how long Scarf Hare is tapped")
    parser.add_argument("--cycles", type=int, default=0, help="only open and close the Sonos app this many times")
    parser.add_argument("--apps", action="store_true", help="only every shipped app opened, tapped and closed, in both stored forms")
    parser.add_argument("--faults", action="store_true", help="only the failed-check proofs (PLG-136), on their own boots")
    parser.add_argument("--stall", nargs="?", const="all", choices=["all", *STALLS],
                        help="only the proof that one long built-in call does not freeze the screen (PLG-140; PANEL_CRASH_TEST=1 image)")
    parser.add_argument("--redraw", action="store_true", help="only the proof that a tap on a handler that redraws still arrives (SEC-28)")
    arguments = parser.parse_args()
    if not arguments.no_build:
        build()
    flash = merged()
    if arguments.faults:
        wrapper_in_iram()
        repetition_checked()
        fault_proofs(flash)
        print(f"qemu_python --faults: {len(fails)} failed (console in /tmp/qemu_python_faults.log)")
        return 1 if fails else 0
    if arguments.stall:
        stall_proofs(flash, None if arguments.stall == "all" else arguments.stall)
        print(f"qemu_python --stall: {len(fails)} failed (consoles in /tmp/qemu_python_stall_*.log)")
        return 1 if fails else 0
    if arguments.redraw:
        own_boot(flash, redraw_proof, "/tmp/qemu_python_redraw.log")
        print(f"qemu_python --redraw: {len(fails)} failed (console in /tmp/qemu_python_redraw.log)")
        return 1 if fails else 0
    broker = mqtt_env_missing()
    server, app_file = serve_store()
    try:
        if arguments.cycles:
            own_boot(flash, lambda panel: cycles_proof(panel, arguments.cycles), "/tmp/qemu_python.log")
        elif arguments.apps:
            own_boot(flash, apps_proof, "/tmp/qemu_python_apps.log")
        else:
            psram_proofs(flash, broker, app_file, arguments.seconds)
            refusal_proof(flash, broker)
            own_boot(merged(), sonos_proof, "/tmp/qemu_python_sonos.log")   # the guest clock skips idle: a used panel is dim or restarted
    finally:
        server.kill()   # also when a proof exits, or the next run finds the port taken
    print(f"qemu_python: {len(fails)} failed (console in /tmp/qemu_python.log)")
    return 1 if fails else 0


def own_boot(flash, proof, console):
    """The PSRAM boot and `proof` alone, its console kept in `console`."""
    panel = Panel(flash)
    try:
        check(panel.wait(r"@@READY", 300) is not None, "the esp32s3 image boots to @@READY under QEMU")
        proof(panel)
        check(not [line for line in panel.log if "Guru Meditation" in line or "abort()" in line], "no panic")
    finally:
        panel.stop()
        Path(console).write_text("\n".join(panel.log) + "\n")


def psram_proofs(flash, broker, app_file, seconds):
    """Every proof on the PSRAM boot, its console kept in /tmp/qemu_python.log."""
    panel = Panel(flash)
    try:
        check(panel.wait(r"@@READY", 300) is not None, "the esp32s3 image boots to @@READY under QEMU")
        check(any("python: up" in line for line in panel.log), "python came up from PSRAM at boot")
        counter_proof(panel)
        design_proof(panel)
        json_proof(panel)
        nesting_proof(panel)
        redraw_proof(panel)
        store_proof(panel, app_file, seconds)
        former_proof(panel, app_file, seconds)
        if broker:
            print(f"  skip  the plugin path: {broker}")
        else:
            install_proof(panel, seconds)
        errors = [line for line in panel.log if "Guru Meditation" in line or "abort()" in line]
        check(not errors, "no panic")
        check(any('"name":"sys_gesture_handle"' in line for line in panel.log), "the gesture layer inflates from the screen bundle (FMT-31)")
        check(not any("document did not load" in line for line in panel.log), "every screen the run opened loaded (FMT-31)")
    finally:
        panel.stop()
        Path("/tmp/qemu_python.log").write_text("\n".join(panel.log) + "\n")


if __name__ == "__main__":
    sys.exit(main())
