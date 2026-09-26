#!/usr/bin/env python3
"""lumilang_remote_server - a reference server for the lumilang-remote plugin.

Publishes a LumiLang document and its state to one panel (retained), prints
every emit and render report the panel sends back, and answers a tap on the
toggle by flipping the state with a live patch. Swipes page left and right.

    MQTT_BROKER=host:port MQTT_USER=server MQTT_PASS=... MQTT_DEVICE=disp-b2 \\
        python3 tools/lumilang_remote_server.py [--seconds N] [--clear]

A lab's own MQTT_HOST/MQTT_PORT/MQTT_USERNAME/MQTT_PASSWORD are used when the
MQTT_BROKER form is unset. 1883 is plaintext; set MQTT_CA for TLS.

@req PLG-94
"""
from __future__ import annotations

import argparse
import json
import os
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "mcp"))
import mqtt  # noqa: E402

DOC = {
    "lumilang": 1,
    "id": "demo",
    "on": {"swipe": {"left": {"emit": "page.next"}, "right": {"emit": "page.prev"}}},
    "classes": {"big": {"font": "title", "color": "fg"},
               "sub": {"font": "label", "color": "muted"},
               "btn": {"background_color": "accent", "color": "on_accent", "border_radius": "2mm"}},
    "root": {
        "type": "col", "width": "fill", "height": "fill", "justify": "center",
        "align": "center", "gap": "2mm",
        "children": [
            {"type": "label", "id": "demo_page", "text": {"$": "page"}, "class": "sub"},
            {"type": "button", "id": "demo_toggle", "width": "30mm", "height": "12mm",
             "class": "btn", "text": {"$": "label"}, "on": {"tap": {"emit": "flip"}}},
            {"type": "label", "id": "demo_link", "text": {"$": "sys_link"}, "class": "sub"},
        ],
    },
}


def client() -> mqtt.Client:
    if os.environ.get("MQTT_BROKER"):
        return mqtt.from_env()
    return mqtt.Client(os.environ.get("MQTT_HOST", ""),
                       int(os.environ.get("MQTT_PORT", "1883")),
                       client_id=f"lumilang-remote-{os.getpid()}",
                       username=os.environ.get("MQTT_USERNAME"),
                       password=os.environ.get("MQTT_PASSWORD"),
                       ca_file=os.environ.get("MQTT_CA"))


def state_of(on: bool, page: int) -> dict:
    return {"on": on, "label": "ON" if on else "OFF", "page": f"page {page}"}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--seconds", type=float, default=0, help="stop after N seconds (0: run until ^C)")
    ap.add_argument("--clear", action="store_true", help="clear the retained document and state, then exit")
    a = ap.parse_args(argv)
    device = os.environ.get("MQTT_DEVICE")
    if not device:
        ap.error("MQTT_DEVICE names the panel whose topics this serves")
    dn, up = f"disp/{device}/dn/lumilang", f"disp/{device}/up/lumilang"

    c = client()
    c.connect()
    if a.clear:
        c.publish(f"{dn}/doc", b"", retain=True)
        c.publish(f"{dn}/state", b"", retain=True)
        c.close()
        return 0
    on, page = False, 1
    new_state = state_of(on, page)
    c.subscribe(f"{up}/#")
    c.publish(f"{dn}/state", json.dumps(new_state), retain=True)
    c.publish(f"{dn}/doc", json.dumps(DOC), retain=True)
    print(f"serving {device}", flush=True)

    end = time.monotonic() + a.seconds if a.seconds else float("inf")
    while time.monotonic() < end:
        for topic, payload in c.poll(min(end, time.monotonic() + 1.0)):
            print(f"{topic.rsplit('/', 1)[-1]}: {payload.decode('utf8', 'replace')}", flush=True)
            if not topic.endswith("/emit"):
                continue
            verb = json.loads(payload).get("v")
            if verb == "flip":
                on = not on
            elif verb in ("page.next", "page.prev"):
                page = max(1, page + (1 if verb == "page.next" else -1))
            else:
                continue
            old, new = new_state, state_of(on, page)
            new_state = new
            c.publish(f"{dn}/patch", json.dumps({k: v for k, v in new.items() if old.get(k) != v}))
            c.publish(f"{dn}/state", json.dumps(new), retain=True)
    c.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
