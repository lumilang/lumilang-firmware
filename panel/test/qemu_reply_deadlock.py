#!/usr/bin/env python3
"""Verbs over mqtt-link while every other task prints: the panel never wedges, and only replies to a command that
came over the broker reach up/ctrl (display-fleet#3330).

Three loads at once, for --minutes: commands over the broker, sync and deferred (MEM, TREE, HEALTH, INFO) with a
net-scan DISCOVER every few, which runs inside esp-mqtt's event handler for seconds; ALIVE and SCOPE over the UART,
which print on the console task; and the panel's own 30 s health log on the LVGL task. Before that, the two triggers
seen in the field: a DISCOVER long enough to span the health log, and bursts of a deferred verb (TREE, HEALTH)
followed at once by more lines. A wedge is judged on all three tasks: a broker command unanswered, a UART ALIVE
unanswered, and no health line in 75 s. Every reply line on up/ctrl must also be whole: one task's fragment joined to
another's is the same fault arriving quietly.

Full lab only (a NIC; the broker is this process, reached as 10.0.2.2):

    python3 panel/test/qemu_reply_deadlock.py [--no-build] [--minutes N] [--gdb] [--phase issue|burst|stress]

`--gdb` boots QEMU with its gdbstub and, on a wedge, prints who holds and who waits on esp-mqtt's API lock and on
stdout's lock.

@req LAB-13
"""
import argparse
import os
import random
import re
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from qemu_mqtt_id import ROOT, build  # noqa: E402  - and panel/tools on the path
import espsim  # noqa: E402
from mqtt_recorder import Recorder  # noqa: E402
from qemu_setup_door import check, fails, sim  # noqa: E402

PORT = 18833
SET = ["net-scan", "mqtt-link"]
HEALTH = r"ctrl: \{\"version\""   # the 30 s health line, printed on the LVGL task
SCOPE = "SCOPE SET lab-e2e {} 1883,22,8080"
BROKER_VERBS = [("MEM", "@@MEM"), ("TREE", "@@TREE_END"), ("HEALTH", "@@HEALTH"), ("INFO", "@@INFO")]
DEBUGGER_SCRIPT = ROOT / "panel" / "test" / "qemu_reply_deadlock.gdb"
DISCOVER_WAIT = 600.0   # a /27 took 35 s in QEMU, its last reply out with its last connect (#3342)
REBOOT = "ESP-ROM:"   # TREE takes control (DEV-41), so each is followed by FOLLOW RELEASE or the panel restarts


class Panel:
    """The panel's two ends: the broker's dn/ctrl and up/ctrl, and the UART."""

    def __init__(self, recorder):
        self.recorder = recorder
        self.down = self.up = None
        self.sequence = 0

    def linked(self, timeout):
        deadline = time.time() + timeout
        while time.time() < deadline:
            with self.recorder.lock:
                down = [topic for _, topic in self.recorder.subscribers if topic.endswith("/dn/ctrl")]
            if down:
                self.down, self.up = down[0], down[0][:-len("dn/ctrl")] + "up/ctrl"
                return True
            time.sleep(1)
        return False

    def send(self, line):
        return self.recorder.deliver(self.down, line.encode())

    def replies(self, since):
        return [line.decode("utf8", "replace") for line in said(self.recorder, self.up, since)]

    def ask(self, verb, answer, timeout):
        """Send `#tag verb` over the broker; True once `answer` comes back on up/ctrl."""
        self.sequence += 1
        since = len(self.recorder.messages)
        if not self.send(f"#m{self.sequence} {verb}"):
            return False
        deadline = time.time() + timeout
        while time.time() < deadline:
            if any(line.startswith(answer) for line in self.replies(since)):
                if verb == "TREE":
                    self.send("FOLLOW RELEASE")
                return True
            time.sleep(0.25)
        return False


def said(recorder, topic, since=0):
    """The payloads published on `topic`, from the `since`-th publish of any topic on."""
    with recorder.lock:
        return [payload for seen, payload in recorder.messages[since:] if seen == topic]


def health_lines(since):
    return len(re.findall(HEALTH, espsim.log_since(since)))


def wedged(panel, minutes_left=None):
    """Which of the three tasks no longer answers: [] for none."""
    stuck = []
    off = espsim.log_size()
    espsim.send("ALIVE")
    if not espsim.wait_for(r"@@HERE", off, 20.0):
        stuck.append("console (UART ALIVE unanswered for 20 s)")
    if not panel.ask("ALIVE", "@@HERE", 60.0):
        stuck.append("mqtt task (broker ALIVE unanswered for 60 s)")
    if not espsim.wait_for(HEALTH, off, 75.0):
        stuck.append("LVGL task (no health line for 75 s)")
    return stuck


def lock_report(name):
    elf = next((ROOT / "panel" / "sets" / "esp32c3" / name / "build").glob("*.elf"), None)
    result = subprocess.run(["riscv32-esp-elf-gdb", "-q", "-batch", "-x", str(DEBUGGER_SCRIPT), str(elf)],
                            capture_output=True, text=True, timeout=120)
    print(result.stdout[-6000:], result.stderr[-2000:])
    if result.returncode:
        print(f"  gdb exited {result.returncode}: the lock report above is incomplete")


