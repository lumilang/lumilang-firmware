#!/usr/bin/env python3
"""test_light_build - DEVELOPING.md's own commands start, answer and follow an edit, without ESP-IDF. @req LAB-30

    python3 tools/light_build/test_light_build.py [panel] [browser] [test]    all three without a word

The commands are read out of the guide, so a renamed option, file or example fails here. The guide's home folder is a scratch one.
"""
import contextlib
import json
import os
import re
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GUIDE = ROOT / "DEVELOPING.md"
TOOL = "python3 tools/light_build.py "
START_SECONDS = 420   # a first start downloads and compiles


def guide_blocks():
    """The guide's shell blocks, with continued lines joined."""
    return [block.replace("\\\n", " ") for block in re.findall(r"```sh\n(.*?)```", GUIDE.read_text(), re.S)]


def block_with(command):
    """The first block that holds this light_build.py command, as (lines before it, its line)."""
    for block in guide_blocks():
        lines = [line.split("  #")[0].strip() for line in block.splitlines()]
        for index, line in enumerate(lines):
            if re.fullmatch(re.escape(TOOL) + command, line):
                return lines[:index], line
    sys.exit(f"test_light_build: DEVELOPING.md no longer has the command {TOOL}{command}")


class Served:
    """One guide command that serves a page, on a free port."""

    def __init__(self, command, environment):
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            self.port = probe.getsockname()[1]
        self.log = tempfile.TemporaryFile("w+")
        self.process = subprocess.Popen(f"exec {command} --port {self.port}", shell=True, cwd=ROOT, env=environment, stdout=self.log,
                                        stderr=subprocess.STDOUT)   # in this group, so whoever stops the test stops it too

    def said(self):
        self.log.seek(0)
        return self.log.read()

    def until(self, what, ready, seconds):
        limit = time.monotonic() + seconds
        while time.monotonic() < limit:
            answer = ready()
            if answer:
                return answer
            if self.process.poll() is not None:
                break
            time.sleep(0.2)
        raise AssertionError(f"{what}: not within {seconds} s\n{self.said()[-3000:]}")

    def get(self, path, **query):
        address = f"http://127.0.0.1:{self.port}/{path}?{urllib.parse.urlencode(query)}"
        with urllib.request.urlopen(urllib.request.Request(address, headers={"X-Light-Build": "1"}), timeout=30) as answer:
            return answer.headers, answer.read()

    def stop(self):
        self.process.send_signal(signal.SIGINT)
        try:
            self.process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.process.kill()
            raise AssertionError("Ctrl-C does not stop it") from None


@contextlib.contextmanager
def served(command, environment):
    page = Served(command, environment)
    try:
        page.until("the page's address in the terminal", lambda: "light_build: open http://localhost:" in page.said(), START_SECONDS)
        yield page
    finally:
        page.stop()


def check_panel(environment):
    _, command = block_with("panel")
    with served(command, environment) as page:
        assert b"<canvas" in page.get("")[1], "the panel's page has no screen"

        def picture():
            headers, body = page.get("frame")
            return body.startswith(b"\x89PNG") and (headers["X-Frame"], body)

        page.until("a picture of the panel", picture, 20)

        def still():
            """The picture once it has stood for 4 s: the first screen's ring turns until its search ends."""
            headers, body = page.get("frame")
            for _ in range(2):   # the answer to a tag that is still right takes two seconds
                if page.get("frame", seen=headers["X-Frame"])[0]["X-Frame"] != headers["X-Frame"]:
                    return None
            return body

        before = page.until("a first screen that stands still", still, 60)
        for step in range(13):   # from the top edge down, as the guide opens the settings
            page.get("touch", x=240, y=2 + step * 30, down=1)
        page.get("touch", x=240, y=362, down=0)
        page.until("the drag from the top edge changes the screen", lambda: page.get("frame")[1] not in (b"", before), 10)
        os.utime(ROOT / "plugin/plugins/calculator/plugin.json")   # a save, without a change another test could read
        page.until("a saved source is built and started", lambda: "light_build: the new panel runs" in page.said(), 180)
        page.until("a picture of the new panel", picture, 20)


def check_browser(environment):
    copies, command = block_with(r"browser ~/\S+")
    subprocess.run("\n".join(copies), shell=True, cwd=ROOT, env=environment, check=True)
    own = Path(environment["HOME"], command.split("~/")[1])
    with served(command, environment) as page:
        first = json.loads(page.get("documents")[1])["first"]

        def document():
            return json.loads(page.get("document", name=first)[1])

        answer = document()
        assert first == own.name and answer["document"] and answer["state"] and not answer["error"], answer
        assert page.get("render.wasm")[1].startswith(b"\0asm"), "render.wasm is no WebAssembly module"
        for name in ("", "render.ctx.json", "lumilang-widget.js", "contexts.js", "wasi.js"):
            assert page.get(name)[1], f"/{name} is empty"
        own.write_text(own.read_text() + "}")
        assert document()["error"], "broken JSON is not reported"


def check_test(environment):
    _, command = block_with(r"test \w+")
    subprocess.run(command, shell=True, cwd=ROOT, env=environment, check=True)


CHECKS = {"panel": check_panel, "browser": check_browser, "test": check_test}


def main():
    names = sys.argv[1:] or list(CHECKS)
    signal.signal(signal.SIGINT, signal.default_int_handler)   # a background start ignores Ctrl-C, and its children would too
    failed = []
    with tempfile.TemporaryDirectory(prefix="light-build-") as home:
        cache = os.environ.get("FETCHDEP_CACHE", str(Path.home() / ".cache" / "fetchdep"))
        environment = {**os.environ, "HOME": home, "FETCHDEP_CACHE": cache}
        environment.pop("IDF_PATH", None)   # a machine without ESP-IDF, wherever this runs
        for name in names:
            began = time.monotonic()
            try:
                CHECKS[name](environment)
            except (AssertionError, OSError, subprocess.CalledProcessError) as fault:
                failed.append(name)
                print(f"FAIL {name}: {fault}")
            else:
                print(f"ok   {name}: {time.monotonic() - began:.0f} s", flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
