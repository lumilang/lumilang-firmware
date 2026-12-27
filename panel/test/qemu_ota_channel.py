#!/usr/bin/env python3
"""The Settings update channel on the booted esp32s3 bench, against an origin that serves two manifests (OTA-18).

    python3 panel/test/qemu_ota_channel.py [--work DIR] [--no-build] [--only switch|heap] [--without-channel]

The signed bench of qemu_ota_https.py (throwaway key A, the NIC, no PSRAM), its NVS holding `ota/ch=dev` and no pinned
address. The origin serves the development manifest and the stable one of the bench's set, each signed with key A.
`switch` proves: (a) an image signed by key B, offered by the development manifest, is refused by the panel that trusts
key A; (d) `FOLLOW STABLE` while the stable manifest is dark, or names an image for key B alone, leaves the panel on
development; (b) with an image of key A there it switches, the stable manifest's image installs and is kept, and the
panel asks that manifest from then on; (c) a key-B image offered there is still refused. Then, on the booted sheet, a
tap on the channel row asks for the Development confirm, and confirming it is refused while the console drives the
panel (DEV-41), the channel unchanged. (f) An image installed from development whose origin then goes dark is rolled
back, and the panel comes back on stable with the sheet saying the last try failed. (g) A panel booted with an address pinned reports `pinned`, its row asks for the unpin confirm,
and confirming it is refused while the console drives the panel, the pin kept. `heap` boots the bench with its origin pinned, opens the sheet and prints the internal heap before and
after; `--without-channel` builds it with PANEL_UPDATE_CHANNEL=0, where the row and the word are absent. Full lab only (a NIC). Exit 0 when every check passed.

@req OTA-18
"""
import argparse
import http.server
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "test"))
import qemu_ota_https as bench  # noqa: E402  - the signed bench, its throwaway keys and image stamping
from qemu_ota_https import Board, ORIGIN, KEPT, ROLLED, RUNNING_NUMBER, SIGNED_BUILD, check, imagefacts, stamped  # noqa: E402
from qemu_python import label_text  # noqa: E402
from settings_pages import TILE, row  # noqa: E402

DEV_MANIFEST = "firmware/firmware.json"
CHANNEL_SEEDED = ["ch,data,string,dev"]
OFF_SET = "otasigned-off"
OTA_STACK = 8192                            # panel_ota.c OTA_STACK
SHEET_TOP = TILE["updates"]                 # the entry the channel lives under, there with and without the option


STACK_NEVER_USED = []                       # the OTA task's stack margin, from every boot of this run


class Watched(Board):
    """The bench board, remembering the OTA task's stack margin its watch logged."""

    def stop(self):
        STACK_NEVER_USED.extend(int(found[1]) for line in self.log if (found := re.search(r"watch stack: (\d+) of", line)))
        super().stop()


class Origin(http.server.SimpleHTTPRequestHandler):
    """The work directory and two signed manifests: `manifests[path]` is (image, version, digest) or None, which
    answers 503; a digest makes the manifest name its image for that key alone."""
    manifests, gets, key = {}, {}, None

    def log_message(self, *args):
        pass

    def do_GET(self):
        name = self.path.lstrip("/")
        Origin.gets[name] = Origin.gets.get(name, 0) + 1
        if name not in Origin.manifests:
            return super().do_GET()
        offer = Origin.manifests[name]
        if not offer:
            self.send_error(503)
            return
        image, version, digest = offer
        manifest = {"version": version, "url": ORIGIN + image.name, "target": "esp32s3"}
        if digest:
            manifest["images"] = [{"digest": digest, "url": ORIGIN + image.name}]
        body = json.dumps(manifest, separators=(",", ":")) + "\n"
        body += f"{imagefacts.SIGNATURE_LINE}{imagefacts.sign_bytes(body.encode(), Origin.key)}\n"
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body.encode())


def reply(board, verb, pattern, timeout=30):
    """The console's answer to `verb`, the first line matching `pattern`, as its JSON after the tag when it has one."""
    board.send(verb)
    line = board.wait(pattern, timeout)
    if line and " {" in line:
        return json.loads(line[line.index(" {") + 1:])
    return line


def health(board):
    return reply(board, "HEALTH", r"^@@HEALTH ") or {}


def command(board, line):
    board.send(line)
    return board.wait(r"^@@(OK|ERR)", 15)