def the_issue(panel):
    """A DISCOVER of a /27 lasts longer than the 30 s between health lines, so the two always overlap; its reply lines
    reach up/ctrl exactly as the UART printed them (display-fleet#3342)."""
    check(panel.ask(SCOPE.format("10.0.2.0/27"), "@@SCOPE", 60.0), "SCOPE SET over the broker is answered")
    off = espsim.log_size()
    since = len(panel.recorder.messages)
    began = time.time()
    answered = panel.ask("DISCOVER", "@@DISCOVERED", DISCOVER_WAIT)
    spanned = health_lines(off)
    check(answered, f"a DISCOVER spanning {spanned} health line(s) is answered over the broker "
                    f"({time.time() - began:.0f} s)")
    printed = [line for line in espsim.log_since(off).splitlines() if line.startswith("@@")]
    carried = panel.replies(since)
    check(carried == printed, f"up/ctrl carried the DISCOVER's lines as the UART printed them, once each and in order "
                              f"({len(carried)} for {len(printed)}, {time.time() - began:.0f} s)")
    return answered


def burst(panel, rounds=10):
    """TREE and HEALTH answer on the LVGL task while esp-mqtt's task is already handling the lines sent behind them."""
    want = {"@@TREE_END": 1, "@@HEALTH": 1, "@@MEM": 1, "@@HERE": 3}
    for round_index in range(rounds):
        since = len(panel.recorder.messages)
        for verb in ("TREE", "HEALTH", "MEM", "ALIVE", "ALIVE", "ALIVE"):
            panel.sequence += 1
            panel.send(f"#b{panel.sequence} {verb}")
        panel.send("FOLLOW RELEASE")
        deadline = time.time() + 180
        while time.time() < deadline:
            lines = panel.replies(since)
            if all(sum(line.startswith(answer) for line in lines) >= count for answer, count in want.items()):
                break
            time.sleep(0.5)
        else:
            got = {answer: sum(line.startswith(answer) for line in lines) for answer in want}
            check(False, f"burst {round_index + 1}: TREE, HEALTH, MEM and three ALIVE sent at once are all answered ({got})")
            return False
    check(True, f"{rounds} bursts of TREE, HEALTH, MEM and three ALIVE sent at once are all answered")
    return True


def stress(panel, minutes):
    stop = time.time() + minutes * 60
    tally = {"broker": 0, "broker_missed": 0, "discover": 0, "uart": 0, "uart_missed": 0, "slowest_s": 0}
    leaked = []
    since = len(panel.recorder.messages)
    lock = threading.Lock()

    def uart():
        while time.time() < stop:
            verb, answer = random.choice([("ALIVE", r"@@HERE"), ("SCOPE", r"@@SCOPE")])
            off = espsim.log_size()
            espsim.send(verb)
            ok = espsim.wait_for(answer, off, 30.0)
            with lock:
                tally["uart" if ok else "uart_missed"] += 1
            time.sleep(random.uniform(0.05, 0.4))

    start = espsim.log_size()
    console = threading.Thread(target=uart, daemon=True)
    console.start()
    check(panel.ask(SCOPE.format("10.0.2.0/28"), "@@SCOPE", 60.0), "the stress scope is declared")
    since = len(panel.recorder.messages)   # SCOPE answers from here on came from the UART
    turn = 0
    while time.time() < stop:
        turn += 1
        asked = time.time()
        if turn % 6 == 0:
            ok = panel.ask("DISCOVER", "@@DISCOVERED", DISCOVER_WAIT)
            tally["discover"] += 1
        else:
            verb, answer = random.choice(BROKER_VERBS)
            ok = panel.ask(verb, answer, 120.0)
        tally["broker" if ok else "broker_missed"] += 1
        tally["slowest_s"] = max(tally["slowest_s"], round(time.time() - asked))
        if REBOOT in espsim.log_since(start):
            return tally, leaked, ["the panel restarted during the stress"]
        if not ok:
            stuck = wedged(panel)
            if stuck:
                return tally, leaked, stuck
    console.join(60)
    leaked = [line for line in panel.replies(since) if line.startswith(("@@HERE", "@@SCOPE"))]
    return tally, leaked, wedged(panel)


def run_phases(panel, phases, minutes):
    """The tasks that no longer answer after the phases asked for: [] for none."""
    if fails:
        return []
    if "issue" in phases and not the_issue(panel) or "burst" in phases and not burst(panel):
        return wedged(panel)
    if "stress" not in phases:
        return []
    tally, leaked, stuck = stress(panel, minutes)
    print(f"  stress: {tally}")
    check(not tally["broker_missed"] and not tally["uart_missed"], "every command on both ends was answered")
    check(not leaked, f"no UART reply reached up/ctrl ({len(leaked)}: {leaked[:3]})")
    return stuck


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--name", default="replydeadlock")
    parser.add_argument("--minutes", type=float, default=15)
    parser.add_argument("--gdb", action="store_true", help="gdbstub on :1234, and a lock report on a wedge")
    parser.add_argument("--phase", choices=["issue", "burst", "stress"], action="append",
                        help="run only these (default: all three, in this order)")
    args = parser.parse_args()
    recorder = Recorder(PORT)
    recorder.start()
    if not args.no_build:
        build(args.name, PORT, SET)
    if args.gdb:
        os.environ["SIM_QEMU_ARGS"] = (os.environ.get("SIM_QEMU_ARGS", "") + " -s").strip()
    sim("stop")
    sim("start")
    sim("wait-boot", "--timeout", "180")
    panel = Panel(recorder)
    check(panel.linked(240), "the panel subscribed to its dn/ctrl")
    stuck = run_phases(panel, args.phase or ["issue", "burst", "stress"], args.minutes)
    torn = [line for line in said(recorder, panel.up) if b"@@" in line[2:]]
    check(not torn, f"no reply line reached up/ctrl joined with another task's ({len(torn)}: {torn[:2]})")
    check(not stuck, f"no task wedged ({'; '.join(stuck) or 'all three answer'})")
    if stuck and args.gdb:
        lock_report(args.name)
    if not stuck:
        sim("stop")
    recorder.stop()
    print(f"qemu_reply_deadlock: {len(fails)} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
