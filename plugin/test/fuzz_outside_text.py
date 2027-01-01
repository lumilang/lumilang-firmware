#!/usr/bin/env python3
"""Fuzz the parsers that read text from outside the panel, under ASan+UBSan. @req SEC-2

    python3 plugin/test/fuzz_outside_text.py              every target: its seeds and fixed mutations of them, host cc (CI)
    python3 plugin/test/fuzz_outside_text.py ssdp_reply   the targets named
    python3 tools/fuzzcheck.py ssdp_reply                 the same harness under libFuzzer (clang), coverage-guided

ssdp_reply    cap_ssdp.c's header reader
player_reply  upnp_av*.c and sonos_parse.c over a media player's description and answers
ble_report    cap_ble.c over advertisements from the air
setup_line    panel_setup.c's serial door, and board_io's readers of the board text it carries
wifi_form     panel_wifi.c's setup page form
"""
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import firmware_headers  # noqa: E402

HOST, CAPS, PLUGINS = ROOT / "plugin" / "host", ROOT / "plugin" / "caps", ROOT / "plugin" / "plugins"
MAIN, PANEL_TEST = ROOT / "panel" / "main", ROOT / "panel" / "test"
BOARD_IO, BOARD_FINGERPRINT = ROOT / "components" / "board_io", ROOT / "components" / "board_fp"
PLUG_INCLUDE = ROOT / "panel" / "components" / "plug" / "include"
HEX_TEXT = ROOT / "panel" / "components" / "hex_text"
DOOR_INCLUDES = [HOST / "shim", HOST / "core", HOST / "fakes", HOST / "platform", MAIN, BOARD_IO / "include",
                 BOARD_FINGERPRINT / "include", PLUG_INCLUDE, HEX_TEXT / "include", CAPS / "cap_keep" / "include", CAPS / "cap_secret" / "include"]

# Per target: the harness and what it links, its include directories, and its seeds.
TARGETS = {
    "ssdp_reply": ([HERE / "fuzz_ssdp_reply.c"],
                   [CAPS / "cap_ssdp" / "include", CAPS / "cap_tcp" / "include", HOST / "shim"],
                   [b"HTTP/1.1 200 OK\r\nLOCATION: http://192.168.1.5:1400/description.xml\r\nUSN: uuid:RINCON_1::urn:x\r\n\r\n"]),
    "player_reply": ([HERE / "fuzz_player_reply.c", PLUGINS / "upnp-av" / "upnp_av.c", PLUGINS / "upnp-av" / "upnp_av_text.c",
                    PLUGINS / "sonos-remote" / "sonos_parse.c"],
                   [PLUGINS / "upnp-av", PLUGINS / "upnp-av" / "include", PLUGINS / "sonos-remote", CAPS / "cap_https" / "include",
                    CAPS / "cap_ssdp" / "include", PLUG_INCLUDE, HOST / "shim"],
                   [b"<root><device><friendlyName>A</friendlyName><UDN>uuid:RINCON_1</UDN><serviceList><service><serviceType>"
                    b"urn:schemas-upnp-org:service:AVTransport:1</serviceType><controlURL>/a</controlURL></service></serviceList></device></root>",
                    b"<TrackURI>x-rincon:RINCON_1</TrackURI><TrackMetaData>&lt;dc:title&gt;A &amp;#38; &#x41;&lt;/dc:title&gt;</TrackMetaData>",
                    b'<ZoneGroupMember UUID="RINCON_1" Location="http://192.168.1.2:1400/d.xml" ZoneName="Kitchen"/>']),
    "ble_report": ([HERE / "fuzz_ble_report.c", CAPS / "cap_ble" / "cap_ble.c", HOST / "fakes" / "fake_cap_ble.c"],
                   [CAPS / "cap_ble" / "include", HOST / "fakes", HOST / "shim"],
                   [b"\x00\x00\x16\x02\x01\x06\x05\x03\x1a\x18\x34\x12\x05\x09ATC1\x06\x16\xd2\xfc\x40\x02\xc4"
                    b"\x01\x04\x05\x04\xff\x4c\x00\x01"]),
    "setup_line": ([PANEL_TEST / "fuzz_setup_line.c", MAIN / "pixel_fix.c", MAIN / "pixel_strips.c", MAIN / "row_stretch.c",
                    MAIN / "wake_line.c", HEX_TEXT / "hex_text.c", MAIN / "part_attach.c"]
                   + [BOARD_IO / f"board_io_{name}.c" for name in ("st7701", "orient", "power", "wake", "out", "part", "line", "verdict")]
                   + [CAPS / "cap_secret" / "cap_secret.c", HOST / "fakes" / "fake_cap_keep.c", HOST / "platform" / "fake_uart.c", HOST / "core" / "host_shim.c",
                      HOST / "core" / "host_tasks.c", BOARD_FINGERPRINT / "bfp_core.c"],
                   DOOR_INCLUDES,
                   [b"setup id=a w=320 h=240 bus=spi sig=1,2,3,4,5,6 pwr=1:1 out=led:1,2,3 wake=key:1:0",
                    b"setup ssid=Home%20Net pass=abcdefgh\nwifi Home%20Net secretpass1\nkeep set mqtt-link uri mqtt://host\nid",
                    b"ina226:touch:0x40:12:1000:1:2,pcf85063:touch:0x51:-", b"0x44:15:1,0x45:0:0", b"3:1,current_sign,-"]),
    "wifi_form": ([PANEL_TEST / "fuzz_wifi_form.c", MAIN / "panel_wifi.c",
                   ROOT / "plugin" / "plugins" / "mqtt-link" / "mqtt_link_server_line.c",
                   ROOT / "plugin" / "plugins" / "mqtt-link" / "mqtt_link_address.c", HEX_TEXT / "hex_text.c", HOST / "platform" / "fake_httpd.c",
                   HOST / "platform" / "fake_wifi.c", HOST / "platform" / "fake_nvs.c", HOST / "core" / "host_shim.c",
                   HOST / "core" / "host_tasks.c", HOST / "fakes" / "fake_cap_keep.c"],
                  DOOR_INCLUDES + [ROOT / "plugin" / "plugins" / "mqtt-link" / "include"],
                  [b"ssid=Home+Net&pass=correct+horse", b"ssid=Caf%C3%A9&pass=a%26b%3Dc", b"pass=&ssid=x",
                   b"ssid=Home&pass=correcthorse&server=mqtt://panel:s%40cret@192.168.1.10:1883%23claim"]),
}
ROUNDS = 3000   # mutations of each seed in a replay


