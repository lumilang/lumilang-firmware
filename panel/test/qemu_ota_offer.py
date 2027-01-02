#!/usr/bin/env python3
"""A panel's server offers it a store's signed update, on the booted signed esp32s3 bench (OTA-24).

    python3 panel/test/qemu_ota_offer.py [--work DIR] [--no-build] [--ha URL --ha-token FILE --ha-bundle DIR --ha-python PY]

The signed bench of qemu_ota_https.py (throwaway key A, the NIC, no PSRAM), its mqtt-link built for a broker at
10.0.2.2:OTA_OFFER_MQTT_PORT (default 18830) and its store at a local origin that counts its requests. The server is
either this script (mosquitto it starts, `mosquitto_pub`, an http.server holding the bundle) or, with --ha, a running
test Home Assistant with the LumiLang integration on that broker (lumilang-ha harness/stack.py serve --backend native):
the script writes the bundle into the integration's firmware folder, accepts the panel's discovery, and installs
through the panel's update entity. Proves: (a) the panel checks the store until the server says it manages it, then
stops, and two minutes later still has not asked it; (b) an offer of o2 served from the server's own address installs
and is kept; (c) o3, whose first boot loses power before it is confirmed, is rolled back to o2, and the panel reports
it (`rolled_back`; with --ha the install ends in an error naming it); (d) the word cleared (with --ha: the panel removed
from Home Assistant), the watch asks the store again. Full lab or tinylab with mosquitto.
Exit 0 when every check passed.

@req OTA-24 @req OTA-3
"""
import argparse
import hashlib
import http.server
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import threading
import time
from pathlib import Path
from urllib.request import Request, urlopen

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "test"))
import qemu_ota_https as bench  # noqa: E402  - the signed bench, its throwaway keys and image stamping
from qemu_ota_https import Board, KEPT, RUNNING_NUMBER, check, imagefacts, stamped  # noqa: E402

MQTT_PORT = int(os.environ.get("OTA_OFFER_MQTT_PORT", "18830"))
STORE_PORT = int(os.environ.get("OTA_OFFER_STORE_PORT", "8072"))
SERVER_PORT = int(os.environ.get("OTA_OFFER_SERVER_PORT", "8073"))
STORE = f"http://10.0.2.2:{STORE_PORT}/"
SET_NAME = "otaoffer"
BUILD = ROOT / "panel" / "sets" / "esp32s3" / SET_NAME / "build"
MANAGED_LINE = "updates come from this panel's server"


class Store(http.server.BaseHTTPRequestHandler):
    """The public store: answers every manifest request 404 and counts it."""
    gets = 0

    def log_message(self, *args):
        pass

    def do_GET(self):
        Store.gets += 1
        self.send_error(404)


def serve(handler, port):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", port), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def files(folder):
    """A handler that serves `folder`."""
    class Files(http.server.SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, directory=str(folder), **kwargs)

        def log_message(self, *args):
            pass
    return Files


def build(work, fresh):
    """The signed bench with a broker; key A signs it and the bundle's manifests."""
    keys = {name: work / f"throwaway-{name}.pem" for name in ("a",)}
    if not keys["a"].exists():
        subprocess.run(["openssl", "genrsa", "-out", str(keys["a"]), "3072"], check=True, capture_output=True)
    environment = bench.bench_environment()
    environment.update(PANEL_SIM="1", PANEL_PSRAM="0", PLUG_LINK="openeth", PANEL_STORE_ORIGIN=STORE,
                       PANEL_FIRMWARE_ORIGIN=STORE, PANEL_OTA_KEY=keys["a"].read_text(),
                       MQTT_LINK_URI=f"mqtt://10.0.2.2:{MQTT_PORT}", MQTT_LINK_HEALTH_S="10", PANEL_SIM_BROKER="1")
    if fresh:
        subprocess.run([sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "mqtt-link",
                        "--name", SET_NAME], cwd=ROOT, env=environment, check=True)
    shutil.copy2(BUILD / "panel.bin", work / "offer.bin")
    return keys


