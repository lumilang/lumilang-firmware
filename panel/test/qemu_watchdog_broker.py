#!/usr/bin/env python3
"""The agent-control restart with the panel on a broker (QEMU esp32c3 and its NIC, a recording broker as this process): the
panel's own traffic, its minute-by-minute alive publish and the broker's acknowledgements of it, neither extends control
nor starts it. Control then silence still restarts at the period while the beats flow, and a linked panel nobody controls is
not restarted past 5 minutes.

Full lab only (a NIC; the broker is this process, reached as 10.0.2.2):

    PANEL_CRASH_TEST=1 python3 panel/test/qemu_watchdog_broker.py [--no-build] [--quick]

`--quick` skips the 5-minute wait. A glass run is still to be done.

@req DEV-41
"""
import argparse
import sys
import time

from qemu_mqtt_id import build   # first: it puts panel/tools on the path, and PANEL_CRASH_TEST rides the environment
from qemu_setup_door import check, fails, sim
from mqtt_recorder import Recorder
import espsim

PERIOD_MS = 100000   # long enough for the alive publish (every 60 s) to land inside it


def beats(recorder):
    with recorder.lock:
        return sum(1 for kind, _, topic in recorder.events if kind == "publish" and topic.endswith("/up/alive"))


def taken():
    off = espsim.log_size()
    espsim.send("WDOG state")
    said = espsim.wait_for(r'@@WDOG \{"taken":(true|false)', off, 10.0) or ""
    return '"taken":true' in said


def restarted_within(off, seconds):
    return espsim.wait_for(r"ESP-ROM:", off, seconds) is not None


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--quick", action="store_true", help="skip the 5-minute wait")
    parser.add_argument("--name", default="wdogbroker")
    args = parser.parse_args()
    recorder = Recorder(18831)
    recorder.start()
    if not args.no_build:
        build(args.name, recorder.port)
    sim("stop")
    sim("start")
    sim("wait-boot", "--timeout", "180")
    deadline = time.time() + 120
    while time.time() < deadline and beats(recorder) < 1:
        time.sleep(1)
    check(beats(recorder) >= 1, "the panel is on the broker and its alive publish arrives")

    espsim.send(f"WDOG lapse {PERIOD_MS}")
    check(not taken(), "the link, its acknowledgements and the publish took no control")
    before = beats(recorder)
    off = espsim.log_size()
    espsim.send("TAP 5 5")
    began = time.monotonic()
    check(taken(), "a TAP takes control")
    took = time.monotonic() - began if restarted_within(off, PERIOD_MS / 1000 + 40) else None
    check(took is not None and PERIOD_MS / 1000 - 3 <= took <= PERIOD_MS / 1000 + 15,
          f"control then silence restarts at the period ({took and round(took)} s, want ~{PERIOD_MS // 1000})")
    check(beats(recorder) > before, f"...with the alive publish flowing meanwhile ({beats(recorder) - before} beats)")
    espsim.wait_for(r"@@READY", off, 120.0)
    time.sleep(3)

    if not args.quick:
        before, off = beats(recorder), espsim.log_size()
        time.sleep(330)
        check(not espsim.wait_for(r"ESP-ROM:", off, 0.1) and not taken() and beats(recorder) - before >= 4,
              f"330 s linked and untouched: no restart, no control ({beats(recorder) - before} beats)")
    sim("stop")
    recorder.stop()
    print(f"qemu_watchdog_broker: {len(fails)} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
