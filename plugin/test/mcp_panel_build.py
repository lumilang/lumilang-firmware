"""mcp_panel_build - mcp-link's core as a host program (mcp_panel_host.c) over the PSA and X.509 sources of the ESP-IDF tree, and its line protocol."""
# @req SEC-29
import json
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path[:0] = [str(ROOT / "panel" / "test"), str(ROOT / "tools"), str(ROOT / "lumilang-interfaces" / "tools")]

import fetchdep  # noqa: E402
import test_plug_verify  # noqa: E402  - crypto_library() and the host compiler

PLUGINS = ROOT / "plugin" / "plugins"
LINK, PAIR = PLUGINS / "mcp-link", PLUGINS / "mqtt-link"
COMPONENTS = ROOT / "panel" / "components"
SANITIZE = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]


def build(scratch, *defines):
    """The program at scratch/mcp_panel_host-<n>, built with the given -D settings."""
    library, includes = test_plug_verify.crypto_library()
    mbedtls = Path(os.environ["IDF_PATH"]) / "components" / "mbedtls" / "mbedtls"
    lwjson = Path(fetchdep.source_dir(ROOT / "lumilang" / "engine" / "deps" / "lwjson.json")) / "lwjson" / "src"
    binary = Path(scratch) / ("mcp_panel_host" + "".join(define.replace("=", "-") for define in defines))
    folders = [LINK, LINK / "include", PAIR / "include", COMPONENTS / "json_stream" / "include", COMPONENTS / "hex_text" / "include",
               COMPONENTS / "plug" / "include", lwjson / "include", mbedtls / "include", mbedtls / "library"]
    x509 = []
    for name in ("x509", "x509_crt", "x509_oid"):   # not ours to warn about
        x509.append(str(Path(scratch) / f"{name}.o"))
        subprocess.run([test_plug_verify.harness.CC, "-O1", "-w", "-c", *includes, f"-I{mbedtls / 'include'}", f"-I{mbedtls / 'library'}",
                        str(mbedtls / "library" / f"{name}.c"), "-o", x509[-1]], check=True)
    (Path(scratch) / "esp_log.h").write_text("#pragma once\n#define ESP_LOGW(...) ((void) 0)\n#define ESP_LOGI(...) ((void) 0)\n")
    sources = [HERE / "mcp_panel_host.c", LINK / "mcp_core.c", LINK / "mcp_request.c", LINK / "mcp_frame.c", LINK / "mcp_permission.c", LINK / "mcp_wrap.c",
               PAIR / "mqtt_link_pair.c", PAIR / "mqtt_link_mac.c", PAIR / "mqtt_link_join.c", COMPONENTS / "hex_text" / "hex_text.c",
               COMPONENTS / "json_stream" / "json_stream.c", COMPONENTS / "json_stream" / "json_pick.c", lwjson / "lwjson" / "lwjson_stream.c"]
    done = subprocess.run([test_plug_verify.harness.CC, "-D_GNU_SOURCE", "-Wall", "-Wextra", "-Werror", *SANITIZE, "-O1", "-g", "-o", str(binary),
                           f"-I{scratch}", *[f"-I{folder}" for folder in folders], *includes, f"-I{ROOT / 'plugin' / 'host' / 'shim'}", *[f"-D{define}" for define in defines],
                           *map(str, sources), *x509, str(library)], capture_output=True, text=True)
    if done.returncode:
        sys.exit(f"mcp_panel_build: build failed:\n{done.stderr[-6000:]}")
    return binary


class Panel:
    """The program, asked a line at a time."""

    def __init__(self, binary):
        self.process = subprocess.Popen([str(binary)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, errors="replace")

    def ask(self, *fields):
        self.process.stdin.write("\t".join(map(str, fields)) + "\n")
        self.process.stdin.flush()
        rows = []
        while (line := self.process.stdout.readline()) != ".\n":
            if not line:
                raise RuntimeError(f"the panel program ended at {fields[0]}")
            rows.append(line.rstrip("\n"))
        return rows

    def close(self):
        self.process.stdin.close()
        return self.process.wait(timeout=20)


ENDS = ("panel", "pairing", "session")
FIELDS = {
    "code_read": ("typed",), "panel_id": ("public",), "pairing_id": ("secret",), "tag": ("secret", "label", "text"),
    "bind": ("public", "signature", "panel_nonce", "server_nonce"), "offer_open": ("secret", "offer"), "certificate": ("der", "public", "now"),
    "frame_take": (*ENDS, "direction", "public", "last", "now", "frame"), "session_id": ("hello", "welcome"),
    "up_key": ("private", "public", "session"), "up_seal": (*ENDS, "key", "sequence", "frame"),
    "frame_make": (*ENDS, "direction", "private", "sequence", "expiry", "kind", "payload"),
}


def answer(panel, question):
    """One question of vectors/mcp-panel.json, as mcppanel.py's `check --with` puts it."""
    do = question["do"]
    if do == "up_open":   # the service's own step: a panel never opens what it sealed
        import mcppanel
        return mcppanel.answer(question)
    if do == "exchange":
        server = f"mcp1.{question['service']}.{question['window']}.{question['account']}"
        values = [question["code"], question["panel_nonce"], server, *[question[key] for key in ("panel_nonce", "server_nonce", "server_scalar", "panel_scalar")]]
    else:
        values = [question[key] for key in FIELDS[do]]
    said = panel.ask("?" + do, *values)[0]
    if said == "null":
        return None
    if do in ("bind", "certificate"):
        return said == "true"
    if do == "exchange":
        return dict(zip(("server_share", "panel_share", "secret"), said.split(" ")))
    if do == "frame_take":
        sequence, kind, payload = said.split(" ", 2)
        return {"sequence": int(sequence), "kind": kind, "payload": payload}
    return said


def main():
    """Answers `mcppanel.py check --with "python3 plugin/test/mcp_panel_build.py <program>"`."""
    panel = Panel(sys.argv[1])
    for line in sys.stdin:
        print(json.dumps({"out": answer(panel, json.loads(line))}), flush=True)
    return panel.close()


if __name__ == "__main__":
    sys.exit(main())
