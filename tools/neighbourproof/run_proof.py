#!/usr/bin/env python3
"""run_proof - the QEMU esp32c3 proof of the `neighbours` capability (NET-8), in a full lab.

Builds the debug image (neighbours_proof.c through PANEL_DEBUG_MODULES, wrap/ through PLUG_DEBUG_COMPONENTS; no release
build names either), boots it against SLIRP and reads its `@@NBPROOF` lines, one mode a boot:

  full      a /24 sweep with port checks: exactly 10.0.2.2 and 10.0.2.3 answer; the sink listeners here and the services
            `labctl grow --bridge` put on the pod's loopback show as open ports of 10.0.2.2, none of 10.0.2.3; the
            listeners saw each connection close with zero bytes; every etharp call was made in the TCP/IP task.
  deadline  every port check takes 2.5 s (a stack that ignores its timeout): the sweep ends `deadline` at 60 s.
  stop      the owner stops it 5 s in, during the ARP phase: it ends `stopped` within 1 s.

    python3 tools/neighbourproof/run_proof.py [full|deadline|stop ...] [--bridged 8080,8123]

Needs a full lab (an emulated NIC). @req NET-8
"""
import argparse
import os
import re
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SINK_PORTS = (631, 9100)   # listeners in this process, on the pod's loopback: 10.0.2.2 for the guest
BOOT_LIMIT_SECONDS = 180
MODES = ["full", "deadline", "stop"]


class Sink:
    """Accepts on SINK_PORTS and records, per connection, the bytes it got before the peer closed."""

    def __init__(self):
        self.closed = []   # (port, bytes)
        self.listeners = []
        for port in SINK_PORTS:
            listener = socket.socket()
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            listener.bind(("127.0.0.1", port))
            listener.listen(16)
            self.listeners.append(listener)
            threading.Thread(target=self.accept, args=(listener, port), daemon=True).start()

    def accept(self, listener, port):
        while True:
            try:
                connection, _ = listener.accept()
            except OSError:
                return
            threading.Thread(target=self.read, args=(connection, port), daemon=True).start()

    def read(self, connection, port):
        got = 0
        try:
            while True:
                data = connection.recv(4096)
                if not data:
                    break
                got += len(data)
        except OSError:   # a reset ends the connection too: what it carried is still counted
            pass
        connection.close()
        self.closed.append((port, got))


def run(*argv, environment=None, check=True):
    return subprocess.run(argv, cwd=ROOT, env=environment, capture_output=True, text=True, check=check)


def boot(mode: str, name: str) -> list:
    """The image for `mode`, booted, and its @@NBPROOF lines once it says done."""
    environment = dict(os.environ, PLUG_LINK="openeth", NEIGHBOURS_PROOF_MODE=mode,
               PANEL_DEBUG_MODULES="tools/neighbourproof/neighbours_proof.c",
               PLUG_DEBUG_COMPONENTS="tools/neighbourproof/wrap:plugin/caps/cap_neighbours")
    environment.pop("PANEL_OTA_KEY", None)
    built = run("espsim", "build", "net-scan", "--name", name, environment=environment, check=False)
    if built.returncode:
        sys.exit(f"build {mode}: {built.stdout[-600:]}{built.stderr[-600:]}")
    run("espsim", "stop", check=False)
    run("espsim", "start", environment=environment)
    deadline = time.time() + BOOT_LIMIT_SECONDS
    lines = []
    while time.time() < deadline:
        time.sleep(5)
        lines = run("espsim", "logs", "-n", "800", "--grep", "NBPROOF", check=False).stdout.splitlines()
        if any("NBPROOF done" in line for line in lines):
            break
    run("espsim", "stop", check=False)
    return lines


def field(lines: list, start: str) -> str:
    return next((line for line in lines if f"@@NBPROOF {start}" in line), "")


def number(line: str, key: str) -> int:
    found = re.search(rf"\b{key}=(\d+)", line)
    return int(found.group(1)) if found else -1


def hosts_of(lines: list) -> dict:
    found = {}
    for line in lines:
        host = re.search(r"@@NBPROOF host (\S+) open=\[([\d,]*)\] checked=(\d)", line)
        if host:
            found[host.group(1)] = ({int(port) for port in host.group(2).split(",") if port}, host.group(3) == "1")
    return found


