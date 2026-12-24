#!/usr/bin/env python3
"""releasecheck - a release image carries no broker, no broker credential and no push receiver. @req DEV-14 @req DEV-13

    python3 tools/releasecheck.py check BUILD... [--secret-env NAME...] [--expect-found]
    python3 tools/releasecheck.py selftest

A release image takes its broker only from what the install page or the setup link writes into NVS. Each BUILD is an
ESP-IDF build directory (panel/sets/<chip>/<name>/build) and is refused when
  - its compile_commands.json defines a debug-broker or push-receiver macro (DEBUG_DEFINES),
  - its linker map holds a receiver function (RECEIVER_SECTIONS), or
  - a .bin under it holds a broker URI, or the value of an environment variable named by --secret-env (a secret, or
    the host of a URI held in one); a finding names the variable and the file, never the value.
`--expect-found` exits 1 unless every BUILD has a finding: CI runs it on the dev image to show the check can fail.
"""
import argparse
import json
import os
import re
import sys
import tempfile
from pathlib import Path

DEBUG_DEFINES = ("PANEL_MQTT_OTA", "PANEL_MQTT_PLUG", "PANEL_MQTT_URI", "PANEL_MQTT_USER", "PANEL_MQTT_PASS",
                 "MQTT_LINK_URI", "MQTT_LINK_ID", "MQTT_LINK_PASS", "MQTT_LINK_BUILD_WINS")
# Functions only the push receivers' bodies define (panel_ota_mqtt.c, panel_plug_mqtt.c under PANEL_MQTT_OTA /
# PANEL_MQTT_PLUG); their #else stubs keep only the public panel_*_mqtt_* names.
RECEIVER_OBJECTS = ("panel_ota_mqtt.c.obj", "panel_plug_mqtt.c.obj")
RECEIVER_FUNCTIONS = ("approval_read", "approval_write", "image_ok", "write_bytes", "do_approve", "do_revoke", "do_begin",
                      "do_data", "do_end")
# A map line names an input section, and the object it came from on the same line or, for a long name, the next one.
MAP_SECTION = re.compile(r"^ \.(?:text|literal)\.([A-Za-z0-9_]+)(?:\s+0x[0-9a-f]+\s+0x[0-9a-f]+\s+(\S+))?", re.M)
BROKER_URI = re.compile(rb"mqtts?://[A-Za-z0-9\[]")
SHORTEST_SECRET = 4


def defines(build):
    """Every -D name the build's compile commands pass."""
    commands = build / "compile_commands.json"
    if not commands.is_file():
        return None
    names = set()
    for entry in json.loads(commands.read_text()):
        names.update(re.findall(r"(?:^|[\s\"'])-D([A-Za-z_][A-Za-z0-9_]*)", entry.get("command") or " ".join(entry.get("arguments", []))))
    return names


def secret_needles(names):
    """(variable name, bytes) for each named variable's value, and the host of a URI held in one."""
    needles = []
    for name in names:
        value = os.environ.get(name, "")
        if len(value) >= SHORTEST_SECRET:
            needles.append((name, value.encode()))
            host = re.match(r"[a-z]+://(?:[^@/]*@)?(\[[^\]]+\]|[^:/]+)", value)
            if host and len(host.group(1)) >= SHORTEST_SECRET:
                needles.append((name + " (its host)", host.group(1).encode()))
    return needles


def receiver_functions(map_text):
    """The receiver-only functions a linker map places, by the object each came from."""
    hits = set()
    for match in MAP_SECTION.finditer(map_text):
        source = match.group(2) or map_text[match.end():].split("\n", 2)[1].split()[-1:]
        source = source if isinstance(source, str) else (source[0] if source else "")
        if match.group(1) in RECEIVER_FUNCTIONS and source.rstrip(")").endswith(RECEIVER_OBJECTS):
            hits.add(match.group(1))
    return hits


def findings(build, needles):
    found = []
    names = defines(build)
    if names is None:
        found.append(f"{build}: no compile_commands.json, so the build's defines cannot be read")
    else:
        found += [f"{build}: compiled with -D{name}" for name in DEBUG_DEFINES if name in names]
    maps = sorted(build.glob("*.map"))
    if not maps:
        found.append(f"{build}: no linker map, so the receiver cannot be looked for")
    for map_file in maps:
        hits = sorted(receiver_functions(map_file.read_text(errors="replace")))
        if hits:
            found.append(f"{map_file}: links the push receiver ({', '.join(hits)})")
    images = sorted(path for path in build.rglob("*.bin") if path.is_file())
    if not images:
        found.append(f"{build}: no .bin image under it")
    for image in images:
        data = image.read_bytes()
        if BROKER_URI.search(data):
            found.append(f"{image}: holds a broker URI")
        found += [f"{image}: holds the value of {name}" for name, needle in needles if needle in data]
    return found