def build(work, name, compiler, flags):
    sources, includes, _ = TARGETS[name]
    firmware_headers.write(["panel"])   # setup_fields.inc and board_*.h are not committed (CI-42)
    subprocess.run([sys.executable, str(ROOT / "tools" / "setupfields.py"), "line-fields", str(work / "board_io_line_fields.inc")],
                   check=True, stdout=subprocess.DEVNULL)
    program = work / name
    command = [compiler, "-std=gnu11", "-g", "-O1", "-pthread", "-fno-sanitize-recover=undefined", *flags, "-o", str(program)]
    command += [f"-I{path}" for path in [work, *includes]] + [str(source) for source in sources]
    return program, subprocess.run(command).returncode


def seeds_into(directory, name):
    directory.mkdir(parents=True, exist_ok=True)
    paths = [directory / f"seed{number}" for number in range(len(TARGETS[name][2]))]
    for path, seed in zip(paths, TARGETS[name][2]):
        path.write_bytes(seed)
    return paths


def replay(work, name):
    program, failed = build(work, name, "cc", ["-fsanitize=address,undefined", str(HERE / "fuzz_replay.c")])
    if failed:
        return failed
    print(f"{name}: ", end="", flush=True)
    return subprocess.run([str(program), str(ROUNDS), *map(str, seeds_into(work / "seeds", name))]).returncode


def build_and_run(work, budget, kept_corpus, name):
    """Under libFuzzer, as tools/fuzzcheck.py runs its targets (see fuzz_luminode.py's build_and_run)."""
    program, failed = build(work, name, "clang", ["-fsanitize=fuzzer,address,undefined"])
    if failed:
        return failed
    seeds_into(work / "seeds", name)
    corpus = [str(work / "seeds")]
    if kept_corpus is not None:
        kept_corpus.mkdir(parents=True, exist_ok=True)
        corpus.insert(0, str(kept_corpus))
    return subprocess.run([str(program), *budget, "-max_len=4096", f"-artifact_prefix={work}/", *corpus]).returncode


def main():
    names = sys.argv[1:]
    if any(name not in TARGETS for name in names):
        print(__doc__)
        return 0 if names[0] in ("-h", "--help") else 2
    failed = []
    for name in names or TARGETS:
        with tempfile.TemporaryDirectory(prefix=f"fuzz-{name}-") as work:
            if replay(Path(work), name):
                failed.append(name)
    if failed:
        print(f"fuzz_outside_text: FAILED {' '.join(failed)}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
