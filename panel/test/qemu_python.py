#!/usr/bin/env python3
"""A document's script runs on QEMU esp32s3 with quad PSRAM: every() moves a bound label, then Flappy plays.

    python3 panel/test/qemu_python.py [--no-build] [--seconds 20]

espsim boots only the esp32c3, which has no PSRAM and so no `python`; this builds the launcher and lumilang-remote
for esp32s3 with PANEL_SIM=1 (the QEMU backend and LUMILANG verb) and PANEL_PSRAM=quad, boots it under
qemu-system-xtensa with -m 8M and an SDL dummy display (a refreshing framebuffer, no pixels), and drives the
console. Proves: `python` comes up from PSRAM; a script's every() changes a label the widget tree dump shows;
an over-budget handler is stopped and the screen keeps answering; Flappy (plugin/caps/cap_python/flappy.py)
runs with taps and its handler cost is read from the stop line. Under -icount shift=3 a microsecond is 125
instructions, so the cost is an instruction count; a board's time is not measured here.

@req PLG-102
"""
import argparse
import json
import os
import queue
import re
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "test"))
sys.path.insert(0, str(ROOT / "plugin" / "caps" / "cap_python"))
from test_blend_pie import qemu_bin, sh  # noqa: E402  - the QEMU esp32s3 harness
import flappy  # noqa: E402

SET = "pysim"
BUILD = ROOT / "panel" / "sets" / "esp32s3" / SET / "build"
fails = []

COUNTER = {
    "lumilang": 1, "id": "pycount",
    "script": "n = 0\ndef tick():\n    global n\n    n += 1\n    lumilang.set(word='tick ' + str(n))\nlumilang.every(100, tick)\n"
              "def spin():\n    while True:\n        pass\nlumilang.on('spin', spin)\n",
    "root": {"type": "col", "id": "root", "width": "fill", "height": "fill", "on": {"tap": "spin"},
             "children": [{"type": "label", "id": "count", "text": {"$": "word"}}]},
}


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    if not ok:
        fails.append(what)


class Panel:
    """qemu-system-xtensa -M esp32s3 on the merged flash, its console as lines."""

    def __init__(self, flash):
        env = dict(os.environ, SDL_VIDEODRIVER="dummy")
        self.process = subprocess.Popen(
            [qemu_bin(), "-M", "esp32s3", "-m", "8M", "-icount", "shift=3,sleep=off", "-display", "sdl", "-serial", "stdio",
             "-drive", f"file={flash},if=mtd,format=raw"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, text=True, bufsize=1)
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
        self.wait(r"^@@TREE_END|^@@ENDTREE|^@@W_END", 30)
        return [line for line in self.log[start:] if line.startswith("@@W")]

    def push(self, doc):
        self.send("LUMILANG " + json.dumps(doc, separators=(",", ":")))
        return self.wait(r"@@LUMILANG ", 60)

    def stop(self):
        self.process.kill()


def build():
    env = dict(os.environ, PANEL_SIM="1", PANEL_PSRAM="quad")
    subprocess.run([sys.executable, str(ROOT / "plugin/plugc.py"), "--target", "esp32s3", "build", "launcher",
                    "lumilang-remote", "--name", SET], env=env, check=True)


def merged():
    out = BUILD / "flash16.bin"
    made = sh(f"cd {BUILD} && esptool.py --chip esp32s3 merge_bin --fill-flash-size 16MB -o {out} @flash_args",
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
    check(panel.push(COUNTER) is not None, "a document with a script goes up")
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


def flappy_proof(panel, seconds):
    """Flappy plays with a tap every 3 s; replacing it prints its handler cost, before @@LUMILANG."""
    check(panel.push(flappy.document(320, 240)) is not None, "Flappy goes up")
    seen = set()
    began = time.monotonic()
    while time.monotonic() - began < seconds:
        panel.drain(1)
        if int(time.monotonic() - began) % 3 == 0:
            panel.send("TAP 160 120")
        seen.add(label_text(panel.tree(), "score"))
    check(len(seen) > 1 or any("flappy_score" in line for line in panel.log),
          f"Flappy plays: score labels seen {sorted(map(str, seen))}")
    before = len(panel.log)
    panel.push(COUNTER)
    pattern = r"python: stopped after \d+ handler calls"
    cost = next((line for line in panel.log[before:] if re.search(pattern, line)), None) or panel.wait(pattern, 30)
    print(f"  flappy: {cost}")
    check(cost is not None, "Flappy's handler cost is reported when it stops")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--seconds", type=float, default=20, help="how long Flappy plays")
    arguments = parser.parse_args()
    if not arguments.no_build:
        build()
    panel = Panel(merged())
    try:
        check(panel.wait(r"@@READY", 300) is not None, "the esp32s3 image boots to @@READY under QEMU")
        check(any("python: up" in line for line in panel.log), "python came up from PSRAM at boot")
        counter_proof(panel)
        flappy_proof(panel, arguments.seconds)
        errors = [line for line in panel.log if "Guru Meditation" in line or "abort()" in line]
        check(not errors, "no panic")
    finally:
        panel.stop()
        Path("/tmp/qemu_python.log").write_text("\n".join(panel.log) + "\n")
    print(f"qemu_python: {len(fails)} failed (console in /tmp/qemu_python.log)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
