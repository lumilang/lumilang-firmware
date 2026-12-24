#!/usr/bin/env python3
"""The bench timeline and its silence watch against the QEMU esp32s3 panel: what the timeline costs, and a board that is stopped and one restarted by a planted fault.

    python3 panel/test/qemu_bench_timeline.py [--no-build] [--work DIR] [--blocks 5] [--passes 3]

One PANEL_SIM build (launcher, mqtt-link, the OpenCores NIC, PANEL_CRASH_TEST, health every 2 s) dials a routing broker (mqtt_router.py, a process of its own) at 10.0.2.2. Proves:
the same ALIVE/HEALTH/MEM/INFO sequence, alternating blocks with and without a timeline in one boot, answers with a median latency that differs by less than
the spread of the blocks without; the timeline of a board stopped mid-run names its last command, the silence and that it did not return; the timeline of a
board restarted by CRASH abort names the silence, the reset reason, the uptime and the crash record (the `fault` of its health report). Under -icount a microsecond is 125
instructions: the latencies are the emulator's, not a board's. The bench's own FRAME verb is a private module: this sequence stands in for it.
Prints the image's sha256 so a build of main can be compared. @req MEA-19
"""
import argparse
import contextlib
import hashlib
import io
import json
import os
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "panel" / "test"), str(ROOT / "tools"), str(ROOT / "plugin")]
from qemu_python import Panel, merged  # noqa: E402
import benchtimeline  # noqa: E402
import framebench  # noqa: E402
import otaflash  # noqa: E402

PORT = 18841
SET = "benchtl"
BUILD = ROOT / "panel" / "sets" / "esp32s3" / SET / "build"
SEQUENCE = ("ALIVE", "HEALTH", "MEM", "INFO")
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


def build():
    uri = f"mqtt://10.0.2.2:{PORT}"
    environment = {key: value for key, value in os.environ.items() if not key.endswith(("MQTT_CA", "MQTT_LINK_CA", "MQTT_CN", "MQTT_LINK_CN", "BUILD_WINS"))}
    environment.update(PANEL_SIM="1", PANEL_PSRAM="quad", PLUG_LINK="openeth", PANEL_CRASH_TEST="1", MQTT_LINK_HEALTH_S="2", MQTT_LINK_URI=uri,
                       MQTT_LINK_ID="admin", MQTT_LINK_PASS="router", PANEL_SIM_BROKER="1", PANEL_MQTT_URI=uri, PANEL_MQTT_USER="admin", PANEL_MQTT_PASS="router")
    subprocess.run([sys.executable, str(ROOT / "plugin" / "plugc.py"), "--target", "esp32s3", "build", "launcher", "mqtt-link", "--name", SET],
                   env=environment, check=True)


def board_id(seconds=240):
    """The id the board dials under (its ident key is made on its first boot): the first health topic the router shows."""
    connection = otaflash.Conn("127.0.0.1", PORT, "admin", "router", "benchtl-find-%d" % os.getpid())
    connection.subscribe("disp/+/up/health")
    end = time.time() + seconds
    try:
        while time.time() < end:
            for topic, _ in connection.pump(0.5):
                return topic.split("/")[1]
    finally:
        connection.close()
    return None


def block(device, path, passes):
    """One block of the sequence, back to back as a bench sends it: each answer's latency in ms, measured by the asker."""
    bench = framebench.Board(device, path)
    latencies = []
    for _ in range(passes):
        for verb in SEQUENCE:
            began = time.time()
            if bench.ask(verb, "@@", 20):
                latencies.append((time.time() - began) * 1000.0)
    bench.finish()
    return latencies


def cost(device, work, blocks, passes):
    print("1. what the timeline costs: alternating blocks, one boot", flush=True)
    arms = {"without": [], "with": []}
    for index in range(2 * blocks):
        arm = "with" if index % 2 else "without"
        arms[arm].append(block(device, str(work / f"cost-{index}" / "timeline.jsonl") if arm == "with" else None, passes))
    figures = {}
    for arm, rows in arms.items():
        medians = [statistics.median(row) for row in rows]
        figures[arm] = (statistics.median(medians), max(medians) - min(medians), sum(len(row) for row in rows))
        print(f"  {arm:>7}: median of each block's answers {', '.join(f'{value:.1f}' for value in medians)} ms; median of the blocks {figures[arm][0]:.1f} ms, "
              f"spread of the blocks (max - min) {figures[arm][1]:.1f} ms, {figures[arm][2]} answers", flush=True)
    difference = figures["with"][0] - figures["without"][0]
    print(f"  with - without: {difference:+.1f} ms of {figures['without'][0]:.1f} ms ({100 * difference / figures['without'][0]:+.2f} % of the median without)")
    check(all(figures[arm][2] == blocks * passes * len(SEQUENCE) for arm in figures), "every command of both arms was answered")
    check(abs(difference) < figures["without"][1], "the difference is inside the spread the arm without a timeline has between its own blocks")
    lines = [json.loads(line) for line in (work / "cost-1" / "timeline.jsonl").read_text().splitlines()]
    check(sum(1 for line in lines if line["ev"] == "answer") == passes * len(SEQUENCE) and lines[-1]["ev"] == "summary", "the timeline of a block holds each answer and a summary")
    return figures