def open_sheet(board):
    """The sheet dragged down from the top edge; True once its first row is in the tree."""
    size = reply(board, "INFO", r"^@@INFO ")
    width, height = size["w"], size["h"]
    for _ in range(3):   # a swipe the panel's gesture strip misses is made again
        command(board, f"SWIPE {width // 2} 1 {width // 2} {height * 3 // 4} 600")   # timed by the panel: a MOVE per step coalesces under QEMU
        for _ in range(5):
            board.drain(2)
            if any(f'"name":"{SHEET_TOP}"' in line for line in board.tree()):
                return True
    return False


def touch(board, node_id):
    """Brings `node_id` into view, which the sheet loses at each redraw, and taps it."""
    seen = reply(board, f"SCROLLTO {node_id}", r"^@@(SCROLLTO \{|ERR)")
    if not isinstance(seen, dict) or not seen.get("visible"):
        return False
    command(board, f"TAP {seen['tap_x']} {seen['tap_y']}")
    board.wait(r"^@@TAPEND", 15)
    board.drain(2)
    return True


def open_updates(board):
    """Settings, then Updates."""
    return open_sheet(board) and touch(board, TILE["updates"])


def channel_row(board):
    """The id of the Updates page's channel row, or None in a build without the option."""
    nodes = [json.loads(line.split(" ", 1)[1]) for line in board.tree() if line.startswith("@@W {")]
    return row(nodes, "Update channel")


def image(work, stem, name, number, key):
    """The signed bench's image as version `stem.name`, build `number`, signed with the PEM at `key`: (path, version)."""
    return stamped(work / "signed.bin", work / f"app-{name}.bin", f"{stem}.{name}", number, key)


def stable_path(stem):
    return f"sets/{stem.split('+', 1)[1]}/stable/firmware.json"


def refusal(board, version, why, said):
    line = board.wait(rf"{re.escape(version)} refused: ", 600)
    check(line is not None and why in line, f"{said}: refused ({line.split('refused: ')[1] if line else 'no refusal seen'})")
    board.drain(3)


def follow_stable(board, said):
    answer = reply(board, "FOLLOW STABLE", r"^@@(FOLLOW|ERR)")
    check(isinstance(answer, dict) and answer.get("ch") in ("dev", "stable"), f"{said}: the console takes FOLLOW STABLE ({answer})")


def stays_on_development(board, said, why):
    line = board.wait(r"not switching to the stable channel", 120)
    check(line is not None and why in line, f"{said}: the switch is not made ({line.split(': ')[-1] if line else 'no word'})")
    check(health(board).get("ch") == "dev", f"{said}: the panel still reports development")


def switch(work, keys):
    stem = (work / "signed.bin").read_bytes()[bench.plugc.VERSION_FIELD].split(b"\0")[0].decode().rsplit(".", 1)[0]
    stable = stable_path(stem)
    Origin.key = keys["a"].read_text()
    running, foreign, own, foreign_stable = (image(work, stem, "c1", RUNNING_NUMBER, keys["a"]), image(work, stem, "c2", RUNNING_NUMBER + 1, keys["b"]),
                                             image(work, stem, "c3", RUNNING_NUMBER + 1, keys["a"]), image(work, stem, "c4", RUNNING_NUMBER + 2, keys["b"]))
    foreign_digest = imagefacts.image_key(foreign[0].read_bytes())
    check(foreign_digest is not None and foreign_digest != imagefacts.image_key(own[0].read_bytes()), "the two throwaway keys sign two different images")
    flash = bench.flash_image(work, running[0], SIGNED_BUILD, CHANNEL_SEEDED)
    Origin.manifests = {DEV_MANIFEST: (*foreign, None), stable: None}
    board = Watched(flash, psram=False)
    try:
        check(board.running(300) == running[1], "the bench boots c1 on the development channel and starts the watch")
        check(health(board).get("ch") == "dev", "the console reports the channel it follows: dev")
        print("a. the development manifest offers an image signed by key B: this panel trusts key A", flush=True)
        refusal(board, foreign[1], "not signed by this panel's key", "a")
        print("d. a switch whose manifest gives nothing installable leaves the channel where it was", flush=True)
        asked = Origin.gets.get(stable, 0)
        follow_stable(board, "dark")
        stays_on_development(board, "dark", "the update page gave no usable answer")
        check(Origin.gets.get(stable, 0) == asked + 1, "dark: the stable manifest was asked once")
        Origin.manifests[stable] = (*foreign_stable, foreign_digest)
        follow_stable(board, "key B only")
        stays_on_development(board, "key B only", "nothing published for this panel")
        print("b. a manifest with an image of key A: the switch is made, that image installs and is kept", flush=True)
        Origin.manifests[stable] = (*own, None)
        follow_stable(board, "found")
        check(board.wait(r"now following the stable channel", 120) is not None, "found: the switch is made")
        on_dev = Origin.gets.get(DEV_MANIFEST, 0)
        check(bench.installed(board, own[1]), "found: the stable manifest's image installed and booted")
        check(board.wait(KEPT, 300) is not None, "found: it was kept once the stable origin answered")
        check(board.wait(rf"build floor raised to {RUNNING_NUMBER + 1}\b", 120) is not None, "found: and its build number became the floor")
        check(health(board).get("ch") == "stable", "found: the panel reports stable after the restart")
        print("c. the same manifest then offers an image signed by key B: still refused after the switch", flush=True)
        board.stop()
        Origin.manifests[stable] = (*foreign_stable, None)
        board = Watched(flash, psram=False)
        check(board.running(300) == own[1], "the next boot is the image the switch installed")
        refusal(board, foreign_stable[1], "not signed by this panel's key", "c")
        check(Origin.gets.get(DEV_MANIFEST, 0) == on_dev, "the development manifest was not asked once the channel was stable")
        sheet(board)
    finally:
        board.stop()
        (work / "console-channel.log").write_text("\n".join(board.log) + "\n")