def verify_hosts(lines: list, sink: Sink, bridged: set) -> list:
    bad = []
    found = hosts_of(lines)
    if set(found) != {"10.0.2.2", "10.0.2.3"}:
        bad.append(f"hosts {sorted(found)}, not exactly 10.0.2.2 and 10.0.2.3")
    expected = set(SINK_PORTS) | bridged
    gateway = found.get("10.0.2.2", (set(), False))[0]
    if not expected <= gateway:
        bad.append(f"10.0.2.2's open ports {sorted(gateway)} lack {sorted(expected - gateway)}")
    if found.get("10.0.2.3", (set(), False))[0]:
        bad.append("10.0.2.3 shows an open port")
    if {port for port, _ in sink.closed} != set(SINK_PORTS) or len(sink.closed) != len(SINK_PORTS) or any(got for _, got in sink.closed):
        bad.append(f"the listeners saw {sink.closed}: one connection a port, zero bytes")
    return bad


def verify_full(lines: list, end: str, sink: Sink, bridged: set) -> list:
    bad = verify_hosts(lines, sink, bridged)
    if "end=done" not in end or number(end, "asked") != 253 or number(end, "dropped") != 0:
        bad.append(f"the sweep did not end done over 253 addresses: {end}")
    if not 25000 <= number(end, "elapsed_ms") <= 50000:
        bad.append(f"a /24 took {number(end, 'elapsed_ms')} ms, expected 25-50 s")
    counted = re.search(r'\("[^"]*"\) (\d+), anywhere else (\d+)', field(lines, "etharp calls"))
    if not counted or int(counted.group(1)) < 506 or int(counted.group(2)):
        bad.append(f"etharp calls were not all made in the TCP/IP task: {field(lines, 'etharp calls')}")
    if "a second sweep: cooldown; another owner reads: denied" not in field(lines, "a second sweep"):
        bad.append("the second sweep or another owner's read was not refused")
    return bad


def verify_deadline(end: str) -> list:
    bad = []
    if "end=deadline" not in end or not 60000 <= number(end, "elapsed_ms") <= 67000:
        bad.append(f"the sweep did not end by its deadline at 60 s: {end}")
    if number(end, "asked") != number(end, "total") or number(end, "ports_unchecked") < 1:
        bad.append(f"it should have asked everything and left hosts unchecked: {end}")
    return bad


def verify_stop(lines: list, end: str) -> list:
    stopped = re.search(r"stopped (\d+) ms after the stop", field(lines, "stopped"))
    if "end=stopped" in end and stopped and int(stopped.group(1)) <= 1000:
        return []
    return [f"the sweep did not end stopped within 1 s of the stop: {end}"]


def verify(mode: str, lines: list, sink: Sink, bridged: set) -> list:
    """What the run must show; the failures, as sentences."""
    end = field(lines, "end ")
    if not end:
        return [f"{mode}: no end line in {len(lines)} proof lines"]
    if mode == "full":
        return verify_full(lines, end, sink, bridged)
    return verify_deadline(end) if mode == "deadline" else verify_stop(lines, end)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("modes", nargs="*", help="full, deadline, stop; all three when none is named")
    parser.add_argument("--bridged", default="", help="ports `labctl grow --bridge` put on the pod's loopback, comma separated")
    arguments = parser.parse_args()
    unknown = [mode for mode in arguments.modes if mode not in MODES]
    if unknown:
        parser.error(f"modes are {', '.join(MODES)}, not {unknown}")
    bridged = {int(port) for port in arguments.bridged.split(",") if port}
    failed = False
    sink = Sink()
    for mode in arguments.modes or MODES:
        sink.closed.clear()
        lines = boot(mode, f"nbproof-{mode}")
        problems = verify(mode, lines, sink, bridged)
        print(f"== {mode}: {'FAIL' if problems else 'ok'}")
        for line in lines:
            print("  " + line.split("@@", 1)[-1])
        for problem in problems:
            print(f"  FAIL  {problem}")
        failed = failed or bool(problems)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
