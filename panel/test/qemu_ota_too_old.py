#!/usr/bin/env python3
"""A panel too old for its Home Assistant gets its update, with nobody at the panel: the emulator and a real Home Assistant.

    python3 panel/test/qemu_ota_too_old.py --old TREE --plugin TREE [--work DIR] [--no-build]

TREE of --old is a checkout of the firmware release to try (submodules filled), TREE of --plugin one of
lumilang-homeassistant. Both are built and run as they are, but for what has to differ in a test: the firmware is signed
with a throwaway key and looks for updates at a local origin, which answers 404 and counts, so only Home Assistant's
request can bring one; the integration is a copy that speaks number 2 of the contract home-panel alone and names the
local feed. The old one carries no lumilang-remote: it is sent no screen, and the release of 2027-01-01 does not build it
for a signed bench, which has no PSRAM. The newer firmware is this checkout's, saying it speaks 2. In order:

 1. the panel announces itself, Home Assistant adds it, finds it too old, says so and asks it to update;
 2. the feed has nothing newer: the panel says so, the repair's button says so, it goes on running, gets no screen;
 3. the feed has a newer one: the button makes the panel install it at once and restart;
 4. the notice is gone and the panel shows a screen, added once and never again.

Needs $HASS_BIN (a venv's hass at the version harness/stack.py pins), mosquitto, websocket-client and ESP-IDF's QEMU.
Exit 0 when every check passed. Run before each firmware release with the oldest firmware in the field.

@req OTA-24 @req PRO-1
"""
import argparse
import http.server
import re
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "test"))
import qemu_ota_offer as offer  # noqa: E402  - the store that counts, the signed feed
from qemu_ota_https import Board, KEPT, RUNNING_NUMBER, bench_environment, check, fails, flash_image, stamped  # noqa: E402

FEED = f"http://10.0.2.2:{offer.SERVER_PORT}/firmware.json"
SET_NAME = "otatooold"
ONE, TWO = b'"home":[1,1]', b'"home":[2,2]'


def files(folder):
    """A handler that serves `folder`."""
    class Files(http.server.SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, directory=str(folder), **kwargs)

        def log_message(self, *args):
            pass
    return Files


def build(tree, key, fresh, *more):
    """The build folder of `tree`'s own firmware, signed with the throwaway key."""
    if not key.exists():
        subprocess.run(["openssl", "genrsa", "-out", str(key), "3072"], check=True, capture_output=True)
    environment = bench_environment()
    environment.update(PANEL_SIM="1", PANEL_PSRAM="0", PLUG_LINK="openeth", PANEL_STORE_ORIGIN=offer.STORE,
                       PANEL_FIRMWARE_ORIGIN=offer.STORE, PANEL_OTA_KEY=key.read_text(),
                       MQTT_LINK_URI=f"mqtt://10.0.2.2:{offer.MQTT_PORT}", MQTT_LINK_HEALTH_S="10", PANEL_SIM_BROKER="1")
    if fresh:
        subprocess.run([sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "mqtt-link",
                        *more, "--name", SET_NAME], cwd=tree, env=environment, check=True)
    return tree / "panel" / "sets" / "esp32s3" / SET_NAME / "build"


def integration(tree, work):
    """A copy of the integration that speaks 2 alone and names the local feed."""
    copy = work / "integration"
    shutil.rmtree(copy, ignore_errors=True)
    shutil.copytree(tree, copy, ignore=shutil.ignore_patterns(".git", "node_modules"))
    file = copy / "custom_components" / "lumilang" / "compatible.py"
    text, speaks = re.subn(r"^SPEAKS = \(\d+, \d+\)", "SPEAKS = (2, 2)", file.read_text(), flags=re.M)
    text, page = re.subn(r'^UPDATE_PAGE = ".*"$', f'UPDATE_PAGE = "{FEED}"', text, flags=re.M)
    check(speaks == page == 1, "the integration's copy speaks 2 and names the local feed")
    file.write_text(text)
    return copy


class Home:
    """Home Assistant with its broker, and what it says of the panel."""

    def __init__(self, tree, port):
        sys.path[:0] = [str(tree / "harness"), str(tree)]
        from ha import HA
        from stack import LATEST, Stack
        self.stack = Stack(LATEST, "native", ha_port=port, mqtt_port=offer.MQTT_PORT).up()
        self.ha = HA(self.stack.url, self.stack.token)

    def notice(self):
        found = self.ha.ws(type="repairs/list_issues")["issues"]
        return next((one["issue_id"] for one in found if one["issue_id"].startswith("panel_outdated.")), None)

    def press(self):
        """The repair's button; why it ended, as the integration names it."""
        flow = self.ha.rest("POST", "/api/repairs/issues/fix", {"handler": "lumilang", "issue_id": self.notice()})
        return self.ha.rest("POST", f"/api/repairs/issues/fix/{flow['flow_id']}", {}).get("reason")

    def add(self, panel):
        """The discovered panel added, as a person does on the Integrations page; its device."""
        def found():
            flows = self.ha.ws(type="config_entries/flow/progress")
            return next((one["flow_id"] for one in flows if one["context"].get("unique_id") == panel), None)

        entry = self.ha.flow(f"/{until(found, 60)}", {})["result"]["entry_id"]
        return next(one["id"] for one in self.ha.ws(type="config/device_registry/list") if entry in one["config_entries"])

    def show(self, device):
        answer = self.ha.call("lumilang.show", True, device_id=device, spec={"title": "Hall", "tiles": ["switch.coffee"]}, page=0)
        return next(iter(answer["service_response"]["reports"].values()))


