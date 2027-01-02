#!/usr/bin/env python3
"""The panel's OS on this machine with its local page on a real socket.

    python3 plugin/host/lan/lan_panel.py [--port 8191] [--size 320x240] [--state DIR] [--python]

Every source a board runs for the page is compiled unchanged: the `local-edit` plugin, ESP-IDF's own esp_http_server
(from $IDF_PATH), the installer and PluginFS; under them pthreads, this machine's sockets and a file for the storage
partition. The address and undefined-behaviour sanitizers are on. Open http://127.0.0.1:8191/ in a browser; commands
(`widgets`, `tap local_toggle`, `shot out.png`, `open local-edit`, `quit`) are read from stdin. What it cannot show: Wi-Fi, a
task stack's size, the heap a board has left.

@req PLG-186
"""
import argparse
import os
import queue
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT / "plugin" / "host"))
import harness  # noqa: E402  - the host tier's one build
sys.path.insert(0, str(ROOT / "plugin" / "plugins" / "local-edit"))
import pages  # noqa: E402

IDF = Path(os.environ.get("IDF_PATH", "/opt/esp/idf"))
SET = ["launcher", "local-edit", "python-host"]
MAIN = ROOT / "panel" / "main"


def embedded_pages(directory):
    """The two pages as pages.py packs them, behind the symbols the plugin's CMake gives them."""
    stub = directory / "local_edit_pages.c"
    lines = []
    for page in ("local_edit_page.html", "agents.md"):
        packed, symbol = directory / f"{page}.gz", f"_binary_{page.replace('.', '_')}_gz"
        packed.write_bytes(pages.packed(page))
        lines.append(f'__asm__(".section .rodata\\n.global {symbol}_start\\n{symbol}_start:\\n.incbin \\"{packed}\\"\\n'
                     f'.global {symbol}_end\\n{symbol}_end:\\n.byte 0\\n.text\\n");\n')
    stub.write_text("".join(lines))
    return stub


def source_flags(source, flags, server, server_sources, device):
    """`flags` with what this one source needs on top of the flags every source gets."""
    kind = Path(source).name
    if kind == "local_edit_http.c":
        flags += device + ["-DLAN_PAGE_PORT=1", "-DLOCAL_EDIT_TREE=1"]
    elif kind == "local_edit_session.c":   # the server has its own thread here too
        flags += ["-DESP_PLATFORM=1", "-DLOCAL_EDIT_TREE=1"]
    elif kind in ("panel_plugfs.c", "panel_plug_install.c") or source in server_sources or source == HERE / "lan_platform.c":
        flags += device + ([f"-I{server / 'src'}", f"-I{server / 'src/util'}", "-w"] if source in server_sources else [])
    if kind == "lan_platform.c":
        flags += [f"-I{ROOT / 'panel/test'}"]
    if "micropython" not in str(source):   # its collector reads every stack word, red zones included
        flags += [*harness.SANITIZE, "-Wno-format-truncation", "-Wno-sign-compare"]   # the sanitizers hide from gcc the ranges that rule it out
    return flags


def build(python=True):
    """The executable, built when a source changed."""
    server = IDF / "components" / "esp_http_server"
    if not (server / "src" / "httpd_main.c").exists():
        raise harness.Refused(f"no ESP-IDF at {IDF}: the page runs on its esp_http_server (set IDF_PATH)")
    name = "lan-page" + ("" if python else "-nopython")
    library = harness.build_lvgl(quiet=True)
    _, setdir, sources, includes, _, per_source, extra = harness.compose_os(
        SET if python else SET[:2], name, keep="real", driver="../lan/lan_main.c", ctrl="real",
        python="real" if python else "fake")
    sources = [source for source in sources if Path(source).name != "fake_httpd.c"]
    server_sources = [server / "src" / f"httpd_{part}.c" for part in ("main", "parse", "sess", "txrx", "uri")]
    server_sources += [server / "src" / "util" / "ctrl_sock.c", IDF / "components" / "http_parser" / "http_parser.c"]
    sources += server_sources + [HERE / "lan_platform.c", ROOT / "panel" / "test" / "pluginfs_mock.c",
                                 embedded_pages(setdir)]
    device = ["-DESP_PLATFORM=1", f"-I{ROOT / 'panel/components/pluginfs_esp/include'}",
              "-include", str(HERE / "device_shims.h")]
    # IDF's own esp_http_server.h comes before the shim's, for the setup page's source too: one struct in one build.
    flags = (harness.base_flags([HERE, server / "include", IDF / "components" / "http_parser", *includes]) + harness.lv_flags()
             + harness.MONO_FLAGS + ["-DPANEL_UPDATE_CHANNEL=1", "-include", str(HERE / "idf_values.h")])
    for source in sources:
        per_source[source] = source_flags(source, list(per_source.get(source, [])), server, server_sources, device)
    units = [(source, f"{name}__{Path(source).stem}", per_source[source]) for source in dict.fromkeys(sources)]
    objects, built = harness.compile_all(units, flags, harness.BUILD / "os" / name, "lan")
    executable = harness.BUILD / "os" / name / "lan"
    harness.link(objects, executable, extra=[str(library), "-pthread", *harness.SANITIZE, f"-Wl,-rpath,{library.parent}", *extra])
    return executable, built


