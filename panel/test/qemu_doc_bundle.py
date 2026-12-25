#!/usr/bin/env python3
"""Screens sent as bundles over MQTT draw what their plain text draws, on the booted panel against a broker this
process runs: the announce says `doc_bundle`; each screen is sent plain, then in a bundle of one entry deflated with a
4 KB window, then plain again, and the screendumps are the same pixels; a bundle refused `no_memory` (the largest, on a
chip without PSRAM) is followed by its plain text, as a sender must, and that is drawn; one deflated with a 32 KB window
and a corrupt one are refused and the screen stays; with `--guard` (a
PANEL_CRASH_TEST=1 image) a document that crashed the panel twice sent as a bundle is barred, its plain text too.
`--s3` runs the same on esp32s3 with quad PSRAM under qemu-system-xtensa, which has no readable screen: there the widget
tree dumps are compared instead of the pixels.

Full lab:

    python3 panel/test/qemu_doc_bundle.py [--no-build] [--guard | --s3] [--name SET]

Each line `@@DOCPEAK` an image measuring heap peaks prints (a local patch, not in the tree) is copied to the output.
@req FMT-34
@req SEC-22
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from qemu_mqtt_id import ACCOUNT, ROOT, build as build_c3  # noqa: E402  - and panel/tools on the path
sys.path.insert(0, str(ROOT / "tools" / "lumilangpack"))
import espsim  # noqa: E402
from lumibundle import Entry, pack  # noqa: E402
from mqtt_recorder import Recorder  # noqa: E402
from qemu_setup_door import check, fails, sim  # noqa: E402

SCREENS = ["parking_hud/parking_hud", "haring_house/haring_house", "monet_house/monet_house"]


def build(name, port, guard, s3):
    """The image against this process's broker; no store or firmware origin it could reach."""
    os.environ.update(PANEL_STORE_ORIGIN="http://10.0.2.2:1/", PANEL_FIRMWARE_ORIGIN="http://10.0.2.2:1/")
    if guard:
        os.environ["PANEL_CRASH_TEST"] = "1"
    if not s3:
        build_c3(name, port)
        return
    uri = f"mqtt://10.0.2.2:{port}"
    environment = dict(os.environ, PLUG_LINK="openeth", MQTT_LINK_URI=uri, MQTT_LINK_ID=ACCOUNT, MQTT_LINK_PASS="recorder",
                       PANEL_MQTT_URI=uri, PANEL_MQTT_USER=ACCOUNT, PANEL_MQTT_PASS="recorder",
                       PANEL_SIM="1", PANEL_PSRAM="quad", PANEL_TREE_DUMP="1")
    shutil.rmtree(ROOT / "panel" / "sets" / "esp32s3" / name, ignore_errors=True)   # CMake reads the environment once
    subprocess.run([sys.executable, str(ROOT / "plugin" / "plugc.py"), "--target", "esp32s3", "build", "launcher",
                    "mqtt-link", "lumilang-remote", "--name", name], check=True, env=environment)


class Console:
    """The esp32c3 under espsim: its serial log, and screendumps."""

    log_size = staticmethod(espsim.log_size)
    log_since = staticmethod(espsim.log_since)

    def shot(self, path):
        time.sleep(3)   # the first frames and any image decode settle
        subprocess.run(["espsim", "shot", str(path)], check=True, stdout=subprocess.DEVNULL)
        return path.read_bytes()


class XtensaConsole:
    """The esp32s3 under qemu-system-xtensa with 8 MB of PSRAM: its console, and widget tree dumps for screendumps."""

    def __init__(self, name):
        from qemu_python import Panel as Machine, merged
        self.machine = Machine(merged(ROOT / "panel" / "sets" / "esp32s3" / name / "build"), icount=None)

    def log_size(self):
        self.machine.drain(0.2)
        return len(self.machine.log)

    def log_since(self, start):
        return "\n".join(self.machine.log[start:])

    def shot(self, path):
        time.sleep(3)
        path = path.with_suffix(".tree")
        path.write_text("\n".join(self.machine.tree()))
        return path.read_bytes()

    def stop(self):
        self.machine.stop()


def minified(path):
    return json.dumps(json.loads(path.read_text()), separators=(",", ":"), ensure_ascii=False).encode()


def wait(condition, timeout):
    deadline = time.time() + timeout
    while time.time() < deadline:
        found = condition()
        if found:
            return found
        time.sleep(0.5)
    return None


class Panel:
    def __init__(self, recorder):
        self.recorder = recorder
        self.ident = ""

    def published(self, leaf):
        return [payload for topic, payload in list(self.recorder.messages) if topic == f"disp/{self.ident}/{leaf}"]

    def subscribed(self):
        topics = [topic for kind, _, topic in list(self.recorder.events) if kind == "subscribe"]
        found = [topic for topic in topics if topic.endswith("/dn/lumilang/doc")]
        if found:
            self.ident = found[-1].split("/")[1]
        return bool(found)

    def send(self, leaf, payload):
        """`payload` on dn/<leaf>; the next report on up/lumilang/report after it, or None."""
        before = len(self.published("up/lumilang/report"))
        self.recorder.deliver(f"disp/{self.ident}/dn/{leaf}", payload)
        reports = wait(lambda: self.published("up/lumilang/report")[before:], 90)
        return json.loads(reports[-1]) if reports else None


def peaks(console, start):
    for line in re.findall(r"@@DOCPEAK \{[^\n]*\}", console.log_since(start)):
        print("   ", line)