def run_until_silent(device, path, before_stop, stop, return_wait):
    """Asks every 0.5 s as a bench does; `stop()` after `before_stop` answers; the run ends as framebench's does, at the first command nobody answers."""
    bench = framebench.Board(device, path)
    answered = 0
    try:
        while True:
            if answered == before_stop:
                stop()
            if not bench.ask("HEALTH", "@@", 6):
                break
            answered += 1
            time.sleep(0.5)
    finally:
        bench.finish(return_wait)
    return bench.timeline


def stopped(device, panel, work):
    print("2. the emulator is stopped mid-run", flush=True)
    path = work / "stopped" / "timeline.jsonl"
    timeline = run_until_silent(device, str(path), 6, panel.stop, 30.0)
    said = "\n".join(timeline.summary_lines(30.0))
    print("  " + said.replace("\n", "\n  "))
    check(timeline.silent is not None and "last command HEALTH" in said, "the silence is named with the last command")
    check("last heap_int_min" in said and "did not return" in said, "with the last heap_int_min, and that the board did not return")
    check(any(json.loads(line)["ev"] == "status" and "offline" in line for line in path.read_text().splitlines()), "the broker's view, the board's last will, is in the file")


def restarted(device, work):
    print("3. a planted fault restarts the board (CRASH abort)", flush=True)
    path = work / "restarted" / "timeline.jsonl"
    timeline = benchtimeline.dial_broker(device, str(path))
    time.sleep(8)
    bench = framebench.Board(device)
    bench.ask("CRASH abort", "@@CRASH", 10)
    lines = timeline.finish(return_wait=240.0, fault_wait=60.0)
    print("  " + "\n  ".join(lines))
    said = "\n".join(lines)
    check("board silent since" in said and "last command CRASH at" in said, "the silence is named with the command that caused it")
    check("returned at" in said and "reset panic (4)" in said and "restarted" in said, "the return names the reset reason, the uptime and that it restarted")
    check('crash record: {"kind":"abort"' in said, "and the crash record the board reports once it is back")


def command_line(device, work):
    print("4. framebench run on this board: the image has no FRAME module, so the run is refused and its timeline still closes", flush=True)
    out = work / "cli"
    out.mkdir(parents=True, exist_ok=True)
    scenarios = out / "one-case.json"
    scenarios.write_text(json.dumps({"version": 1, "cases": [{"name": "drag", "document": "thermostat", "patch": {"d": 5}, "undo": False}]}))
    said = io.StringIO()
    with contextlib.redirect_stdout(said), contextlib.redirect_stderr(said):
        code = framebench.main(["run", str(scenarios), "--board", device, "--out", str(out), "--no-claims-check", "QEMU board, nobody else's"])
    print("  " + said.getvalue().strip().replace("\n", "\n  ")[-1200:])
    lines = [json.loads(line) for line in (out / "timeline.jsonl").read_text().splitlines()]
    check(code == 1 and "no @@FRAME answer" in said.getvalue(), "the run is refused for the missing module")
    check(lines[0]["ev"] == "start" and lines[-1]["ev"] == "summary" and "the board never went silent" in lines[-1]["lines"], "and its timeline starts, holds the commands, and ends with a summary")
    check({"ALIVE", "HEALTH", "FRAME"} <= {line.get("verb") for line in lines if line["ev"] == "command"}, "the commands it sent are in the file")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--work", default="/tmp/qemu_bench_timeline")
    parser.add_argument("--blocks", type=int, default=5, help="blocks of each arm")
    parser.add_argument("--passes", type=int, default=3, help="sequences of ALIVE, HEALTH, MEM, INFO in a block")
    parser.add_argument("--only", choices=("cost", "stopped", "restarted", "cli"))
    arguments = parser.parse_args()
    work = Path(arguments.work)
    work.mkdir(parents=True, exist_ok=True)
    if not arguments.no_build:
        build()
    print(f"image panel.bin sha256 {hashlib.sha256((BUILD / 'panel.bin').read_bytes()).hexdigest()}", flush=True)
    os.environ.update(MQTT_HOST="127.0.0.1", MQTT_PORT=str(PORT), MQTT_USERNAME="admin", MQTT_PASSWORD="router")
    for step in (("cost", "cli", "restarted", "stopped") if not arguments.only else (arguments.only,)):
        router = subprocess.Popen([sys.executable, str(ROOT / "panel" / "test" / "mqtt_router.py"), str(PORT)])   # a process of its own, new for each boot: nothing retained from the last
        time.sleep(1)
        panel = Panel(merged(BUILD), psram=True)
        try:
            device = board_id()
            check(device is not None, "the board dials the router and publishes its health")
            if device:
                time.sleep(10)
                if step == "cost":
                    cost(device, work, arguments.blocks, arguments.passes)
                elif step == "cli":
                    command_line(device, work)
                elif step == "restarted":
                    restarted(device, work)
                else:
                    stopped(device, panel, work)
        finally:
            panel.stop()
            router.terminate()
    print("FAILED: " + "; ".join(fails) if fails else "all checks passed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
