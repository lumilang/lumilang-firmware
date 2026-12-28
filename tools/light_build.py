#!/usr/bin/env python3
"""light_build - the panel and its screens on a Linux machine without ESP-IDF; DEVELOPING.md is the guide.

    python3 tools/light_build.py panel                 the panel's own code as a Linux process, on a page you can click
    python3 tools/light_build.py browser [DOCUMENT]    a LumiLang document drawn by the engine inside your browser
    python3 tools/light_build.py test [PLUGIN ...]     the plugins' tests
    python3 tools/light_build.py run COMMAND ...       COMMAND with the fetched libraries in its environment

Each fetches what it needs once, at the pins this repository keeps (tools/fetchdep.py), into ~/.cache/fetchdep. `panel` builds
again and restarts when a source changes; `browser` draws again when the document or its .state.json changes. @req LAB-30
"""
import argparse
import hashlib
import http.server
import importlib.util
import json
import os
import queue
import secrets
import shutil
import subprocess
import sys
import threading
import time
import urllib.parse
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
PAGES = HERE / "light_build"
BUILD = PAGES / "build"
SOURCES = ("panel/main", "panel/components", "components", "plugin/plugins", "plugin/caps", "plugin/host", "components/board_fp",
           "lumilang-engine/lumilang/engine", "lumilang-engine/lumilang/include", "lumilang-engine/lumilang/ports")
PINS = {"LVGL_DIR": "lumilang-engine/host/deps/lvgl.json", "CJSON_DIR": "plugin/plugins/samsung-proto/deps/cjson.json"}
COMPILER_PIN = "tools/wasmsim/deps/wasi-sdk.json"


def fetched(pin):
    """The directory of a pinned download, fetched first when it is not here."""
    import fetchdep
    print(f"light_build: {pin}", flush=True)
    try:
        return fetchdep.source_dir(ROOT / pin)
    except fetchdep.FetchError as error:
        sys.exit(f"light_build: {pin}: {error}")


def prepare(wasm=False):
    """Refuse a machine that cannot build, and name the fetched libraries in this process's environment."""
    if not sys.platform.startswith("linux"):
        sys.exit("light_build: this needs Linux; on Windows run it inside WSL 2 (DEVELOPING.md)")
    if not (ROOT / "lumilang-engine" / "host").is_dir() or not (ROOT / "lumilang-tools" / "packages").is_dir():
        sys.exit("light_build: run this first: git submodule update --init --depth 1 lumilang-engine lumilang-tools lumilang-interfaces")
    missing = [tool for tool in ("git", "cc", "make", "ar") if not shutil.which(tool)]
    if importlib.util.find_spec("yaml") is None:   # boardgen reads boards/*.yml with it
        missing.append("PyYAML")
    if missing:
        sys.exit(f"light_build: {', '.join(missing)} not found: sudo apt install git python3 python3-yaml build-essential")
    os.environ.pop("IDF_PATH", None)   # an installed ESP-IDF may be another version: everything comes from the pins
    for variable, pin in PINS.items():
        if not os.environ.get(variable):
            os.environ[variable] = str(fetched(pin))
    if wasm and not os.environ.get("WASI_SDK"):
        os.environ["WASI_SDK"] = str(next(fetched(COMPILER_PIN).glob("wasi-sdk-*")))


