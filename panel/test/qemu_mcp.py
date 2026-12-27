#!/usr/bin/env python3
"""The real panel image in QEMU against a throwaway Mosquitto over TLS, with the MCP service played by test_mcp_link.py's rig.

Two images: one that asks on the glass, where taps a verb injects must answer nothing; one built without the question
(MCP_ASK_ON_PANEL=0), as QEMU has no finger, which then pairs, connects with its certificate, shows a screen under the panel's mark,
sends a tap, drops an unsigned and a repeated frame, comes back after the broker restarts and is cleared at the end of the access.

Full lab only (a NIC and the network's time; needs `mosquitto`; the broker is on this machine, reached as 10.0.2.2):

    python3 panel/test/qemu_mcp.py [--no-build] [--only ask|plain]

@req SEC-29 @req SEC-36
"""
import argparse
import atexit
import datetime
import io
import ipaddress
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "panel" / "tools"), str(ROOT / "plugin" / "test"), str(Path(__file__).resolve().parent)]
import espsim  # noqa: E402
import paho.mqtt.client as mqtt  # noqa: E402
import test_mcp_link as link  # noqa: E402
from qemu_setup_door import check, fails, sim  # noqa: E402  - the same console helpers

HOST, PAIR_PORT, PANEL_PORT, SERVICE_PORT = "10.0.2.2", 18884, 18883, 18885
SCREEN = {"lumilang": 1, "id": "agent", "root": {"type": "col", "width": "fill", "height": "fill", "align": "center", "justify": "center", "children": [
    {"type": "label", "id": "agent_text", "text": "{word}"}, {"type": "button", "id": "agent_button", "text": "Tea", "on": {"tap": {"emit": "tea"}}}]}}


class Broker:
    """Mosquitto as the service runs it: a pairing listener with a user name, and one that takes a panel's certificate."""

    def __init__(self, folder):
        from cryptography import x509
        from cryptography.hazmat.primitives import hashes, serialization
        from cryptography.x509.oid import NameOID
        self.folder, self.process = folder, None
        folder.mkdir(parents=True, exist_ok=True)
        self.log = open("/tmp/qemu-mcp-broker.log", "w")   # noqa: SIM115
        named = lambda text: x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, text)])  # noqa: E731
        now, day = datetime.datetime.now(datetime.timezone.utc), datetime.timedelta(days=1)
        authority, own = (link.contract.private_key(link.contract.scalar(word)) for word in ("authority", "broker of the test"))
        text = lambda made: made.public_bytes(serialization.Encoding.PEM)  # noqa: E731

        def made(name, key, extra):
            builder = (x509.CertificateBuilder().subject_name(named(name)).issuer_name(named("made-up authority")).public_key(key.public_key())
                       .serial_number(x509.random_serial_number()).not_valid_before(now - day).not_valid_after(now + 30 * day))
            for extension, critical in extra:
                builder = builder.add_extension(extension, critical)
            return builder.sign(authority, hashes.SHA256())
        (folder / "authority.pem").write_bytes(text(made("made-up authority", authority, [(x509.BasicConstraints(True, None), True)])))
        (folder / "broker.pem").write_bytes(text(made(HOST, own, [(x509.SubjectAlternativeName([
            x509.DNSName(HOST), x509.IPAddress(ipaddress.ip_address(HOST))]), False)])))
        (folder / "broker.key").write_bytes(own.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))
        tls = f"certfile {folder}/broker.pem\nkeyfile {folder}/broker.key\n"
        (folder / "pair.acl").write_text("user pair\npattern write pair/%c/up\npattern read pair/%c/dn\n")
        (folder / "panel.acl").write_text("pattern write mcp/%u/up\npattern read mcp/%u/dn\n")
        (folder / "passwords").write_text("")
        (folder / "qemu-mcp.conf").write_text(
            f"per_listener_settings true\nuser root\nlog_dest stderr\nlog_type all\n"
            f"listener {PAIR_PORT} 0.0.0.0\n{tls}allow_anonymous true\nacl_file {folder}/pair.acl\n"
            f"listener {PANEL_PORT} 0.0.0.0\n{tls}cafile {folder}/authority.pem\nrequire_certificate true\nuse_identity_as_username true\n"
            f"acl_file {folder}/panel.acl\nlistener {SERVICE_PORT} 127.0.0.1\nallow_anonymous true\n")

    def start(self):
        self.process = subprocess.Popen(["mosquitto", "-c", str(self.folder / "qemu-mcp.conf")], stderr=self.log)

    def stop(self):
        self.process.kill()
        self.process.wait()