class Panel:
    """One boot of it; `state` is a directory that outlives it."""

    def __init__(self, executable, state, port, size="320x240", environment=None):
        state = Path(state)
        state.mkdir(parents=True, exist_ok=True)
        self.port = port
        self.log = []
        self.answers = queue.Queue()
        self.process = subprocess.Popen(
            [str(executable), size], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            errors="replace", bufsize=1,
            env={**os.environ, **harness.SANITIZE_ENV, "HOST_LOG": "I", "CAP_KEEP_DIR": str(state / "keep"),
                 "LAN_STORAGE": str(state / "storage.bin"), "LAN_PORT": str(port), **(environment or {})})
        threading.Thread(target=self._read, daemon=True).start()
        self.answer(60)

    def _read(self):
        for line in self.process.stdout:
            self.log.append(line.rstrip("\n"))
            if line.startswith("@@LAN "):
                self.answers.put(line[6:])
        self.answers.put(None)

    def answer(self, seconds=30):
        said = self.answers.get(timeout=seconds)
        if said is None:
            raise RuntimeError("the panel ended:\n" + "\n".join(self.log[-60:]))
        return harness.json.loads(said)

    def ask(self, command):
        try:
            self.process.stdin.write(command + "\n")
            self.process.stdin.flush()
        except BrokenPipeError:
            raise RuntimeError("the panel ended:\n" + "\n".join(self.log[-60:])) from None
        return self.answer()

    def rows(self):
        """What is on the glass, one row a widget, as the tree dump gives it."""
        start = len(self.log)
        self.ask("texts")
        return [harness.json.loads(line[4:]) for line in self.log[start:] if line.startswith("@@W ")]

    def shown(self):
        """Those no hidden row above hides: a dump marks the hidden one alone, and a press on one under it goes nowhere."""
        shut = None
        for row in self.rows():
            if shut is not None and row["depth"] > shut:
                continue
            shut = row["depth"] if row.get("hidden") else None
            if shut is None:
                yield row

    def widgets(self):
        """{name: text} of what is on the glass."""
        return {row.get("name") or str(index): row.get("text", "") for index, row in enumerate(self.shown())}

    def tap(self, name):
        """A press on the middle of the widget `name`."""
        row = next((row for row in self.shown() if row.get("name") == name), None)
        if row:
            self.ask(f"press {row['cx']} {row['cy']}")
        return {"tap": name, "found": row is not None}

    def kill(self):
        """A power cut."""
        self.process.kill()
        self.process.wait()

    def quit(self):
        """The exit code: a sanitizer's finding makes it non-zero."""
        try:
            self.process.stdin.write("quit\n")
            self.process.stdin.flush()
        except BrokenPipeError:
            pass
        return self.process.wait(timeout=30)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", type=int, default=8191)
    parser.add_argument("--size", default="320x240")
    parser.add_argument("--shape", default="rect", choices=("rect", "round"))
    parser.add_argument("--state", help="where storage and settings are kept (default: a new directory)")
    parser.add_argument("--no-python", action="store_true", help="a board without PSRAM: no Python apps")
    arguments = parser.parse_args()
    executable, _ = build(python=not arguments.no_python)
    panel = Panel(executable, arguments.state or tempfile.mkdtemp(prefix="lan-panel-"), arguments.port, arguments.size,
                  {"LAN_SHAPE": arguments.shape})
    print(f"http://127.0.0.1:{arguments.port}/ - commands on stdin", flush=True)
    for line in sys.stdin:
        if line.strip() == "quit":
            break
        command = line.strip()
        if command == "widgets":
            said = panel.widgets()
        elif command.startswith("tap "):
            said = panel.tap(command[4:])
        else:
            said = panel.ask(command)
        print(harness.json.dumps(said), flush=True)
        time.sleep(0.05)
    return panel.quit()


if __name__ == "__main__":
    sys.exit(main())
