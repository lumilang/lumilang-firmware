#!/usr/bin/env python3
"""A person's own MQTT server, from the panel's glass to a design on it: a real Mosquitto with a user and a password, the
panel's own code as a Linux process (plugin/host/live_panel.py, an emulator and no board), and mosquitto_pub.

    python3 panel/test/own_server_live.py --panel FILE [--size 320x240] [--language en] [--out DIR]

The steps: the MQTT tile, the address, the user and the password; the waiting screen names the topic; a design, a value and
a tap; a restart of the server and of the panel; a wrong password; a server with no login. Then what that server may not
do: each topic docs/mqtt.md closes to it is sent and nothing answers. No log line has the password. --out keeps pictures.
FILE is live_panel.py's --out. Lab only (mosquitto, mosquitto_pub, mosquitto_sub).

@req UI-216 @req SEC-72 @req PLG-196
"""
import argparse
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

USER, PASSWORD = "home", "kitchen-2027"
DESIGN = {"lumilang": 1, "id": "kitchen",
          "classes": {"key": {"background-color": "accent", "border-radius": "2mm"}, "ink": {"color": "on-accent"}},
          "root": {"type": "col", "width": "fill", "height": "fill", "justify": "center", "align": "center", "gap": "3mm", "children": [
              {"type": "label", "id": "temp", "text": "Kitchen {temp} °C"},
              {"type": "row", "id": "light", "class": "key", "align": "center", "justify": "center", "width": "40mm", "height": "12mm", "on": {"tap": {"emit": "light.toggle"}},
               "children": [{"type": "label", "class": "ink", "text": "{light ? 'Light on' : 'Light off'}"}]}]}}
CLOSED = {"ctrl": "HEALTH", "update": '{"version":"9.9.9"}', "confirm": "1", "brightness": "40", "config/power": '{"mode":"battery"}',
          "config/time": '{"posix":"UTC0"}', "out/relay": "1", "claim": '{"adopted":true}', "login": '{"password":"x"}', "adopt": "{}", "verify": "{}"}