def rollback(work, keys):
    print("f. an image installed from development whose origin goes dark is rolled back, and the panel returns to stable", flush=True)
    stem = (work / "signed.bin").read_bytes()[bench.plugc.VERSION_FIELD].split(b"\0")[0].decode().rsplit(".", 1)[0]
    running, own = image(work, stem, "c1", RUNNING_NUMBER, keys["a"]), image(work, stem, "c3", RUNNING_NUMBER + 1, keys["a"])
    flash = bench.flash_image(work, running[0], SIGNED_BUILD, CHANNEL_SEEDED)
    Origin.manifests = {DEV_MANIFEST: (*own, None), stable_path(stem): None}
    board = Watched(flash, psram=False)
    try:
        check(bench.installed(board, own[1]), "the development manifest's image installed and booted")
        Origin.manifests[DEV_MANIFEST] = None
        check(board.wait(ROLLED, 600) is not None, "it did not confirm in time and was rolled back")
        check(board.running(300) == running[1], "the earlier image came back")
        check(any("back on the stable channel" in line for line in board.log), "and the panel says it is back on the stable channel")
        found = health(board)
        check(found.get("ch") == "stable" and found.get("rolled_back") == own[1], f"the console reports stable and the rolled-back version ({found.get('ch')}, {found.get('rolled_back')})")
        check(open_updates(board), "Updates opens")
        check((label_text(board.tree(), "set_note") or "").startswith("The last try failed"), "and says the last try failed")
    finally:
        board.stop()
        (work / "console-rollback.log").write_text("\n".join(board.log) + "\n")


def sheet(board):
    print("e. the sheet: the row asks for the confirm, and the confirm is refused while the console drives the panel", flush=True)
    closed = health(board).get("heap_int")
    check(open_sheet(board), "the sheet opens")
    print(f"  heap_int [QEMU esp32s3, signed bench, sheet closed -> open]: {closed} -> {health(board).get('heap_int')}")
    check(touch(board, TILE["updates"]) and touch(board, channel_row(board)), "Updates opens and its channel row can be tapped")
    words = label_text(board.tree(), "ask_why") or ""
    check(words.startswith("Development firmware is unreviewed"), f"the tap on Production asks first ({words[:60]!r})")
    check(touch(board, "ask_yes"), "the confirm can be tapped")
    note = label_text(board.tree(), "set_note")
    check(note == "an agent controls this panel", f"confirming Development is refused while the console drives the panel ({note!r})")
    check(health(board).get("ch") == "stable", "and the channel is still stable")


