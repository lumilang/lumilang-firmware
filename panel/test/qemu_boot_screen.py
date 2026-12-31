#!/usr/bin/env python3
"""The boot screen in QEMU esp32c3: up from the first frame while lumilang-remote reaches a broker that has not
answered yet, its version line filled, its status line empty at first and naming the wait once the start takes long, its
firefly moving; then the first screen replaces it once the
broker (a recorder in this process, reached as 10.0.2.2) answers. Booted again with the host cut off, it gives way to
the app's own view after the server limit, and a tap on it opens the settings sheet. The bench's wired link always comes
up, so a join that fails is panel/test/test_boot_screen.c's alone.

Full lab for `--shots` (a tinylab has no pixels):

    python3 panel/test/qemu_boot_screen.py [--no-build] [--shots DIR]

@req UI-210
"""
import argparse
import os
import re
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from qemu_mqtt_id import build   # first: it puts panel/tools on the path
from qemu_setup_door import check, fails, sim
from mqtt_recorder import Recorder
import espsim


WAITS = "Connecting to Home Assistant…"


def text(widget):
    """The widget's text on the glass, or '' when it is not up."""
    answer = subprocess.run(["espsim", "text", widget], capture_output=True, text=True)
    return answer.stdout.strip() if answer.returncode == 0 else ""


def gave_way():
    """The panel's own word that the boot screen has ended; a widget that could not be read proves no absence."""
    return "the boot screen gives way" in espsim.log_since(0)


def shot(directory, name):
    """A screenshot's bytes, kept in `directory` when one was given."""
    path = Path(directory or "/tmp") / f"boot-{name}.png"
    sim("shot", str(path))
    return path.read_bytes()


def boot(network):
    """A fresh boot of the last build, with the host reachable or cut off."""
    os.environ["SIM_NET"] = "user" if network else "user,restrict=on"
    sim("stop")
    sim("start")
    sim("wait-boot", "--timeout", "180")


def wait_until(predicate, seconds):
    deadline = time.time() + seconds
    while time.time() < deadline:
        if predicate():
            return True   # one read: a second may come after the next change, or fail on a busy host
        time.sleep(1)
    return predicate()


def offline():
    """No server: the server limit hands the glass to the app's own view, and a tap before it opens settings."""
    boot(network=False)
    check(text("version") and not text("wait_title"), "with no server the boot screen is up first")
    check(wait_until(lambda: text("wait_title"), 40) and gave_way(), "past the server limit the app's own view replaces it")
    boot(network=False)
    sim("click", "boot_face")
    check(wait_until(lambda: '@@SETTINGS {"open":true}' in espsim.log_since(0), 30), "a tap on the boot screen opens the settings sheet")
    check(gave_way(), "and the boot screen has given way under it")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--shots", metavar="DIR", help="keep the screenshots there (a full lab)")
    parser.add_argument("--name", default="bootscreen")
    args = parser.parse_args()
    recorder = Recorder(18832)   # listening, not answering: the panel stays at reaching its server
    if not args.no_build:
        build(args.name, recorder.port, plugins=("mqtt-link", "lumilang-remote"))
    boot(network=True)
    image = espsim.wait_for(r"image (\S+), plugin set", 0, 5.0) or ""   # start begins a new log
    version = re.search(r"image (\S+),", image)
    check(text("status") in ("", WAITS), f"the boot screen is up, its status empty or what it waits for ({text('status')!r})")
    check(version and text("version") == version.group(1), f"its version line is the image's ({text('version')!r})")
    if args.shots:
        first = shot(args.shots, "1")
        time.sleep(1.5)
        check(shot(args.shots, "2") != first, "the firefly moves between two shots 1.5 s apart")
    check(wait_until(lambda: text("status") == WAITS, 60), f"a start that takes long says what it waits for ({text('status')!r})")
    recorder.start()
    linked = ("Waiting for approval", "Nothing to show yet")   # the app's titles once the link is up, not the server limit's
    check(wait_until(lambda: text("wait_title") in linked, 60), f"the broker's answer puts the app's first screen in its place ({text('wait_title')!r})")
    if args.shots:
        shot(args.shots, "3")
    recorder.stop()
    offline()
    if args.shots:
        shot(args.shots, "4")
    sim("stop")
    print(f"qemu_boot_screen: {len(fails)} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