class NetRig(link.Rig):
    """The service of the host test, its lines carried by the broker to the panel in QEMU."""

    def __init__(self):   # super().__init__ would start the host program
        self.sent, self.rows, self.view, self.pair_topic = [], [], {}, None
        self.sequence, self.taken, self.mcp_key = 0, 0, link.contract.scalar("mcp key of the test")
        self.session = self.up_key = None
        self.client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="service")
        self.client.reconnect_delay_set(1, 1)
        self.client.on_connect = lambda client, *_: client.subscribe([("pair/+/up", 1), ("mcp/+/up", 1)])
        self.client.on_message = self.heard
        self.client.connect("127.0.0.1", SERVICE_PORT)
        self.client.loop_start()

    @property
    def now(self):
        return int(time.time())

    def heard(self, _client, _data, message):
        if message.topic.startswith("pair/"):
            self.pair_topic = message.topic[:-2] + "dn"
        self.sent.append((message.topic, message.qos, message.payload))

    def do(self, word, *fields):
        """The rig's one way to the panel: `message <hex>`."""
        assert word == "message", word
        body = bytes.fromhex(fields[0])
        self.client.publish(self.pair_topic if body[:1] == b"{" else f"mcp/{self.id}/dn", body, qos=1)

    def wait(self, what, test, seconds=60):
        deadline = time.time() + seconds
        while time.time() < deadline:
            if found := test():
                return found
            time.sleep(0.2)
        check(False, f"{what} (waited {seconds} s)")
        raise SystemExit(1)

    def message(self, kind, seconds=60):
        return self.wait(f"the panel sends `{kind}`", lambda: any(topic.startswith("pair/") and json.loads(body)["t"] == kind for topic, _, body in self.sent),
                         seconds)

    def pair_last(self, kind):
        self.message(kind)
        return super().pair_last(kind)

    def open_page(self, name="7K2"):
        self.message("open", 150)
        self.name_window(name)

    def settle(self):
        """The panel's own clock runs."""

    def frame(self, kind, seconds=60):
        """The next frame of `kind` of this session."""
        def look():
            return next((body for name, body in self.answers() if name == kind), None)
        return self.wait(f"the panel sends `{kind}`", look, seconds)

    def welcome(self, sealed=True):
        self.wait("the panel says hello", lambda: self.sent and self.sent[-1][0] == f"mcp/{self.id}/up" and not self.sent[-1][2].startswith(b"e."), 90)
        super().welcome(sealed)

    def request(self, kind, payload):
        self.down(kind, payload)
        return self.frame("answer")


def node(name):
    return next((widget for widget in espsim.fetch_tree() if widget["name"] == name and not widget["hidden"]), None)


def on_glass(rig, name, seconds=30):
    return rig.wait(f"`{name}` is on the glass", lambda: node(name), seconds)


def stroke_difference(glass, box, place, drawn):
    """Pixels that differ between the glass and one character's strokes at one of the four places of a half."""
    from PIL import Image, ImageDraw
    unit, height, large = box["w"] / 23, box["h"] / 7, 8
    mask = Image.new("L", (box["w"] * large, box["h"] * large), 0)
    pencil, width = ImageDraw.Draw(mask), 0.86 * unit * large
    for line in drawn.split(","):
        points = [((0.5 + 6 * place + int(at[0])) * unit * large, (0.5 + int(at[1])) * height * large) for at in line.split()]
        pencil.line(points, fill=255, width=round(width))
        for x, y in points:
            pencil.ellipse((x - width / 2, y - width / 2, x + width / 2, y + width / 2), fill=255)
    mask = mask.resize((box["w"], box["h"]), Image.BOX).point(lambda level: 255 if level > 128 else 0)
    left = int(6 * place * unit)
    right = left + int(5 * unit) + 1
    seen = glass.crop((box["x"] + left, box["y"], box["x"] + right, box["y"] + box["h"]))
    return sum(one != two for one, two in zip(mask.crop((left, 0, right, box["h"])).tobytes(), seen.tobytes()))


