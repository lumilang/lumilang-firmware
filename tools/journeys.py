#!/usr/bin/env python3
"""journeys — does the flashing page work? One command: every journey a person can take from plugging a board in to having a working panel.

Each journey runs the built page in headless Chromium against firmware, not a stand-in: the panel's serial door built as
a Linux process (`tools/journeys/panel_console_serve.c`, panel/main's own sources) and the probe's host build. It prints
one row per journey and, for a failure, the state it died in and the words the person would have read there.

    journeys.py run                     every journey this machine can run
    journeys.py run --tier host         only one tier (host, device, replay)
    journeys.py run --only <id>,<id>    only these journeys
    journeys.py record [--only <id>] [--widen]  write down what each journey shows and does (tools/journeys/stories): every run is
                                        compared with it, so a wanted change to the page is recorded again and its diff read
    journeys.py list                    the journeys, including the ones only QEMU or a board can run
    journeys.py fields                  the static check alone (seconds, no browser): tools/journeys/wirefields.py
    journeys.py build                   build the firmware the host tier needs
    journeys.py mutants                 each fault the suite exists to find, planted back in the real page or the real
                                        firmware; every one must be caught
    journeys.py chips                   every chip the pinned ESP-IDF names is one the panel can announce and this
                                        suite can be: tools/journeys/chipnames.py
    journeys.py held [--prove]          the rows this suite cannot keep green, each with its open issue, the date it
                                        must be gone by, and the repair that is proved to turn it green
    journeys.py selftest                every check in the suite, proved able to fail

What this does not cover, at any tier here: the ROM loader's serial protocol (the page writes over WebSerial and QEMU
will not take it), real USB re-enumeration, each adapter kind's reset, and touch on real glass. `list` names those.
@req WEB-101 @req WEB-24
"""
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HERE = ROOT / "tools" / "journeys"


def browser_environment():
    """CHROME and NODE_PATH, as tools/owner_flows/browser.sh settles them; a lab already has both."""
    environment = dict(os.environ)
    if environment.get("CHROME") and environment.get("NODE_PATH"):
        return environment
    said = subprocess.run(["bash", str(ROOT / "tools" / "owner_flows" / "browser.sh")],
                          cwd=ROOT, capture_output=True, text=True, env={**environment, "GITHUB_ENV": "/dev/null", "GITHUB_PATH": "/dev/null"})
    if said.returncode != 0:
        print("journeys: no headless browser — " + said.stderr.strip()[-300:])
        return None
    for line in said.stdout.splitlines():
        if "=" in line:
            name, value = line.split("=", 1)
            environment[name] = value
    return environment


def command_build():
    steps = [["bash", str(HERE / "build_panelserve.sh")],
             ["make", "-C", str(ROOT / "probe" / "test" / "host"), "backtest"]]
    for step in steps:
        done = subprocess.run(step, cwd=ROOT)
        if done.returncode != 0:
            print(f"journeys: {' '.join(step[:2])} failed")
            return done.returncode
    return 0


def command_run(arguments):
    environment = browser_environment()
    if environment is None:
        return 1
    return subprocess.run(["node", str(HERE / "run.js"), *arguments], cwd=ROOT, env=environment).returncode


def command_held(arguments):
    """A held row needs a browser only for `--prove`, and then only for the journeys and flows it names."""
    environment = dict(os.environ)
    if "--prove" in arguments:
        environment = browser_environment() or environment
    return subprocess.run(["node", str(HERE / "held.js"), *arguments], cwd=ROOT, env=environment).returncode


def command_selftest():
    """Every check in the suite has to be able to fail, or it is worse than none."""
    failures = []
    fields = subprocess.run([sys.executable, "-I", str(HERE / "wirefields.py"), "selftest"], cwd=ROOT, capture_output=True, text=True)
    print(fields.stdout.strip())
    if fields.returncode != 0:
        failures.append("wirefields.py selftest")
    chips = subprocess.run([sys.executable, "-I", str(HERE / "chipnames.py"), "selftest"], cwd=ROOT, capture_output=True, text=True)
    print(chips.stdout.strip())
    if chips.returncode != 0:
        failures.append("chipnames.py selftest")
    held = subprocess.run(["node", str(HERE / "held.js"), "--selftest"], cwd=ROOT, capture_output=True, text=True)
    print(held.stdout.strip())
    if held.returncode != 0:
        failures.append("held.js --selftest")
    property_selftest = subprocess.run(["node", str(HERE / "property_selftest.js")], cwd=ROOT, capture_output=True, text=True)
    print(property_selftest.stdout.strip())
    if property_selftest.returncode != 0:
        failures.append("property_selftest.js")
        print(property_selftest.stderr.strip()[-600:])
    for failure in failures:
        print("journeys: " + failure + " did not pass")
    return 1 if failures else 0


def main(argv):
    verb = argv[1] if len(argv) > 1 else "run"
    rest = argv[2:]
    if verb in ("-h", "--help", "help"):
        print(__doc__.strip())
        return 0
    if verb == "run":
        return command_run(rest)
    if verb == "list":
        return command_run(["--list"])
    if verb == "build":
        return command_build()
    if verb == "fields":
        return subprocess.run([sys.executable, "-I", str(HERE / "wirefields.py"), *(rest or ["check"])], cwd=ROOT).returncode
    if verb == "chips":
        return subprocess.run([sys.executable, "-I", str(HERE / "chipnames.py"), *(rest or ["check"])], cwd=ROOT).returncode
    if verb == "held":
        return command_held(rest)
    if verb == "record":
        return command_run(["--record", "3", *rest])
    if verb == "mutants":
        environment = browser_environment()
        if environment is None:
            return 1
        return subprocess.run(["node", str(HERE / "mutants.js"), *rest], cwd=ROOT, env=environment).returncode
    if verb == "selftest":
        return command_selftest()
    print(f"journeys: no verb `{verb}`; try --help")
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