class Server:
    """Mosquitto with one account; `start` again after `stop` keeps what was retained."""

    def __init__(self, folder):
        self.folder = Path(folder)
        with socket.create_server(("127.0.0.1", 0)) as free:
            self.port = free.getsockname()[1]
        accounts, config = self.folder / "accounts", self.folder / "mosquitto.conf"
        subprocess.run(["mosquitto_passwd", "-b", "-c", str(accounts), USER, PASSWORD], check=True)
        accounts.chmod(0o644)
        config.write_text(f"listener {self.port} 127.0.0.1\npassword_file {accounts}\nallow_anonymous false\n"
                          f"persistence true\npersistence_location {self.folder}/\n"
                          f"user {os.environ.get('USER') or 'root'}\n")
        self.arguments = [os.environ.get("MOSQUITTO", "mosquitto"), "-c", str(config)]
        self.process = None
        self.start()

    def start(self):
        self.process = subprocess.Popen(self.arguments, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(0.5)

    def stop(self):
        self.process.terminate()
        self.process.wait()

    def login(self):
        return ["-h", "127.0.0.1", "-p", str(self.port), "-u", USER, "-P", PASSWORD]

    def publish(self, topic, message, *flags):
        subprocess.run(["mosquitto_pub", *self.login(), "-q", "1", "-t", topic, "-m", message, *flags], check=True)

    def hear(self, topic, seconds, while_listening=lambda: None):
        """The `topic payload` lines that arrive in `seconds`; what was retained before is left out."""
        listener = subprocess.Popen(["mosquitto_sub", *self.login(), "-R", "-v", "-t", topic, "-W", str(seconds)],
                                    stdout=subprocess.PIPE, text=True)
        time.sleep(0.5)
        while_listening()
        return listener.communicate()[0].splitlines()


class Panel:
    def __init__(self, options, folder, log):
        environment = os.environ | {"CAP_KEEP_DIR": str(folder), "PANEL_SEED": "kitchen", "PANEL_LANGUAGE": options.language}
        Path(folder).mkdir(exist_ok=True)
        self.options, self.lines, self.log = options, [], log
        self.process = subprocess.Popen([options.panel, *options.size.split("x"), "rect"], env=environment, bufsize=0,
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        threading.Thread(target=self.read, daemon=True).start()
        self.until(lambda: any("@@LIVE" in line for line in self.lines), 20)

    def read(self):
        for line in self.process.stdout:
            self.lines.append(line.decode("utf-8", "replace").rstrip())
            self.log.append(self.lines[-1])

    def until(self, true, seconds):
        end = time.time() + seconds
        while time.time() < end:
            if true():
                return True
            time.sleep(0.1)
        return False

    def command(self, line):
        before = len(self.lines)
        self.process.stdin.write((line + "\n").encode())
        self.until(lambda: any("@@DONE" in said for said in self.lines[before:]), 15)
        return self.lines[before:]

    def tree(self):
        return "\n".join(self.command("tree"))

    def shows(self, *words, seconds=20):
        return self.until(lambda: all(word in self.tree() for word in words), seconds)

    def tap(self, name):
        """A finger on the middle of the node with that id; False when none is on the glass."""
        found = [json.loads(line.split(" ", 1)[1]) for line in self.command("tree") if f'"name":"{name}"' in line]
        if not found or found[0].get("hidden"):
            return False
        x, y, w, h = (found[0][key] for key in "xywh")
        self.command(f"tap {x + w // 2} {y + h // 2}")
        time.sleep(0.5)
        return True

    def picture(self, name):
        if self.options.out:
            self.command(f"shot {self.options.out}/{name}.png")

    def end(self):
        self.process.kill()
        self.process.wait()


HA_TILE, MQTT_TILE = "open_lumilang-remote_home-assistant", "open_lumilang-remote_mqtt"
WORDS = {"en": {"none": "No MQTT server yet", "waits": "Waiting for a design", "plain": "not encrypted", "refused": "Refused by the server",
                "plain_password": "Not encrypted"},
         "de": {"none": "Noch kein MQTT-Server", "waits": "Wartet auf ein Design", "plain": "nicht verschlüsselt", "refused": "Vom Server abgelehnt",
                "plain_password": "Nicht verschlüsselt"}}


class Steps:
    def __init__(self, options, work):
        self.options, self.work, self.failed, self.log = options, work, 0, []
        self.server = Server(work)
        self.words = WORDS[options.language]

    def check(self, true, what):
        print(f"{'ok  ' if true else 'FAIL'}  {what}")
        self.failed += not true

    def panel(self, kept="kept"):
        return Panel(self.options, self.work / kept, self.log)

    def to_the_home_screen(self, panel):
        self.check(panel.shows("pair_skip", seconds=40), "a panel with no server asks for one")
        panel.tap("pair_skip")
        panel.tap("pair_go")
        self.check(panel.shows(HA_TILE, MQTT_TILE), "the home screen has both tiles")

    def type_server(self, panel, user, password):
        """From the MQTT tile to the kept server; the panel then restarts, which here ends its screen task."""
        panel.tap(MQTT_TILE)
        self.check(panel.shows(self.words["none"]), "the MQTT tile opens its own first screen")
        panel.picture("03-no-server")
        self.check(panel.tap("wait_pair") and panel.shows("pair_address"), "its key opens the address field")
        panel.picture("04-address")
        panel.command(f"enter 127.0.0.1:{self.server.port}")
        panel.picture("05-user")
        panel.command(f"enter {user}")
        if user:
            self.check(panel.shows(self.words["plain_password"]), "the password is asked for, and that it is not encrypted is said")
            panel.picture("06-password")
            panel.command(f"enter {password}")
        time.sleep(1)
        panel.end()

    def set_up(self):
        panel = self.panel()
        panel.picture("01-first")
        self.to_the_home_screen(panel)
        panel.picture("02-home")
        self.type_server(panel, USER, PASSWORD)

    def design(self):
        """A design, a value and a tap; the topic is the one the waiting screen says."""
        panel = self.panel()
        found = None
        if panel.shows("/dn/lumilang/doc", seconds=40):
            found = re.search(r"disp/([0-9a-f]+)/dn/lumilang/doc", panel.tree())
        self.check(found, "the waiting screen names the topic")
        if not found:
            panel.picture("07-failed")
            return None, panel
        identity = found[1]
        self.check(self.words["waits"] in panel.tree() and self.words["plain"] in panel.tree(), "and says that the connection is not encrypted")
        panel.picture("07-waiting")
        down = f"disp/{identity}/dn/lumilang"
        self.server.publish(f"{down}/state", '{"temp":21.5,"light":0}', "-r")
        self.server.publish(f"{down}/doc", json.dumps(DESIGN), "-r")
        self.check(panel.shows("Kitchen 21.5 °C"), "a published design is on the glass")
        panel.picture("08-design")
        self.server.publish(f"{down}/patch", '{"temp":22}')
        self.check(panel.shows("Kitchen 22 °C"), "a value changes it")
        heard = self.server.hear(f"disp/{identity}/up/lumilang/emit", 4, lambda: panel.tap("light"))
        self.check(any('"v":"light.toggle"' in line for line in heard), f"a tap comes back ({heard})")
        return identity, panel

    def closed(self, identity, panel):
        """Each closed topic, sent by the server the panel is connected to."""
        def send():
            for leaf, message in CLOSED.items():
                self.server.publish(f"disp/{identity}/dn/{leaf}", message)
        quiet = ("/up/ctrl", "/up/update", "/up/confirm", "/up/brightness", "/up/power", "/up/outputs")
        heard = [line[:120] for line in self.server.hear(f"disp/{identity}/up/#", 5, send) if line.split(" ")[0].endswith(quiet)]
        self.check(not heard, f"no closed topic is answered ({heard})")
        self.check("Kitchen 22 °C" in panel.tree(), "and the design stays")

    def restarts(self, identity, panel):
        self.server.stop()
        time.sleep(3)
        self.server.start()
        down = f"disp/{identity}/dn/lumilang/patch"

        def back():
            self.server.publish(down, '{"temp":23}')
            time.sleep(1)
            return "Kitchen 23 °C" in panel.tree()
        self.check(panel.until(back, 60), "after a restart of the server values arrive again")
        panel.end()
        panel = self.panel()
        self.check(panel.shows("Kitchen 21.5 °C", seconds=40), "after a restart of the panel the retained design is back")
        panel.end()

    def refused(self):
        panel = self.panel("wrong")
        self.to_the_home_screen(panel)
        self.type_server(panel, USER, "not-it")
        panel = self.panel("wrong")
        self.check(panel.shows(self.words["refused"], "wait_pair", seconds=40), "a wrong password is said, with a key to change it")
        panel.picture("09-refused")
        self.check(panel.tap("wait_pair") and panel.shows("pair_address"), "the key opens the address field again")
        panel.end()

    def run(self):
        self.set_up()
        identity, panel = self.design()
        if identity:
            self.closed(identity, panel)
            self.restarts(identity, panel)
        else:
            panel.end()
        self.refused()
        self.server.stop()
        self.check(not any(PASSWORD in line or "not-it" in line for line in self.log), "no log line has a password")
        if self.options.out:
            (Path(self.options.out) / "log.txt").write_text("\n".join(self.log))
        return self.failed


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--panel", required=True, help="the binary plugin/host/live_panel.py --out wrote")
    parser.add_argument("--size", default="320x240")
    parser.add_argument("--language", default="en", choices=sorted(WORDS))
    parser.add_argument("--out", help="a folder for pictures and the log")
    options = parser.parse_args()
    if options.out:
        shutil.rmtree(options.out, ignore_errors=True)
        Path(options.out).mkdir(parents=True)
    with tempfile.TemporaryDirectory() as work:
        failed = Steps(options, Path(work)).run()
    print(f"own server on a live panel: {failed} failures")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