class LivePanel:
    """The panel's process: its picture, its touch, and a new build of it whenever a source changes."""

    def __init__(self, arguments):
        self.size = [*arguments.size.split("x"), arguments.shape]
        self.apps = [word for app in arguments.with_ for word in ("--with", app)]
        self.folder = BUILD / str(arguments.port)   # a second panel on another port has its own
        self.folder.mkdir(parents=True, exist_ok=True)
        self.binary = self.folder / "panel"
        self.lock = threading.RLock()
        self.process = None
        self.lines = None
        self.owed = 0   # answers a slow panel has not given yet
        self.built_from = newest_source()
        self.note = ""

    def build(self):
        done = subprocess.run([sys.executable, str(ROOT / "plugin" / "host" / "live_panel.py"), "--out", str(self.binary) + ".new", *self.apps])
        if done.returncode == 0:
            os.replace(str(self.binary) + ".new", self.binary)
        return done.returncode == 0

    def start(self):
        with self.lock:
            self.stop()
            # What the panel keeps (a pairing) and who it is survive a restart, as they do on a board.
            environment = {"CAP_KEEP_DIR": str(self.folder / "keep"), "PANEL_SEED": self.identity(), **os.environ}
            Path(environment["CAP_KEEP_DIR"]).mkdir(parents=True, exist_ok=True)
            self.owed = 0
            self.process = subprocess.Popen([str(self.binary), *self.size], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                            stderr=subprocess.STDOUT, text=True, errors="replace", env=environment)
            self.lines = queue.Queue()
            threading.Thread(target=self.read, args=(self.process, self.lines), daemon=True).start()

    def identity(self):
        """Random words made once for this folder: another folder is another panel to a server."""
        kept = self.folder / "identity"
        if not kept.exists():
            kept.write_text(secrets.token_hex(16))
        return kept.read_text()

    @staticmethod
    def read(process, lines):
        """Every line the panel prints: its log to the terminal, the ends of its answers to ask()."""
        for line in process.stdout:
            if line.startswith("@@DONE"):
                lines.put(True)
            elif not line.startswith("@@"):
                print(line, end="", flush=True)
        lines.put(False)

    def stop(self):
        if self.process and self.process.poll() is None:
            self.process.kill()
            self.process.wait()

    def ask(self, command):
        """Send one of host_live.c's commands and wait for its answer; False when the panel has stopped."""
        with self.lock:
            if self.process.poll() is not None:
                self.note = f"the panel stopped (exit {self.process.returncode}); see the terminal. It starts again when a source changes."
                return False
            try:
                self.process.stdin.write(command + "\n")
                self.process.stdin.flush()
                self.owed += 1
                while self.owed:   # a late answer belongs to the command before this one
                    if not self.lines.get(timeout=10):
                        return False
                    self.owed -= 1
                return True
            except (OSError, queue.Empty):
                return False

    def picture(self):
        shot = self.folder / "screen.png"
        with self.lock:
            return shot.read_bytes() if self.ask(f"shot {shot}") else b""

    def frame(self, seen):
        """(tag, picture) once the screen differs from the one tagged `seen`, or what there is after two seconds."""
        until = time.monotonic() + 2
        while True:
            picture = self.picture()
            tag = hashlib.sha256(picture + self.note.encode()).hexdigest()[:16]
            if tag != seen or time.monotonic() > until:
                return tag, picture
            time.sleep(0.04)

    def watch(self):
        seen = self.built_from   # taken before the first build: a file saved during it is built next
        while True:
            time.sleep(1)
            now = newest_source()
            if now == seen:
                continue
            seen = now
            print("light_build: a source changed, building", flush=True)
            self.note = "building ..."
            built = self.build()
            self.note = "" if built else "the build failed; see the terminal. This is still the last good panel."
            if built:
                self.start()
            print("light_build: " + ("the new panel runs" if built else "the build failed"), flush=True)


def newest_source():
    """(count, newest change) of the C sources and plugin manifests, without the build's own output."""
    times = []
    for folder in SOURCES:
        for directory, folders, files in os.walk(ROOT / folder):
            folders[:] = [name for name in folders if name not in ("build", "managed_components", "node_modules")]
            times += [os.stat(os.path.join(directory, name)).st_mtime_ns for name in files if name.endswith((".c", ".h", ".inc", ".json", ".yml"))
                      and os.path.exists(os.path.join(directory, name))]
    return len(times), max(times)


class Page(http.server.BaseHTTPRequestHandler):
    """The page of one mode. `routes` maps a path to a function of the query that returns (type, bytes[, headers])."""
    routes = {}
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        address = urllib.parse.urlsplit(self.path)
        route = self.routes.get(address.path)
        # Another web site in the same browser may neither read the panel (a rebound name) nor press it (its requests cannot carry the header).
        local = self.headers.get("Host", "").rsplit(":", 1)[0] in ("localhost", "127.0.0.1")
        if not local or (address.path == "/touch" and not self.headers.get("X-Light-Build")):
            route = None
        kind, body, *headers = route(dict(urllib.parse.parse_qsl(address.query))) if route else ("text/plain", b"not here")
        self.send_response(200 if route else 404)
        for name, value in {"Content-Type": kind, "Content-Length": str(len(body)), "Cache-Control": "no-store", **(headers[0] if headers else {})}.items():
            self.send_header(name, value)
        try:
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):   # the page was closed or reloaded meanwhile
            self.close_connection = True

    def log_message(self, *_):
        """Quiet: the terminal is the panel's log."""


def as_json(value):
    return "application/json", json.dumps(value).encode()


def file_route(path, kind):
    return lambda query: (kind, path.read_bytes())