class Heard:
    """What goes to and from the panel, off the broker."""

    def __init__(self, work):
        self.file = work / "broker.log"
        with self.file.open("w") as out:
            self.listener = subprocess.Popen(["mosquitto_sub", "-p", str(offer.MQTT_PORT), "-v", "-t", "disp/#"], stdout=out)

    def lines(self, leaf):
        return [line for line in self.file.read_text(errors="replace").splitlines() if re.match(rf"disp/\w+/{leaf}(/| )", line)]


def until(probe, timeout):
    deadline = time.time() + timeout
    while not (value := probe()) and time.time() < deadline:
        time.sleep(1)
    return value


def story(board, home, heard, feed, images, key):
    (_, old), (newer, new) = images
    print("1. added, and found too old", flush=True)
    check(board.running(300) == old, "the released firmware runs")
    said = until(lambda: heard.lines("up/announce"), 120) or ["disp/none/"]
    device = home.add(said[0].split("/")[1])
    check(until(home.notice, 60) is not None, "Home Assistant says the panel needs an update")
    check(until(lambda: heard.lines("dn/update"), 30), "and asked the panel by itself")
    print("2. nothing newer in the feed", flush=True)
    check(until(lambda: any("already up to date" in one for one in heard.lines("up/update")), 120), "the panel says it is up to date")
    check(home.press() == "newest", "the button says there is no newer firmware yet")
    check(not heard.lines("dn/lumilang"), "no screen was sent to a panel that would not understand it")
    print("3. a newer one in the feed", flush=True)
    offer.bundle(feed, newer, new, key)
    start = time.time()
    check(home.press() == "updating", "the button says the update is on its way")
    check(board.wait("installed - restarting", 600) is not None and board.running(300) == new, f"installed ({time.time() - start:.0f} s)")
    print("4. the two talk again", flush=True)
    check(until(lambda: not home.notice(), 120), "the notice is gone")
    check(home.show(device).get("t") == "built", "the panel shows a screen")
    check(board.wait(KEPT, 300) is not None, "the panel keeps the new firmware")
    print(f"   the panel's own checks meanwhile: {offer.Store.gets}, each answered 404", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--old", type=Path, required=True)
    parser.add_argument("--plugin", type=Path, required=True)
    parser.add_argument("--work", type=Path, default=Path("/tmp/qemu_ota_too_old"))
    parser.add_argument("--ha-port", type=int, default=18123)
    parser.add_argument("--no-build", action="store_true")
    arguments = parser.parse_args()
    signal.signal(signal.SIGTERM, lambda *_: sys.exit("stopped"))
    work = arguments.work
    work.mkdir(parents=True, exist_ok=True)
    key_file = work / "throwaway.pem"
    folder = build(arguments.old.resolve(), key_file, not arguments.no_build)
    newer = (build(ROOT, key_file, not arguments.no_build, "lumilang-remote") / "panel.bin").read_bytes()
    check(newer.count(ONE) == 1, "this firmware says which numbers it speaks")
    (work / "two.bin").write_bytes(newer.replace(ONE, TWO))
    sources = folder / "panel.bin", work / "two.bin"
    images = [stamped(source, work / f"app-{name}.bin", f"test-{name}", RUNNING_NUMBER + more, key_file)
              for more, (name, source) in enumerate(zip(("old", "new"), sources, strict=True))]
    feed = work / "served"
    offer.bundle(feed, images[0][0], images[0][1], key_file.read_text())
    servers = [offer.serve(offer.Store, offer.STORE_PORT), offer.serve(files(feed), offer.SERVER_PORT)]
    home = Home(integration(arguments.plugin.resolve(), work), arguments.ha_port)
    heard = Heard(work)
    board = Board(flash_image(work, images[0][0], folder, ota_rows=[f"url,data,string,{offer.STORE}firmware.json"]), psram=False)
    try:
        story(board, home, heard, feed, images, key_file.read_text())
    finally:
        (work / "console.log").write_text("\n".join(board.log))
        (work / "home.log").write_text(home.stack.log())
        board.stop()
        heard.listener.kill()
        home.stack.down()
        for server in servers:
            server.shutdown()
    print(f"{len(fails)} failed" if fails else "every check passed", flush=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