def same_pixels(panel, console, out, psram):
    shot = console.shot
    for screen in SCREENS:
        path = ROOT / "lumilang" / "examples" / f"{screen}.lumi.json"
        state = path.with_name(path.name.replace(".lumi.json", ".state.json"))
        text = minified(path)
        bundle = pack([Entry("doc", "document", text, "deflate4k")])
        name = Path(screen).name
        print(f"  {name}: {len(text)} B minified, {len(bundle)} B as a bundle")
        if state.exists():
            panel.send("lumilang/state", minified(state))
        start = console.log_size()
        plain = panel.send("lumilang/doc", text)
        plain_shot = shot(out / f"{name}-plain.png")
        packed = panel.send("lumilang/doc", bundle)
        packed_shot = shot(out / f"{name}-bundle.png")
        again = panel.send("lumilang/doc", text)   # each arm now replaces the same screen, so their peaks compare
        again_shot = shot(out / f"{name}-plain-again.png")
        peaks(console, start)
        short = not psram and packed and packed.get("why") == "no_memory"   # FMT-34's note: the decoder's RAM on top
        for what, report in (("the plain text", plain), ("the bundle", packed), ("the plain text again", again)):
            if short and report is packed:
                print(f"  note  {name}: the bundle is refused no_memory, so the sender sends the plain text ({report})")
            else:
                check(report and report.get("t") == "built", f"{name}: {what} is built ({report})")
        drawn = plain_shot == again_shot if short else plain_shot == packed_shot == again_shot
        check(drawn, f"{name}: every form that is built draws the same pixels")
        if screen == SCREENS[0]:
            small, wide = bundle, pack([Entry("doc", "document", text, "deflate")])
    corrupt = bytearray(small)
    corrupt[-1] ^= 1
    panel.send("lumilang/doc", small)
    before = shot(out / "before-refusal.png")
    for what, payload in (("whose digest is wrong", bytes(corrupt)), ("deflated with a 32 KB window", wide)):
        refused = panel.send("lumilang/doc", payload)
        check(refused and refused.get("why") == "bundle_corrupt", f"a bundle {what} is refused ({refused})")
        check(shot(out / "after-refusal.png") == before, "and the screen stays")


def cut_match(panel, console, out):
    """A repeat 5,000 bytes back that the decoder's full window cuts: refused, never drawn as other bytes."""
    unique = "".join(hashlib.sha256(str(seed).encode()).hexdigest() for seed in range(80))
    head = '{"lumilang":1,"id":"cut","root":{"type":"col","children":[{"type":"label","text":"'
    text = (head + unique[:5000] + unique[:200] + '"}]}}').encode()   # the window is full at 5,120, inside the repeat
    before = console.shot(out / "before-cut.png")
    refused = panel.send("lumilang/doc", pack([Entry("doc", "document", text, "deflate")]))
    check(refused and refused.get("why") == "bundle_corrupt", f"a match the window cuts from too far back is refused ({refused})")
    check(console.shot(out / "after-cut.png") == before, "and the screen stays")


def guard(panel, recorder):
    """Two crashes with the document up as a bundle; then the bundle and its plain text are barred."""
    doc = minified(ROOT / "lumilang" / "examples" / "parking_hud" / "parking_hud.lumi.json")
    bundle = pack([Entry("doc", "document", doc, "deflate4k")])
    for strike in (1, 2):
        check(panel.send("lumilang/doc", bundle) is not None, f"strike {strike}: the bundle goes up")
        time.sleep(1)
        start = espsim.log_size()
        espsim.send("CRASH abort")
        check(bool(espsim.wait_for(r"@@READY", start, 120.0)), f"strike {strike}: the panel restarts after a crash")
        recorder.events.clear()
        check(bool(wait(panel.subscribed, 120)), "and subscribes again")
    for what, payload in (("the bundle", bundle), ("its plain text", doc)):
        start = espsim.log_size()
        panel.recorder.deliver(f"disp/{panel.ident}/dn/lumilang/doc", payload)
        check(bool(espsim.wait_for(r"barred", start, 60.0)), f"the third time {what} is barred, not put up")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--guard", action="store_true", help="also the document guard (a PANEL_CRASH_TEST=1 image)")
    parser.add_argument("--s3", action="store_true", help="esp32s3 with PSRAM under qemu-system-xtensa, trees for pixels")
    parser.add_argument("--name", default="docbundle")
    parser.add_argument("--out", default="/tmp/qemu_doc_bundle", help="where the screendumps go")
    args = parser.parse_args()
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    recorder = Recorder(18832)
    recorder.start()
    if args.guard and args.s3:
        parser.error("--guard runs on the esp32c3, whose RTC memory keeps the strikes")
    if not args.no_build:
        build(args.name, recorder.port, args.guard, args.s3)
    if args.s3:
        console = XtensaConsole(args.name)
    else:
        console = Console()
        sim("stop")
        espsim.blank_nvs()
        sim("restart")
    panel = Panel(recorder)
    check(bool(wait(panel.subscribed, 240)), "the panel subscribes to its document topic")
    announce = wait(lambda: panel.published("up/announce"), 30)
    check(bool(announce) and '"doc_bundle"' in announce[-1].decode(), "its announce says it reads a bundled document")
    if not fails:
        same_pixels(panel, console, out, args.s3)
        cut_match(panel, console, out)
    if args.guard and not fails:
        guard(panel, recorder)
    console.stop() if args.s3 else sim("stop")
    recorder.stop()
    print(f"qemu_doc_bundle: {'FAIL' if fails else 'ok'} ({len(fails)} failed)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
