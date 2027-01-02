#!/usr/bin/env python3
"""test_lan_join - mqtt-link's LAN join core (PROV-2, SEC-36) on the host, against the real PSA library.

Builds test_lan_join.c with mqtt_link_join.c, mqtt_link_pair.c, mqtt_link_mac.c, mqtt_link_lan.c and json_pick under ASan+UBSan, links
the ESP-IDF tree's PSA crypto built for the host (test_plug_verify.py's crypto_library(), IDF_PATH), and runs it on the
shared vectors in lumilang-interfaces/vectors (lan-join-hmac.json, lan-join-cpace.json), which the server side reads too,
and its browse against a responder on loopback (the browse's address moved there at build time). A missing file fails.

    python3 plugin/test/test_lan_join.py [--vectors DIRECTORY]
"""
# @req PROV-2 @req SEC-36
import socket
import struct
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "panel" / "test"))
sys.path.insert(0, str(ROOT / "tools"))

import fetchdep  # noqa: E402
import test_plug_verify  # noqa: E402  - crypto_library() and the host compiler

LINK = ROOT / "plugin" / "plugins" / "mqtt-link"
JSON_STREAM = ROOT / "panel" / "components" / "json_stream"
HEX_TEXT = ROOT / "panel" / "components" / "hex_text"
VECTORS = ROOT / "lumilang-interfaces" / "vectors"
STUBS = {
    "esp_log.h": "#pragma once\n#include <stdio.h>\n#define ESP_LOGW(tag, format, ...) fprintf(stderr, \"W (%s) \" format \"\\n\", tag, ##__VA_ARGS__)\n"
                 "#define ESP_LOGI(tag, format, ...) fprintf(stderr, \"I (%s) \" format \"\\n\", tag, ##__VA_ARGS__)\n",
    "esp_random.h": "#pragma once\n#include <stdint.h>\nuint32_t esp_random(void);\n",
    "esp_timer.h": "#pragma once\n#include <stdint.h>\nint64_t esp_timer_get_time(void);\n",
}


def labels(name):
    return b"".join(bytes([len(part)]) + part.encode() for part in name.split(".")) + b"\0"


def record(owner, kind, data):
    return owner + struct.pack(">HHIH", kind, 1, 120, len(data)) + data


def answer(query_id):
    """What a server answers the browse: PTR, SRV, TXT and A in one packet, as test_lan_join.c's answer_make() writes them."""
    instance = labels("Home._lumilang._tcp.local")
    text = b"".join(bytes([len(item)]) + item for item in (b"v=1", b"id=a1b2", b"name=Home", b"tr=ws", b"path=/p", b"pair=2", b"tls=ha.example.org:443"))
    return (struct.pack(">HHHHHH", query_id, 0x8400, 0, 4, 0, 0)
            + record(labels("_lumilang._tcp.local"), 12, instance)
            + record(instance, 33, struct.pack(">HHH", 0, 0, 1883) + labels("ha.local"))
            + record(instance, 16, text)
            + record(labels("ha.local"), 1, bytes([192, 168, 1, 20])))


def responder(listener):
    """Answers every question it hears from where it came, as a server answers a one-shot query (RFC 6762 6.7)."""
    while True:
        try:
            question, sender = listener.recvfrom(1500)
        except OSError:
            return
        if len(question) >= 12:
            listener.sendto(answer(struct.unpack(">H", question[:2])[0]), sender)


def main():
    if "-h" in sys.argv or "--help" in sys.argv:
        print(__doc__)
        return 0
    vectors = Path(sys.argv[sys.argv.index("--vectors") + 1]) if "--vectors" in sys.argv else VECTORS
    files = [vectors / "lan-join-hmac.json", vectors / "lan-join-cpace.json"]
    if missing := [str(file) for file in files if not file.is_file()]:
        sys.exit(f"test_lan_join: {missing} missing; the shared vectors come with the lumilang-interfaces pin")
    library, includes = test_plug_verify.crypto_library()
    lwjson = Path(fetchdep.source_dir(ROOT / "lumilang" / "engine" / "deps" / "lwjson.json"))
    listener = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    listener.bind(("127.0.0.1", 0))
    threading.Thread(target=responder, args=(listener,), daemon=True).start()
    with tempfile.TemporaryDirectory(prefix="lan-join-") as scratch:
        binary = Path(scratch) / "test_lan_join"
        for name, text in STUBS.items():
            (Path(scratch) / name).write_text(text)
        built = subprocess.run(
            [test_plug_verify.harness.CC, "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
             "-fno-sanitize-recover=all", "-O1", "-g", "-o", str(binary), f"-I{LINK / 'include'}", f"-I{scratch}",
             "-DMQTT_LINK_MDNS_ADDRESS=0x7F000001u", f"-DMQTT_LINK_MDNS_PORT={listener.getsockname()[1]}",
             f"-I{JSON_STREAM / 'include'}", f"-I{HEX_TEXT / 'include'}", f"-I{lwjson / 'lwjson' / 'src' / 'include'}", *includes,
             str(HERE / "test_lan_join.c"), str(LINK / "mqtt_link_join.c"), str(LINK / "mqtt_link_address.c"), str(LINK / "mqtt_link_pair.c"), str(LINK / "mqtt_link_mac.c"),
             str(LINK / "mqtt_link_lan.c"),
             str(HEX_TEXT / "hex_text.c"), str(JSON_STREAM / "json_stream.c"), str(JSON_STREAM / "json_pick.c"),
             str(lwjson / "lwjson" / "src" / "lwjson" / "lwjson_stream.c"), str(library)],
            capture_output=True, text=True)
        if built.returncode:
            sys.exit(f"test_lan_join: build failed:\n{built.stderr[-4000:]}")
        done = subprocess.run([str(binary), *map(str, files), "--browse"], capture_output=True, text=True)
    listener.close()
    print(done.stdout, end="")
    if done.returncode or "0 failures" not in done.stdout:
        print(done.stderr[-3000:], file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