def pinned(work, keys):
    print("g. a pinned panel: the row asks, and the confirm is refused while the console drives the panel", flush=True)
    stem = (work / "signed.bin").read_bytes()[bench.plugc.VERSION_FIELD].split(b"\0")[0].decode().rsplit(".", 1)[0]
    running = image(work, stem, "c1", RUNNING_NUMBER, keys["a"])
    Origin.manifests = {}
    board = Watched(bench.flash_image(work, running[0], SIGNED_BUILD, [f"url,data,string,{ORIGIN}{stable_path(stem)}"]), psram=False)
    try:
        check(board.wait(r"^@@READY", 300) is not None, "the bench boots with an address pinned")
        check(health(board).get("ch") == "pinned", "the console reports pinned")
        check(open_updates(board) and touch(board, channel_row(board)), "Updates opens and the channel row is tapped")
        words = label_text(board.tree(), "ask_why") or ""
        check(words.startswith("This panel follows ") and "/stable/firmware.json" in words, f"the tap asks first ({words!r})")
        check(touch(board, "ask_yes"), "the confirm can be tapped")
        note = label_text(board.tree(), "set_note")
        check(note == "an agent controls this panel", f"confirming is refused while the console drives the panel ({note!r})")
        check(health(board).get("ch") == "pinned", "and the pin is kept")
    finally:
        board.stop()
        (work / "console-pinned.log").write_text("\n".join(board.log) + "\n")


def heap(work, keys, fresh, channel):
    """A fresh boot at idle, then the sheet open: the internal heap each time, for the build with or without the channel."""
    built = bench.SIGNED_BUILD if channel else bench.SIGNED_BUILD.parents[1] / OFF_SET / "build"
    if fresh and not channel:
        environment = {key: value for key, value in os.environ.items() if key != "PANEL_OTA_DEV_KEY"}
        environment.update(PANEL_SIM="1", PANEL_PSRAM="0", PLUG_LINK="openeth", PANEL_STORE_ORIGIN=ORIGIN,
                           PANEL_OTA_KEY=keys["a"].read_text(), PANEL_UPDATE_CHANNEL="0")
        subprocess.run([sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "mqtt-link",
                        "--name", OFF_SET], cwd=ROOT, env=environment, check=True)
    Origin.manifests = {}
    flash = bench.flash_image(work, built / "panel.bin", built)   # the origin pinned, so the watch runs with and without the option
    board = Watched(flash, psram=False)
    try:
        check(board.wait(r"^@@READY", 300) is not None, f"the bench ({'with' if channel else 'without'} the channel option) boots")
        board.drain(60)
        closed = health(board).get("heap_int")
        check(open_sheet(board), "the sheet opens")
        board.drain(5)
        opened = health(board)
        print(f"  heap_int [QEMU esp32s3, no PSRAM, {'ON' if channel else 'OFF'} build, idle 60 s after boot], "
              f"sheet closed -> open: {closed} -> {opened.get('heap_int')} B; heap_int_min {opened.get('heap_int_min')} B")
        shown = touch(board, TILE["updates"]) and channel_row(board) is not None
        check(shown == channel, f"the row is on Updates exactly when the option is built ({shown})")
        answer = reply(board, "FOLLOW STABLE", r"^@@(FOLLOW|ERR)")
        known = not (isinstance(answer, str) and "FOLLOW takes HOLD, RELEASE or nothing" in answer)
        check(known == channel, f"and the console knows the word STABLE exactly then ({answer})")
    finally:
        board.stop()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--work", default="/tmp/qemu_ota_https", help="shared with qemu_ota_https.py: its keys and signed build")
    parser.add_argument("--no-build", action="store_true", help="reuse the build already in the set directory")
    parser.add_argument("--only", choices=("switch", "heap"), default="switch")
    parser.add_argument("--without-channel", action="store_true", help="with --only heap: the build with PANEL_UPDATE_CHANNEL=0")
    args = parser.parse_args()
    work = Path(args.work)
    server = bench.serve(work, Origin)
    try:
        keys = bench.signed_build(work, not args.no_build and not args.without_channel)   # the channel build; the other needs it for the keys
        if args.only == "switch":
            switch(work, keys)
            rollback(work, keys)
            pinned(work, keys)
        else:
            heap(work, keys, not args.no_build, not args.without_channel)
    finally:
        server.shutdown()
    if STACK_NEVER_USED:
        print(f"  OTA task stack never used [QEMU esp32s3, all boots of this run, of {OTA_STACK} B]: least {min(STACK_NEVER_USED)} B", flush=True)
    print(f"qemu ota channel: {'FAILED ' + str(len(bench.fails)) if bench.fails else 'ok'}", flush=True)
    return 1 if bench.fails else 0


if __name__ == "__main__":
    sys.exit(main())