def bundle(folder, image, version, key):
    """The store's bytes as the server keeps them: a signed firmware.json naming `image` relatively, and the pins."""
    folder.mkdir(parents=True, exist_ok=True)
    for old in folder.iterdir():
        old.unlink()
    shutil.copy2(image, folder / "panel-ota-esp32s3.bin")
    body = json.dumps({"version": version, "url": "panel-ota-esp32s3.bin", "target": "esp32s3", "notes": "bench"},
                      separators=(",", ":")) + "\n"
    (folder / "firmware.json").write_text(body + f"{imagefacts.SIGNATURE_LINE}{imagefacts.sign_bytes(body.encode(), key)}\n")
    pins = {name: {"sha256": hashlib.sha256((folder / name).read_bytes()).hexdigest(),
                   "size": (folder / name).stat().st_size} for name in ("firmware.json", "panel-ota-esp32s3.bin")}
    (folder / "bundle.json").write_text(json.dumps({"origin": "bench", "version": version, "files": pins}))


class FakeServer:
    """This script as the server: its own mosquitto, `mosquitto_pub`, and an http.server over the bundle folder."""

    def __init__(self, work):
        self.folder = work / "served"
        self.folder.mkdir(exist_ok=True)
        broker_config = work / "mosquitto.conf"
        broker_config.write_text(f"listener {MQTT_PORT} 127.0.0.1\nallow_anonymous true\npersistence false\n")
        self.broker = subprocess.Popen(["mosquitto", "-c", str(broker_config)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.http = serve(files(self.folder), SERVER_PORT)

    def publish(self, panel, payload, retain):
        subprocess.run(["mosquitto_pub", "-p", str(MQTT_PORT), "-q", "1", *(["-r"] if retain else []),
                        "-t", f"disp/{panel}/dn/update", "-m", payload], check=True)

    def adopt(self, panel):
        self.publish(panel, "managed", True)

    def release(self, panel):
        self.publish(panel, "", True)

    def install(self, panel, image, version, key):
        bundle(self.folder, image, version, key)
        self.publish(panel, f"http://10.0.2.2:{SERVER_PORT}/firmware.json", False)
        return None

    def outcome(self, _timeout):
        return None

    def stop(self):
        self.http.shutdown()
        self.broker.kill()


class HomeAssistant:
    """A running test Home Assistant as the server: its REST and websocket API with the harness's token."""

    def __init__(self, url, token, folder, python):
        self.url, self.token, self.folder, self.python = url.rstrip("/"), token, Path(folder), python
        self.result, self.entity = None, None

    def rest(self, method, path, body=None, timeout=60):
        data = None if body is None else json.dumps(body).encode()
        request = Request(self.url + path, data, method=method,
                          headers={"Content-Type": "application/json", "Authorization": f"Bearer {self.token}"})
        with urlopen(request, timeout=timeout) as response:
            text = response.read()
        return json.loads(text) if text else None

    def adopt(self, panel):
        """The harness's own discovery step, run under the Home Assistant venv's Python (--ha-python)."""
        tree = self.folder.parents[2]
        step = ("import sys; sys.path[:0] = [sys.argv[1] + '/harness', sys.argv[1]]\n"
                "from ha import HA\nfrom tests.e2e.fixtures import accept_discovery\n"
                "client = HA(sys.argv[2], sys.argv[3])\n"
                "client.ws(type='config/core/update', internal_url=sys.argv[4])\n"
                "print(accept_discovery(client, sys.argv[5])[0])\n")
        done = subprocess.run([self.python, "-c", step, str(tree), self.url, self.token,
                               f"http://10.0.2.2:{self.url.rsplit(':', 1)[1]}", panel],
                              capture_output=True, text=True, env={name: value for name, value in os.environ.items() if name != "PYTHONPATH"})
        self.entry = done.stdout.strip()
        check(done.returncode == 0 and bool(self.entry), f"Home Assistant added the panel (entry {self.entry}){done.stderr[-400:]}")
        deadline = time.time() + 60
        while time.time() < deadline and not self.entity:
            self.entity = next((state["entity_id"] for state in self.rest("GET", "/api/states")
                                if state["entity_id"].startswith("update.") and "firmware" in state["entity_id"]), None)
            time.sleep(1)
        check(self.entity is not None, f"Home Assistant made the panel's firmware entity ({self.entity})")

    def release(self, panel):
        self.rest("DELETE", f"/api/config/config_entries/entry/{self.entry}")

    def install(self, panel, image, version, key):
        bundle(self.folder, image, version, key)
        self.rest("POST", "/api/services/homeassistant/reload_config_entry", {"entity_id": self.entity})  # rereads the bundle
        time.sleep(10)
        state = self.rest("GET", f"/api/states/{self.entity}")
        check(state["attributes"].get("latest_version") == version, f"the entity offers {version} ({state['attributes'].get('latest_version')})")
        self.result = None

        def press():   # over the websocket, whose error carries the integration's message (REST says only 500)
            step = ("import json, sys, websocket\n"
                    "conn = websocket.create_connection(sys.argv[1].replace('http', 'ws', 1) + '/api/websocket', timeout=1500)\n"
                    "conn.recv(); conn.send(json.dumps({'type': 'auth', 'access_token': sys.argv[2]})); conn.recv()\n"
                    "conn.send(json.dumps({'id': 1, 'type': 'call_service', 'domain': 'update', 'service': 'install',"
                    " 'service_data': {'entity_id': sys.argv[3]}}))\n"
                    "answer = json.loads(conn.recv())\n"
                    "print('ok' if answer.get('success') else answer.get('error', {}).get('message'))\n")
            done = subprocess.run([self.python, "-c", step, self.url, self.token, self.entity], capture_output=True, text=True,
                                  env={name: value for name, value in os.environ.items() if name != "PYTHONPATH"})
            self.result = done.stdout.strip() if done.returncode == 0 else f"the call failed: {done.stderr[-300:]}"

        threading.Thread(target=press, daemon=True).start()
        return state

    def outcome(self, timeout):
        deadline = time.time() + timeout
        while self.result is None and time.time() < deadline:
            time.sleep(2)
        return self.result

    def stop(self):
        pass


def managed(board, server, stem):
    """Step 1; the panel's id and the store's request count once the word arrived."""
    print("1. the panel checks its store until its server says it manages it, then stops", flush=True)
    check(board.running(300) == f"{stem}.o1", "the signed bench boots o1 and starts the watch")
    check(board.wait(r"manifest returned 404", 240) is not None and Store.gets >= 1, f"o1 checked the store ({Store.gets})")
    named = next((re.search(r"mqtt-link: identity (\S+)", line) for line in board.log if "mqtt-link: identity" in line), None)
    panel = named.group(1) if named else None   # its own console, not the broker: a retained announce may be another run's
    check(panel is not None, f"the panel named its identity ({panel})")
    server.adopt(panel)
    check(board.wait(MANAGED_LINE, 120) is not None, "the server's retained word reached the panel")
    return panel, Store.gets


def kept(board, server, panel, image, key, asked):
    print("2. the server offers o2 from its own address: installed and kept", flush=True)
    server.install(panel, image[0], image[1], key)
    check(board.wait(r"installed - restarting", 600) is not None and board.running(300) == image[1],
          "o2 was downloaded from the server and booted")
    restarted = max(index for index, line in enumerate(board.log) if "installed - restarting" in line)
    check(board.wait(KEPT, 300) is not None, "o2 confirmed itself (its broker session)")
    check(server.outcome(600) in (None, "ok"), f"the server saw o2 running ({server.outcome(1)})")
    check(any(MANAGED_LINE in line for line in board.log[restarted:]) or board.wait(MANAGED_LINE, 120) is not None,
          "o2 heard the word again after its restart")
    board.wait(r"(?!)", 120)                        # two minutes in which an unmanaged watch would ask the store
    check(Store.gets == asked, f"and the store was not asked since the word ({Store.gets - asked} requests)")


def rolled_back(board, flash, server, panel, kept_image, bad_image, key):
    """Step 3; the board after the power cut, its log carrying the one before."""
    print("3. o3 dies at its first boot before it is confirmed: back on o2, which reports it", flush=True)
    server.install(panel, bad_image[0], bad_image[1], key)
    check(board.wait(r"installed - restarting", 600) is not None and board.running(300) == bad_image[1], "o3 installed and booted")
    board.stop()                                    # power lost before o3 confirmed: the bootloader aborts it
    board, before = Board(flash, psram=False), board.log
    board.log[:0] = before
    check(board.running(300) == kept_image[1], "the bootloader returned to o2")
    check(board.wait(rf'"rolled_back":"{bad_image[1]}"', 120) is not None
          or any(bad_image[1] in line and "rolled" in line for line in board.log), "o2 reports o3 as rolled back")
    result = server.outcome(300)
    check(result is None or "rolled back" in result, f"the server's install ended naming the rollback ({result})")
    return board


def released(board, server, panel):
    print("4. the word cleared: the store is asked again", flush=True)
    asked = Store.gets
    server.release(panel)
    check(board.wait("updates come from the store", 120) is not None, "the cleared word reached the panel")
    board.wait(r"manifest returned 404", 180)
    check(Store.gets > asked, f"the watch asks the store again ({Store.gets - asked} requests)")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--work", type=Path, default=Path("/tmp/qemu_ota_offer"))
    parser.add_argument("--no-build", action="store_true")
    parser.add_argument("--ha")
    parser.add_argument("--ha-token", type=Path)
    parser.add_argument("--ha-bundle", type=Path)
    parser.add_argument("--ha-python", default="python3", help="a Python with the harness's packages (websocket-client)")
    arguments = parser.parse_args()
    signal.signal(signal.SIGTERM, lambda *_: sys.exit("stopped"))   # the console log is still written
    work = arguments.work
    work.mkdir(parents=True, exist_ok=True)
    keys = build(work, not arguments.no_build)
    key = keys["a"].read_text()
    stem = (work / "offer.bin").read_bytes()[bench.plugc.VERSION_FIELD].split(b"\0")[0].decode().rsplit(".", 1)[0]
    first, _ = stamped(work / "offer.bin", work / "app-o1.bin", f"{stem}.o1", RUNNING_NUMBER, keys["a"])
    second = stamped(work / "offer.bin", work / "app-o2.bin", f"{stem}.o2", RUNNING_NUMBER + 1, keys["a"])
    third = stamped(work / "offer.bin", work / "app-o3.bin", f"{stem}.o3", RUNNING_NUMBER + 2, keys["a"])
    store = serve(Store, STORE_PORT)
    server = (HomeAssistant(arguments.ha, arguments.ha_token.read_text().strip(), arguments.ha_bundle, arguments.ha_python)
              if arguments.ha else FakeServer(work))
    flash = bench.flash_image(work, first, BUILD, ota_rows=[f"url,data,string,{STORE}firmware.json"])
    board = Board(flash, psram=False)
    try:
        panel, asked = managed(board, server, stem)
        kept(board, server, panel, second, key, asked)
        board = rolled_back(board, flash, server, panel, second, third, key)
        released(board, server, panel)
    finally:
        (work / "offer-console.log").write_text("\n".join(board.log))
        board.stop()
        server.stop()
        store.shutdown()
    print(f"{len(bench.fails)} failed" if bench.fails else "every check passed", flush=True)
    return 1 if bench.fails else 0


if __name__ == "__main__":
    sys.exit(main())
