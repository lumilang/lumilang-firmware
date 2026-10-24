#!/usr/bin/env python3
"""esp-mqtt stuck in a network wait never stalls the UI task: the broker sends a message longer than esp-mqtt's
input buffer and then nothing, so esp-mqtt's task waits out its 10 s network timeout holding its API lock, again on
every one that follows, while mqtt-link publishes health from the LVGL task every two seconds (display-fleet#2618).

The longest UI pass since boot (`disp_pass_ms`, HEALTH on the UART) must not grow past --bound or the boot's own
longest through the stalls, and the link must still publish after them. An image from before PLG-93's hand-off must fail this (--expect-fail).

Full lab only (a NIC; the broker is this process, reached as 10.0.2.2):

    python3 panel/test/qemu_mqtt_ui_stall.py [--no-build] [--name SET] [--seconds N] [--bound MS] [--expect-fail]

@req PLG-93
"""
import argparse
import json
import os
import re
import struct
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from qemu_mqtt_id import build  # noqa: E402  - and panel/tools on the path
import espsim  # noqa: E402
from mqtt_recorder import Recorder, topic_matches  # noqa: E402
from qemu_setup_door import check, fails, sim  # noqa: E402

PORT = 18834
WHOLE = 8000   # bytes the stalled PUBLISH claims, past esp-mqtt's 1024-byte input buffer
SENT = 1500    # bytes of it that arrive


def longest_pass():
    """The longest UI pass since boot, from HEALTH on the UART (answered on the LVGL task); None on silence."""
    text = espsim.ask("HEALTH", r"@@HEALTH.*\n", 60.0) or ""
    found = re.findall(r'"disp_pass_ms":\[(\d+),(\d+)\]', text)
    return int(found[-1][0]) if found else None


def truncated(topic):
    """A PUBLISH header claiming WHOLE payload bytes, and only SENT of them."""
    name = topic.encode()
    length, header = 2 + len(name) + WHOLE, bytearray([0x30])
    while True:
        header.append(length & 127 | (128 if length > 127 else 0))
        length >>= 7
        if not length:
            break
    return bytes(header) + struct.pack("!H", len(name)) + name + b"x" * SENT


def stall(recorder, ident, until, stalled):
    """Half a message to the panel's own client every 11 s: esp-mqtt waits out each 10 s for the rest, lock held."""
    topic = f"disp/{ident}/dn/ctrl"
    while time.time() < until:
        with recorder.lock:
            wanting = {id(connection): connection for connection, wanted in recorder.subscribers
                       if topic_matches(wanted, topic)}
        for connection in wanting.values():
            try:
                recorder.send(connection, truncated(topic))
                stalled.append(time.time())
            except OSError:
                pass
        time.sleep(11)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--name", default="uistall")
    parser.add_argument("--seconds", type=int, default=120, help="how long the broker keeps stalling")
    parser.add_argument("--bound", type=int, default=1000, help="the longest UI pass allowed, ms")
    parser.add_argument("--expect-fail", action="store_true", help="exit 0 only if the image breaks the rule")
    args = parser.parse_args()
    recorder = Recorder(PORT)
    recorder.start()
    if not args.no_build:
        os.environ["MQTT_LINK_HEALTH_S"] = "2"
        build(args.name, recorder.port)
    sim("stop")
    espsim.blank_nvs()
    sim("restart")
    ident = espsim.panel_ident()
    deadline = time.time() + 120
    while time.time() < deadline and not any(topic.endswith("/dn/ctrl") for _, topic in recorder.subscribers):
        time.sleep(1)
    time.sleep(10)
    before = longest_pass()
    print(f"  longest UI pass before the stalls: {before} ms")
    stalled = []
    stall(recorder, ident, time.time() + args.seconds, stalled)
    after = longest_pass()
    print(f"  stalls sent: {len(stalled)}; longest UI pass after them: {after} ms")
    check(len(stalled) >= 3, f"the broker stalled esp-mqtt at least three times ({len(stalled)})")
    limit = max(before or 0, args.bound)   # the boot's own passes are QEMU's, not the link's
    check(after is not None and after <= limit, f"the stalls made no UI pass over {limit} ms ({after})")
    since = len(recorder.messages)
    time.sleep(20)
    with recorder.lock:
        health = [payload for topic, payload in recorder.messages[since:] if topic == f"disp/{ident}/up/health"]
    check(bool(health), "and health still reaches the broker after the stalls")
    drops = [json.loads(payload).get("mqtt_drop") for payload in health[-1:]]
    print(f"  mqtt_drop in the last health: {drops}")
    sim("stop")
    recorder.stop()
    broken = bool(fails)
    print(f"qemu_mqtt_ui_stall: {'FAIL' if broken else 'ok'} ({len(fails)} failed)")
    return (0 if broken else 1) if args.expect_fail else (1 if broken else 0)


if __name__ == "__main__":
    sys.exit(main())