def serve(port, routes):
    Page.routes = routes
    try:
        server = http.server.ThreadingHTTPServer(("127.0.0.1", port), Page)
    except OSError as error:
        sys.exit(f"light_build: port {port}: {error.strerror}; choose another with --port")
    print(f"\nlight_build: open http://localhost:{port}/   (Ctrl-C stops it)\n", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


def command_panel(arguments):
    prepare()
    panel = LivePanel(arguments)
    if not panel.build():
        return 1
    if arguments.build_only:
        return 0
    panel.start()
    threading.Thread(target=panel.watch, daemon=True).start()

    def frame(query):
        tag, picture = panel.frame(query.get("seen", ""))
        return "image/png", picture, {"X-Frame": tag, "X-Note": panel.note, "X-Shape": arguments.shape}

    def touch(query):
        x, y = int(query["x"]), int(query["y"])
        return as_json(panel.ask(f"touch {x} {y}" if query["down"] == "1" else "release"))

    try:
        serve(arguments.port, {"/": file_route(PAGES / "panel.html", "text/html; charset=utf-8"), "/frame": frame, "/touch": touch})
    finally:
        panel.stop()
    return 0


def build_engine():
    """render.wasm and the table of its per-widget statics, as the published simulator builds them."""
    for folder in ("websim", "wasmsim"):
        sys.path.insert(0, str(HERE / folder))
    import mkwebsim
    import wasmsim
    print("light_build: building the engine for the browser", flush=True)
    module = Path(mkwebsim.build_wasm(rebuild=True, python=True))
    return module, wasmsim.BUILD / "render-py.ctx.json"


def command_browser(arguments):
    prepare(wasm=True)
    documents = {path.parent.name + "/" + path.name.replace(".lumi.json", ""): path
                 for path in sorted((ROOT / "lumilang" / "examples").glob("*/*.lumi.json"))}
    first = "thermostat/thermostat"
    if arguments.document:
        own = Path(arguments.document).resolve()
        if not own.is_file():
            sys.exit(f"light_build: {arguments.document} is no file")
        first = next((name for name, path in documents.items() if path.resolve() == own), own.name)
        documents[first] = own
    module, table = build_engine()
    if arguments.build_only:
        return 0
    sys.path.insert(0, str(ROOT / "lumilang"))
    import libdoc

    def document(query):
        path = documents[query["name"]]
        state = path.with_name(path.name.replace(".lumi.json", ".state.json"))
        try:
            text, error = libdoc.resolved_text(path), ""
            json.loads(text)
        except (OSError, ValueError, subprocess.SubprocessError, SystemExit) as fault:
            text, error = "", f"{path.name}: {str(fault)[:600]}"
            if not (ROOT / "node_modules" / ".bin" / "lumilanglib").exists() and not isinstance(fault, ValueError):
                error = f"{path.name} uses the shared library, which needs Node: npm ci --prefix lumilang-tools && npm ci"
        return as_json({"path": str(path), "document": text, "state": state.read_text() if state.exists() else None, "error": error})

    script = "text/javascript; charset=utf-8"
    serve(arguments.port, {
        "/": file_route(PAGES / "document.html", "text/html; charset=utf-8"),
        "/documents": lambda query: as_json({"first": first, "names": list(documents)}),
        "/document": document,
        "/render.wasm": file_route(module, "application/wasm"),
        "/render.ctx.json": file_route(table, "application/json"),
        "/lumilang-widget.js": file_route(HERE / "websim" / "lumilang-widget.js", script),
        "/wasi.js": file_route(HERE / "websim" / "wasi.js", script),
        "/contexts.js": file_route(HERE / "websim" / "contexts.js", script),
    })
    return 0


def command_test(arguments):
    prepare()
    return subprocess.run([sys.executable, str(ROOT / "plugin" / "host" / "harness.py"), "test", *arguments.plugins]).returncode


def command_run(arguments):
    prepare(wasm=any("wasm" in word or "websim" in word for word in arguments.command))
    return subprocess.run(arguments.command).returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True)
    panel = commands.add_parser("panel", help="the panel's own code as a Linux process, on a page you can click")
    panel.add_argument("--size", default="480x480", metavar="WxH")
    panel.add_argument("--shape", default="rect", choices=("rect", "round"))
    panel.add_argument("--with", dest="with_", action="append", metavar="PLUGIN", default=["calculator"], help="add this app (repeatable)")
    panel.set_defaults(function=command_panel)
    browser = commands.add_parser("browser", help="a LumiLang document drawn by the engine inside your browser")
    browser.add_argument("document", nargs="?", help="your .lumi.json; without it, the examples")
    browser.set_defaults(function=command_browser)
    for command in (panel, browser):
        command.add_argument("--port", type=int, default=8765)
        command.add_argument("--build-only", action="store_true", help="build and stop")
    test = commands.add_parser("test", help="the plugins' tests")
    test.add_argument("plugins", nargs="*")
    test.set_defaults(function=command_test)
    run = commands.add_parser("run", help="a command with the fetched libraries in its environment")
    run.add_argument("command", nargs=argparse.REMAINDER)
    run.set_defaults(function=command_run)
    arguments = parser.parse_args()
    return arguments.function(arguments)


if __name__ == "__main__":
    sys.exit(main())
