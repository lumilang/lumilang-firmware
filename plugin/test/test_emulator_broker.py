#!/usr/bin/env python3
"""An emulator build leaves the shell's broker settings out unless PANEL_SIM_BROKER=1, and plugc refuses an emulator
image that carries a broker address. No ESP-IDF: the real tools/emulator_broker.cmake runs under `cmake -P`. @req DEV-13"""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "plugin"))
import plugc  # noqa: E402

READERS = ("panel/main/CMakeLists.txt", "plugin/plugins/mqtt-link/CMakeLists.txt")
ADDRESS = "mqtts://203.0.113.7:8883"
failures = []


def check(passed, what):
    print(("ok    " if passed else "FAIL  ") + what)
    if not passed:
        failures.append(what)


def broker_settings():
    """Every broker setting the two CMakeLists put into an image."""
    names = set()
    for reader in READERS:
        text = "\n".join(line.split("#")[0] for line in (ROOT / reader).read_text().splitlines())
        names |= set(re.findall(r"\b(?:PANEL_MQTT|MQTT_LINK)_(?:URI|USER|ID|PASS|CN|CA|BUILD_WINS)\b", text))
    return sorted(names)


def kept(settings, **environment):
    """The settings a CMake run still sees after the real include."""
    with tempfile.TemporaryDirectory() as folder:
        script = Path(folder) / "read.cmake"
        script.write_text(f'include("{ROOT}/tools/emulator_broker.cmake")\n' + "".join(
            f'if(DEFINED ENV{{{name}}})\n  message("KEPT {name}")\nendif()\n' for name in settings))
        clean = {key: value for key, value in os.environ.items() if not key.startswith(("PANEL_", "MQTT_"))}
        done = subprocess.run(["cmake", "-P", str(script)], capture_output=True, text=True, check=True,
                              env=dict(clean, **{name: ADDRESS for name in settings}, **environment))
    return sorted(re.findall(r"KEPT (\w+)", done.stderr))


def refused(content, environment):
    with tempfile.TemporaryDirectory() as folder:
        image = Path(folder) / "panel.bin"
        image.write_bytes(content)
        try:
            plugc.refuse_if_emulator_dials_a_broker(image, environment)
        except plugc.Refused as refusal:
            return ADDRESS not in str(refusal)
    return False


settings = broker_settings()
check(len(settings) == 11, f"the broker settings are found in the two CMakeLists: {settings}")
check(kept(settings, PANEL_SIM="1") == [], "an emulator build sees none of them")
check(kept(settings, PANEL_SIM="1", PANEL_SIM_BROKER="1") == settings, "PANEL_SIM_BROKER=1 keeps them all")
check(kept(settings) == settings, "a board's build keeps them all")
project = (ROOT / "panel/CMakeLists.txt").read_text()
check(-1 < project.find("/tools/emulator_broker.cmake") < project.index("\nproject("), "panel/CMakeLists.txt leaves them out before any component is read")

carrying = b"\0\xe9scheme mqtts://\0" + ADDRESS.encode() + b"\0"
check(refused(carrying, {"PANEL_SIM": "1"}), "plugc refuses an emulator image with a broker address, and does not print it")
check(not refused(carrying, {"PANEL_SIM": "1", "PANEL_SIM_BROKER": "1"}), "not one that was asked for")
check(refused(b"\0mqtts://broker.example\0", {"PANEL_SIM": "1"}) and refused(b"\0mqtt://user:word@203.0.113.7\0", {"PANEL_SIM": "1"}),
      "nor one without a port or with a user")
check(not refused(carrying, {}), "nor a board's image")
check(not refused(b"mqtt://%s:%d\0mqtts://\0mqtt://", {"PANEL_SIM": "1"}), "format strings and scheme tests are no address")
check(not refused(b"\0mqtts://x\xb0\x16<\x90\0", {"PANEL_SIM": "1"}), "nor a scheme right before a pointer")
check(refused(b"mqtts://x\xb0\x16<" + ADDRESS.encode() + b"\0", {"PANEL_SIM": "1"}) and refused("\0mqtt://küche.example/\0".encode(), {"PANEL_SIM": "1"}),
      "an address after one is still found, and one with other letters")

with tempfile.TemporaryDirectory() as folder:
    listfile = Path(folder) / "components/mqtt_link/CMakeLists.txt"
    listfile.parent.mkdir(parents=True)
    listfile.touch()
    configured = []
    for asked in ("", "", "1", "1", ""):
        os.environ["PANEL_SIM_BROKER"] = asked
        os.utime(listfile, (1, 1))
        plugc.restamp_if_stale(Path(folder), "1.0")
        configured.append(listfile.stat().st_mtime > 1)
    check(configured == [False, False, True, False, True], f"a set built again with the other choice is configured again: {configured}")
sys.exit(1 if failures else 0)