def code_read(picture=None, boxes=None):
    """The code off the picture: no verb gives it as text. Each character is the one whose strokes are lit."""
    from PIL import Image
    source = (ROOT / "plugin" / "plugins" / "mcp-app" / "mcp_app.c").read_text()
    letters = re.search(r'#define LETTERS "([^"]+)"', source)[1]
    strokes = re.findall(r'"([^"]*)"', re.search(r"STROKES\[\] = \{(.*?)\};", source, re.S)[1])
    glass = Image.open(io.BytesIO(picture or espsim.ppm_to_png(espsim.screendump()))).convert("L").point(lambda level: 255 if level > 128 else 0)
    code = ""
    for box in boxes or (node("mcp_code_a"), node("mcp_code_b")):
        for place in range(4):
            differences = [stroke_difference(glass, box, place, drawn) for drawn in strokes]
            code += letters[differences.index(min(differences))]
    return code


def build(name, folder, ask):
    # `mcp` and not `1`: a lab's login shell names its own broker, which `1` would build in as well
    environment = dict(os.environ, PLUG_LINK="openeth", PANEL_SIM_BROKER="mcp", MCP_PAIRING_ADDRESS=f"mqtts://{HOST}:{PAIR_PORT}",
                       MCP_BROKER_CA=str(folder / "authority.pem"), MCP_ASK_ON_PANEL=str(int(ask)))
    shutil.rmtree(ROOT / "panel" / "sets" / "esp32c3" / name, ignore_errors=True)   # CMake reads the environment once
    subprocess.run(["espsim", "build", "mcp-app", "mcp-link", "mqtt-link", "--name", name], check=True, env=environment)


def boot():
    sim("stop")
    image = espsim.FLASH_IMG.read_bytes()
    foreign = [name for name, value in os.environ.items() if name.startswith(("MQTT_", "PANEL_MQTT_")) and len(value) > 7 and value.encode() in image]
    if foreign:
        sys.exit(f"qemu_mcp: the image holds this shell's {', '.join(foreign)}; not booted")
    espsim.blank_nvs()
    sim("restart")


def paired_to_question(rig):
    rig.open_page()
    on_glass(rig, "mcp_code_a")
    time.sleep(1)
    code = code_read()
    check(re.fullmatch("7K2[0-9A-Z]{5}", code), f"the code on the glass starts with the window's name ({code[:3]}...)")
    check(rig.begin(code), f"the exchange agrees with the code read off the glass ({code})")
    rig.offer(broker=f"mqtts://{HOST}:{PANEL_PORT}")


def asks(rig):
    paired_to_question(rig)
    rig.wait("the question is on the glass", lambda: (node("mcp_second") or {}).get("emit") == "allow")
    time.sleep(1.5)
    for name in ("mcp_second", "mcp_first"):
        for _ in range(3):
            sim("click", name)
    time.sleep(3)
    check(not any(json.loads(body)["t"] == "answer" for topic, _, body in rig.sent if topic.startswith("pair/")), "six taps from verbs answered nothing")
    check(rig.answered()["a"] == "timeout", "and the question ran out")


def own_screen_alone(rig):
    """An agent reads and operates its own screen; the panel's sheet, once the cable opened it, is none of its business."""
    verb = lambda line: rig.request("tool", {"tool": "panel_ctrl", "args": {"verb": line}})  # noqa: E731
    given = verb("TREE")
    rows = given.get("data", {}).get("text", "")
    check(given.get("ok") and "agent_button" in rows and '"name":"sys_' not in rows.replace('"name":"sys_kb', ""), "it reads its own screen and no layer of the panel's")
    for line in ("SWIPE 160 1 160 200 300 0", "SWIPE 160 239 160 20 300 0", "SWIPE 1 120 200 120 300 0"):
        check(verb(line).get("ok"), f"{line} is taken")
        time.sleep(1.5)
        check(node("agent_text") and not node("set_channel"), "and opens nothing of the panel's")
    check(verb("NVS").get("why") == "unknown_tool", "a verb no agent has is an error")
    espsim.ask("SWIPE 160 1 160 200 300 0", r"@@SWIPEEND", 8.0)
    rig.wait("the settings are open", lambda: any(widget["name"].startswith("set_") for widget in espsim.fetch_tree()))
    for line in ("TREE", "INFO", "HEALTH", "MEM", "TAP 160 120", "SCROLLTO set_channel", "SWIPE 160 200 160 1 300 0", "WAKE"):
        given = verb(line)
        check(given.get("why") == "no_screen", f"{line} answers no_screen over the settings ({str(given)[:80]})")
    check(any(widget["name"].startswith("set_") for widget in espsim.fetch_tree()), "and they are still open")
    espsim.ask("SWIPE 160 230 160 20 300 0", r"@@SWIPEEND", 8.0)
    rig.wait("the settings are closed", lambda: not any(widget["name"].startswith("set_") and not widget["hidden"] for widget in espsim.fetch_tree()))
    rig.wait("its screen is its own again", lambda: verb("TREE").get("ok"), 20)


