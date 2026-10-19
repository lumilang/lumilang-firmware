#!/usr/bin/env python3
"""A document's script, and a Python app pushed as a plugin, on QEMU esp32s3 with quad PSRAM.

    python3 panel/test/qemu_python.py [--no-build] [--seconds 12]

espsim boots only the esp32c3, which has no PSRAM and so no `python`; this builds the launcher, lumilang-remote and
mqtt-link for esp32s3 with PANEL_SIM=1 (the QEMU backend and LUMILANG verb), PANEL_PSRAM=quad, the OpenCores NIC and
the plugin receiver (PANEL_MQTT_PLUG), boots it under qemu-system-xtensa with -m 8M and an SDL dummy display, and
drives the console. Proves (PLG-102): `python` comes up from PSRAM; every() moves a label in the widget tree dump;
an over-budget handler is stopped and the panel answers. Proves (PLG-103), in a full lab with a broker: Flappy
(plugin/plugins/flappy) pushed over dn/plug gets a home-screen tile, opens on python-host, and a tap moves its score
label; its handler cost is read from the stop line. Then the same image boots without PSRAM, announces no `python`,
and refuses the push naming it. Under -icount shift=3 a microsecond is 125 instructions; a board's time is not
measured here.

@req PLG-102 @req PLG-103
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
sys.path.insert(0, str(ROOT / "plugin" / "test"))
sys.path.insert(0, str(ROOT / "plugin"))
from test_blend_pie import qemu_bin, sh  # noqa: E402  - the QEMU esp32s3 harness
from test_qemu import mqtt_env_missing, mqtt_push  # noqa: E402  - the plugin push, as the stored-app case drives it
import plugc  # noqa: E402
sys.path.insert(0, str(ROOT / "panel" / "tools"))
import espsim  # noqa: E402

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

    def __init__(self, flash, psram=True):
        env = dict(os.environ, SDL_VIDEODRIVER="dummy")
        self.process = subprocess.Popen(
            [qemu_bin(), "-M", "esp32s3", *(["-m", "8M"] if psram else []), "-icount", "shift=3,sleep=off",
             "-display", "sdl", "-serial", "stdio", "-nic", "user,model=open_eth",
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
    env = dict(os.environ, PANEL_SIM="1", PANEL_PSRAM="quad", PLUG_LINK="openeth", PANEL_MQTT_OTA="1",
               PANEL_MQTT_PLUG="1")
    subprocess.run([sys.executable, str(ROOT / "plugin/plugc.py"), "--target", "esp32s3", "build", "launcher",
                    "lumilang-remote", "mqtt-link", "--name", SET], env=env, check=True)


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


def node_centre(widgets, node_id):
    for line in widgets:
        if f'"name":"{node_id}"' in line:
            found = re.search(r'"cx":(-?\d+),"cy":(-?\d+)', line)
            return (int(found[1]), int(found[2])) if found else None
    return None


def push_flappy(done):
    """Flappy's bytes over dn/plug as a python app; the reply `done` accepts, or why not."""
    extra = {"kind": "python", "caps": ["python"]}
    return mqtt_push(espsim.panel_ident(), plugc.python_app_bytes("flappy"), "flappy",
                     timeout=120, done=done, extra=extra)


def install_proof(panel, seconds):
    """Flappy pushed, its tile on the home screen, opened, tapped: the score label moves. @req PLG-103"""
    err = push_flappy(lambda reply: "not part of this image's linked set" in reply)
    check(err is None, f"Flappy is pushed into the panel's plugin storage ({err or 'stored'})")
    panel.send("NEXTAPP")   # leave and come home: the launcher reads storage when it is drawn
    panel.drain(2)
    panel.send("SWIPE 160 239 160 140 200")
    panel.drain(3)
    widgets = panel.tree()
    tile = node_centre(widgets, "open_flappy")
    check(tile is not None, "the home screen has a Flappy tile")
    if tile is None:
        return
    panel.send(f"TAP {tile[0]} {tile[1]}")
    opened = panel.wait(r'@@OPEN \{"id":"flappy"', 30)
    print(f"  open: {opened}")
    check(opened is not None and '"host":"python-host"' in opened, "the tile opens Flappy on python-host")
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
    panel.send("SWIPE 160 239 160 140 200")   # leaving Flappy stops its script and prints its handler cost
    pattern = r"python: stopped after \d+ handler calls"
    cost = panel.wait(pattern, 30) or next((line for line in panel.log[before:] if re.search(pattern, line)), None)
    print(f"  flappy: {cost}")
    check(cost is not None, "Flappy's handler cost is reported when it stops")


def refusal_proof(flash):
    """The same image without PSRAM announces no `python`, and refuses Flappy naming it. @req PLG-103"""
    panel = Panel(flash, psram=False)
    try:
        check(panel.wait(r"@@READY", 300) is not None, "the image boots without PSRAM")
        check(any("`python` is not announced" in line for line in panel.log), "and says `python` is not announced")
        err = push_flappy(lambda reply: "needs the capability 'python'" in reply)
        check(err is None, f"a panel without `python` refuses Flappy naming the capability ({err or 'refused'})")
    finally:
        panel.stop()
        Path("/tmp/qemu_python_nopsram.log").write_text("\n".join(panel.log) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--seconds", type=float, default=12, help="how long Flappy is tapped")
    arguments = parser.parse_args()
    if not arguments.no_build:
        build()
    flash = merged()
    broker = mqtt_env_missing()
    panel = Panel(flash)
    try:
        check(panel.wait(r"@@READY", 300) is not None, "the esp32s3 image boots to @@READY under QEMU")
        check(any("python: up" in line for line in panel.log), "python came up from PSRAM at boot")
        counter_proof(panel)
        if broker:
            print(f"  skip  the plugin path: {broker}")
        else:
            install_proof(panel, arguments.seconds)
        errors = [line for line in panel.log if "Guru Meditation" in line or "abort()" in line]
        check(not errors, "no panic")
    finally:
        panel.stop()
        Path("/tmp/qemu_python.log").write_text("\n".join(panel.log) + "\n")
    if not broker:
        refusal_proof(flash)
    print(f"qemu_python: {len(fails)} failed (console in /tmp/qemu_python.log)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