def unread_secrets(names):
    """The named variables this run holds no usable value of: their absence from an image would prove nothing."""
    return [name for name in names if len(os.environ.get(name, "")) < SHORTEST_SECRET]


def check(builds, secret_envs, expect_found):
    unread = unread_secrets(secret_envs)
    if unread:
        print(f"REFUSED: {', '.join(unread)} is unset or shorter than {SHORTEST_SECRET} characters, so no image can be searched for it")
        return 1
    needles = secret_needles(secret_envs)
    print(f"releasecheck: {len(builds)} build(s), {len(needles)} secret value(s) to look for")
    failed = False
    for build in map(Path, builds):
        found = findings(build, needles)
        for line in found:
            print(("expected: " if expect_found else "REFUSED: ") + line)
        if expect_found and not found:
            print(f"REFUSED: {build}: --expect-found, but nothing was found, so the check cannot be shown to fail")
        failed |= bool(found) != expect_found
    if not failed:
        print("releasecheck: ok")
    return 1 if failed else 0


def selftest():
    """A clean build passes; each kind of finding fails it on its own."""
    secret = "stand-in-secret-0123"
    os.environ["RELEASECHECK_SELFTEST_SECRET"] = secret
    os.environ["RELEASECHECK_SELFTEST_URI"] = "mqtt://broker.example.test:1883"
    with tempfile.TemporaryDirectory() as scratch:
        def build(name, define="", map_text="", image=b"app"):
            directory = Path(scratch) / name
            directory.mkdir()
            command = f"cc -DESP_PLATFORM {define} -c panel.c"
            (directory / "compile_commands.json").write_text(json.dumps([{"command": command, "file": "panel.c"}]))
            (directory / "panel.map").write_text(map_text or " .text.panel_ota_mqtt_available\n  0x0 0x4 panel_ota_mqtt.c.obj\n")
            (directory / "panel.bin").write_bytes(image)
            return str(directory)
        names = ["RELEASECHECK_SELFTEST_SECRET", "RELEASECHECK_SELFTEST_URI"]
        cases = {
            "clean": (build("clean"), False),
            "define": (build("define", define="-DPANEL_MQTT_OTA=1"), True),
            "quoted define": (build("quoted", define='"-DPANEL_MQTT_PASS=\\"x\\""'), True),
            "receiver": (build("receiver", map_text=" .literal.approval_write\n                0x4200 0x8 esp-idf/main/libmain.a(panel_ota_mqtt.c.obj)\n"), True),
            "receiver, one line": (build("receiver1", map_text=" .text.do_begin 0x4200 0x80 esp-idf/main/libmain.a(panel_plug_mqtt.c.obj)\n"), True),
            "same name elsewhere": (build("elsewhere", map_text=" .text.do_begin 0x4200 0x80 esp-idf/main/libmain.a(other.c.obj)\n"), False),
            "uri": (build("uri", image=b"\0mqtts://198.51.100.4:8883\0"), True),
            "secret": (build("secret", image=b"\0" + secret.encode() + b"\0"), True),
            "host": (build("host", image=b"\0broker.example.test\0"), True),
        }
        wrong = [name for name, (path, should_find) in cases.items()
                 if bool(findings(Path(path), secret_needles(names))) != should_find]
        os.environ["RELEASECHECK_SELFTEST_EMPTY"] = ""
        if unread_secrets([*names, "RELEASECHECK_SELFTEST_EMPTY"]) != ["RELEASECHECK_SELFTEST_EMPTY"]:
            wrong.append("a named secret with no value")
        for name in wrong:
            print(f"selftest: case {name} answered wrongly")
        print("selftest: ok" if not wrong else "selftest: FAILED")
        return 1 if wrong else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    check_parser = commands.add_parser("check")
    check_parser.add_argument("builds", nargs="+")
    check_parser.add_argument("--secret-env", action="append", default=[])
    check_parser.add_argument("--expect-found", action="store_true")
    commands.add_parser("selftest")
    arguments = parser.parse_args()
    if arguments.command == "selftest":
        return selftest()
    return check(arguments.builds, arguments.secret_env, arguments.expect_found)


if __name__ == "__main__":
    sys.exit(main())
