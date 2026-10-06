#!/usr/bin/env python3
"""lumilang_remote_server - a reference server for the lumilang-remote plugin.

Publishes a LumiLang document and its state to one panel (retained), prints
every emit and render report the panel sends back, and answers a tap on the
toggle by flipping the state with a live patch. Swipes page left and right.

    MQTT_BROKER=host:port MQTT_USER=server MQTT_PASS=... MQTT_DEVICE=disp-b2 \\
        python3 tools/lumilang_remote_server.py [--seconds N] [--clear]
        [--camera WxH [--still] [--port 8098] [--camera-host 10.0.2.2]]
        [--doc FILE [--state FILE]]

--camera adds an image bound to a camera link and serves its frames the way
lumilang-ha does (one LVGL RGB565 image, strong ETag, 304 on a match,
410 for an expired link), rotating the link every 60 s; each request and the
200/304 tally are printed. --still serves the same frame every time.

--doc serves that document instead (an example's `<name>.lumi.json`, a `use`
already inlined), with --state's state, and prints what the panel reports.

A lab's own MQTT_HOST/MQTT_PORT/MQTT_USERNAME/MQTT_PASSWORD are used when the
MQTT_BROKER form is unset. 1883 is plaintext; set MQTT_CA for TLS.

@req PLG-94
@req PLG-95
"""
from __future__ import annotations

import argparse
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
import secrets
import struct
import sys
import threading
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


class Camera:
    """Synthetic frames behind short-lived links, as lumilang-ha serves them."""

    def __init__(self, w: int, h: int, still: bool) -> None:
        self.w, self.h, self.still = w, h, still
        self.links: dict[str, float] = {}
        self.n = 0
        self.started = time.monotonic()
        self.tally = {"200": 0, "304": 0, "410": 0, "404": 0, "bytes": 0}
        self.lock = threading.Lock()

    def link(self) -> str:
        token = secrets.token_urlsafe(24)
        with self.lock:
            self.links[token] = time.monotonic() + 120
        return token

    def frame(self) -> bytes:
        self.n += 0 if self.still else 1
        band = self.n % self.h
        rows = [struct.pack("<H", 0xF800 if y == band else 0x001F) * self.w for y in range(self.h)]
        return struct.pack("<BBHHHHH", 0x19, 0x12, 0, self.w, self.h, self.w * 2, 0) + b"".join(rows)


def camera_handler(cam: Camera):
    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):  # noqa: N802
            t0 = time.monotonic()
            token = self.path.rsplit("/", 1)[-1]
            with cam.lock:
                until = cam.links.get(token)
            if until is None or until < t0:
                code = 410 if until else 404
                self.send_response(code)
                self.send_header("Content-Length", "0")
                self.end_headers()
            else:
                body = cam.frame()
                etag = '"' + hashlib.sha256(body).hexdigest() + '"'
                code = 304 if self.headers.get("If-None-Match") == etag else 200
                self.send_response(code)
                self.send_header("ETag", etag)
                self.send_header("Cache-Control", "no-cache")
                self.send_header("Content-Length", "0" if code == 304 else str(len(body)))
                self.end_headers()
                if code == 200:
                    self.wfile.write(body)
                    cam.tally["bytes"] += len(body)
            cam.tally[str(code)] += 1
            print(f"camera: +{t0 - cam.started:.2f} s {code} in {(time.monotonic() - t0) * 1000:.0f} ms {cam.tally}",
                  flush=True)

        def log_message(self, *_a):
            pass

    return Handler


def send(c: mqtt.Client, dn: str, patch: dict, state: dict) -> None:
    """A live patch, and the retained state a reconnecting panel gets."""
    c.publish(f"{dn}/patch", json.dumps(patch))
    c.publish(f"{dn}/state", json.dumps(state), retain=True)


def start_camera(a) -> tuple[dict, Camera, str]:
    """The document with the camera's image in it, the camera serving, and its links' base."""
    w, h = (int(x) for x in a.camera.lower().split("x"))
    cam = Camera(w, h, a.still)
    server = ThreadingHTTPServer(("0.0.0.0", a.port), camera_handler(cam))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    doc = json.loads(json.dumps(DOC))
    doc["root"]["children"].insert(
        0, {"type": "image", "id": "demo_cam", "width": w, "height": h, "alt": "Camera", "src": {"$": "cam"}})
    return doc, cam, f"http://{a.camera_host}:{a.port}/api/lumilang/camera/"


def served(a, demo_state: dict) -> tuple[dict, dict, Camera | None, str]:
    """The document and state to publish: --doc's, the demo with a camera, or the demo."""
    if a.state and not a.doc:
        raise SystemExit("lumilang_remote_server: --state goes with --doc")
    if a.doc:
        return json.loads(a.doc.read_text()), json.loads(a.state.read_text()) if a.state else {}, None, ""
    if a.camera:
        doc, cam, base = start_camera(a)
        return doc, {**demo_state, "cam": base + cam.link()}, cam, base
    return DOC, demo_state, None, ""


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--seconds", type=float, default=0, help="stop after N seconds (0: run until ^C)")
    ap.add_argument("--clear", action="store_true", help="clear the retained document and state, then exit")
    ap.add_argument("--camera", metavar="WxH", help="add an image bound to a camera link and serve its frames")
    ap.add_argument("--still", action="store_true", help="the camera's frame never changes (every revalidation is a 304)")
    ap.add_argument("--port", type=int, default=8098, help="the camera's port (default 8098)")
    ap.add_argument("--camera-host", default="10.0.2.2", help="the host a panel reaches the camera at (QEMU's gateway)")
    ap.add_argument("--doc", type=Path, help="serve this LumiLang document instead of the demo")
    ap.add_argument("--state", type=Path, help="with --doc: its state (default: none)")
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
    doc, new_state, cam, base = served(a, state_of(on, page))
    rotated = time.monotonic()
    c.subscribe(f"{up}/#")
    c.publish(f"{dn}/state", json.dumps(new_state), retain=True)
    c.publish(f"{dn}/doc", json.dumps(doc), retain=True)
    print(f"serving {device}", flush=True)

    end = time.monotonic() + a.seconds if a.seconds else float("inf")
    while time.monotonic() < end:
        if cam and time.monotonic() - rotated >= 60:
            rotated = time.monotonic()
            new_state["cam"] = base + cam.link()
            send(c, dn, {"cam": new_state["cam"]}, new_state)
        for topic, payload in c.poll(min(end, time.monotonic() + 1.0)):
            print(f"{topic.rsplit('/', 1)[-1]}: {payload.decode('utf8', 'replace')}", flush=True)
            if not topic.endswith("/emit") or a.doc:
                continue
            verb = json.loads(payload).get("v")
            if verb == "flip":
                on = not on
            elif verb in ("page.next", "page.prev"):
                page = max(1, page + (1 if verb == "page.next" else -1))
            else:
                continue
            old, new = new_state, {**new_state, **state_of(on, page)}
            new_state = new
            send(c, dn, {k: v for k, v in new.items() if old.get(k) != v}, new)
    c.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