def works(rig, broker):
    paired_to_question(rig)
    check(rig.answered()["a"] == "allow", "an image without the question allows by the code alone")
    rig.certify(link.certificate(rig.public, rig.id))
    rig.message("done")
    check(rig.pair_last("done")["tag"] == link.contract.tag(rig.secret, "mcp-done", b"ok"), "the panel took the certificate")
    rig.welcome()
    status = rig.frame("status")
    check(status["permissions"] == ["screens"], f"it is connected with screens alone allowed ({status})")
    given = [rig.request("screen", SCREEN), rig.request("state", {"word": "Good evening"})]
    check(all(answer.get("ok") is True for answer in given), f"a screen and its state are shown ({given})")
    check((node("agent_text") or {}).get("text") == "Good evening", "its text is on the glass")
    mark = next((widget for widget in espsim.fetch_tree() if widget["emit"] == "mcp.open"), None)
    check(mark and mark["x"] >= 0 and mark["y"] >= 0 and mark["x"] + mark["w"] <= 320, "under the panel's own mark, all of it on the glass")
    sim("click", "agent_button")
    given = rig.frame("input")
    check(given.get("id") == "tea", f"a tap on it reaches the service ({given})")
    check(rig.request("state", {"word": "Good night"}).get("ok") is True and node("agent_text")["text"] == "Good night", "a state changes it")
    rig.client.publish(f"mcp/{rig.id}/dn", json.dumps(SCREEN).encode(), qos=1)
    frame = rig.down("clear", {}, send=False)
    rig.deliver(frame[:-6] + b"AAAAAA")
    time.sleep(3)
    check(node("agent_text"), "an unsigned message and a wrong signature change nothing")
    refused = rig.request("tool", {"tool": "panel_log", "args": {}})
    check(refused.get("ok") is False and refused.get("permission") == "logs", f"a tool nobody allowed is refused ({refused})")
    own_screen_alone(rig)
    sim("click", mark["name"]) if mark["name"] else espsim.tap(mark["x"] + mark["w"] // 2, mark["y"] + mark["h"] // 2)
    time.sleep(1)
    check(node("agent_text"), "a verb's tap on the mark does not leave the agent's screen")
    broker.stop()
    time.sleep(5)
    rig.sent.clear()
    broker.start()
    rig.welcome()
    rig.frame("status")
    check(True, "it comes back after the broker restarted")
    print("  stacks:", *re.findall(r"@@HEALTH.*", espsim.ask("HEALTH", r"@@HEALTH.*\}", 5.0) or ""))
    check(rig.request("remove", {}).get("ok") is True, "the access is taken back")
    rig.wait("the agent's screen is gone at the end of the access", lambda: not node("agent_text"))
    check(node("mcp_title"), "and the panel's own page is there")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last builds")
    parser.add_argument("--only", choices=("ask", "plain"))
    args = parser.parse_args()
    link.NOW = int(time.time())
    broker = Broker(Path("/etc/mosquitto/conf.d"))   # the one folder a node with an AppArmor profile lets Mosquitto read
    broker.start()
    atexit.register(broker.stop)
    atexit.register(sim, "stop")
    time.sleep(1)
    if broker.process.poll() is not None:
        sys.exit("qemu_mcp: Mosquitto did not start; /tmp/qemu-mcp-broker.log says why")
    for name, ask in (("mcp-ask", True), ("mcp-plain", False)):
        if args.only and name != f"mcp-{args.only}":
            continue
        if not args.no_build:
            build(name, broker.folder, ask)
        else:
            sim("build", "mcp-app", "mcp-link", "mqtt-link", "--name", name)
        boot()
        rig = NetRig()
        print(name)
        try:
            asks(rig) if ask else works(rig, broker)
        finally:
            sim("shot", f"/tmp/qemu-{name}.png")
            rig.client.loop_stop()
            rig.client.disconnect()
    print(f"qemu_mcp: {'FAIL' if fails else 'ok'} ({len(fails)} failed)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
