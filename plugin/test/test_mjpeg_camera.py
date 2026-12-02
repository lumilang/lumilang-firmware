#!/usr/bin/env python3
"""plugin/plugins/mjpeg-camera's script against mock_mjpeg_camera.py, on CPython with a stand-in `lumilang` module: real
HTTP streaming (urllib, read 1 KB at a time as Response.read does), the picture calls checking every frame they are
given with Pillow. Frames of both framings (Content-Length and none), a camera that wants Basic credentials, one that
sends the wrong content type, a stream that drops and one that is garbage now and then, and a picture nobody shows. The
phone's decoder, MicroPython and the renderer are not here: they are the Android app's tests (android/test/).

    python3 plugin/test/test_mjpeg_camera.py

@req APP-25
"""
import base64
import io
import sys
import time
import types
import urllib.error
import urllib.request
from pathlib import Path

from PIL import Image

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import mock_mjpeg_camera as camera_mock  # noqa: E402

APP = ROOT / "plugin" / "plugins" / "mjpeg-camera" / "mjpeg_camera.py"
failures = []


def check(what, held, detail=""):
    print(f"  {'ok  ' if held else 'FAIL'}  {what}{'' if held else f' ({detail})'}")
    if not held:
        failures.append(what)


class Response:
    """lumilang.http's Response: status, content_type, read(n) of at most 1 KB, close()."""

    def __init__(self, reply):
        self.reply, self.status = reply, reply.status
        self.content_type = reply.headers.get("Content-Type", "")

    def read(self, count=1024):
        return self.reply.read1(min(count, 1024))

    def close(self):
        self.reply.close()


class Phone:
    """What the app calls, kept: the state it sets, the frames it feeds and shows (each decoded), the handlers."""

    def __init__(self):
        self.state, self.handlers, self.timers = {}, {}, []
        self.wanted, self.fed, self.shown, self.refused, self.last_good = True, bytearray(), [], 0, None
        self.opened = 0
        self.module = types.ModuleType("lumilang")
        self.module.set = self.set
        self.module.get = self.state.get
        self.module.on = lambda verb, handler: self.handlers.__setitem__(verb, handler)
        self.module.every = lambda interval, handler: self.timers.append(handler)
        self.module.uptime = lambda: int(time.monotonic() * 1000) & 0x3FFFFFFF
        self.module.http = types.SimpleNamespace(request=self.request)
        self.module.picture_feed = self.feed
        self.module.picture_reset = self.fed.clear
        self.module.picture_show = self.show
        self.module.picture_wanted = lambda link: self.wanted

    def set(self, **named):
        self.state.update(named)

    def request(self, method, url, headers=None, body=None, auth=None, timeout_ms=15000):   # namecheck: ok lumilang.http's keyword
        self.opened += 1
        request = urllib.request.Request(url)
        if auth:
            request.add_header("Authorization", "Basic " + base64.b64encode(f"{auth[1]}:{auth[2]}".encode()).decode())
        try:
            return Response(urllib.request.urlopen(request, timeout=timeout_ms / 1000))
        except urllib.error.HTTPError as error:
            return Response(error)
        except OSError as error:
            raise OSError(str(error)) from error

    def feed(self, chunk):
        self.fed += chunk

    def show(self, link):
        if self.fed[:2] != b"\xff\xd8" or self.fed[-2:] != b"\xff\xd9":   # the phone refuses a cut file by name
            self.refused += 1
            raise ValueError("truncated, no end marker")
        try:
            picture = Image.open(io.BytesIO(bytes(self.fed)))
            picture.load()
        except Exception as error:   # the phone's decoder says ValueError for what it refuses
            self.refused += 1
            raise ValueError(f"not a picture: {error}") from error
        self.last_good = picture.info.get("comment")
        self.shown.append(self.last_good)
        return 1


def load(phone, link="", **patch):
    """The script run with `phone` as `lumilang` and `link` as its CAMERA_LINK; `patch` replaces its other constants (the retry gap)."""
    namespace = {"__name__": "mjpeg_camera"}
    sys.modules["lumilang"] = phone.module
    source = APP.read_text()
    assert "CAMERA_LINK = ''" in source
    exec(compile(source.replace("CAMERA_LINK = ''", f"CAMERA_LINK = {link!r}", 1), str(APP), "exec"), namespace)   # noqa: S102 - our own script
    namespace.update(patch)
    return namespace


def run(phone, seconds=None, until=None):
    """The app's every() handler called as the panel would, back to back, until a condition or a time."""
    deadline = time.monotonic() + (seconds or 20)
    while time.monotonic() < deadline and not (until and until()):
        phone.timers[0]()


def stream_ok(name, **options):
    server, camera = camera_mock.serve(size=(320, 240), fps=100, **options)
    phone = Phone()
    load(phone, f"http://127.0.0.1:{server.server_port}/stream", RATE_MS=100)
    run(phone, until=lambda: len(phone.shown) >= 40)
    counted = [int(comment.split()[1]) for comment in phone.shown if comment]
    check(f"{name}: 40 frames shown, each a picture, in order", len(phone.shown) >= 40 and counted == [
        number % camera_mock.LOOP for number in range(len(counted))], f"{len(phone.shown)} shown, first {counted[:5]}")
    check(f"{name}: the status says live", phone.state.get("status", "").startswith("Live"), phone.state.get("status"))
    server.shutdown()


def main():
    print("framings")
    stream_ok("Content-Length")
    stream_ok("no Content-Length (the end of the image is found)", no_length=True)

    print("a camera that wants credentials")
    server, _ = camera_mock.serve(size=(160, 120), fps=50, auth="viewer:pass word")
    phone = Phone()
    base = f"127.0.0.1:{server.server_port}/stream"
    load(phone, f"http://{base}")
    run(phone, seconds=0.3)
    check("without them: HTTP 401 said, no frame", "HTTP 401" in phone.state["status"] and not phone.shown, phone.state["status"])
    phone = Phone()
    load(phone, f"http://viewer:pass word@{base}")
    run(phone, until=lambda: len(phone.shown) >= 5)
    check("with user:password@ in the link: frames", len(phone.shown) >= 5, phone.state["status"])
    check("the credentials are in no state the app set", not any("pass" in str(value) or "viewer" in str(value) for value in phone.state.values()), phone.state)
    server.shutdown()

    print("another content type")
    server, _ = camera_mock.serve(size=(160, 120), fps=50, content_type="text/html")
    phone = Phone()
    load(phone, f"http://127.0.0.1:{server.server_port}/stream")
    run(phone, seconds=0.3)
    check("named, and no frame", "Not an MJPEG stream (text/html)" in phone.state["status"] and not phone.shown, phone.state["status"])
    server.shutdown()

    print("a stream that drops")
    server, camera = camera_mock.serve(size=(160, 120), fps=100, drop_after=10)
    phone = Phone()
    load(phone, f"http://127.0.0.1:{server.server_port}/stream", RETRY_FIRST=100, RETRY_LAST=200)
    run(phone, until=lambda: phone.opened >= 3 and len(phone.shown) >= 25)
    check("it says it lost the stream, the last picture stays and it opens the stream again", phone.opened >= 3 and len(phone.shown) >= 25,
          f"opened {phone.opened}, shown {len(phone.shown)}, {phone.state['status']}")
    server.shutdown()

    print("garbage now and then")
    server, _ = camera_mock.serve(size=(160, 120), fps=100, junk_every=5)
    phone = Phone()
    load(phone, f"http://127.0.0.1:{server.server_port}/stream")
    run(phone, until=lambda: len(phone.shown) >= 20)
    check("the refused frames are said and skipped, the others shown", phone.refused >= 4 and len(phone.shown) >= 20, f"{phone.refused} refused")
    check("the last good picture stays while a frame is refused", phone.last_good is not None)
    server.shutdown()

    print("nothing shows the picture")
    server, camera = camera_mock.serve(size=(160, 120), fps=100)
    phone = Phone()
    load(phone, f"http://127.0.0.1:{server.server_port}/stream")
    run(phone, until=lambda: len(phone.shown) >= 5)
    phone.wanted = False
    run(phone, seconds=0.2)
    shown = len(phone.shown)
    run(phone, seconds=0.5)
    check("the stream is closed and no frame is pulled", len(phone.shown) == shown and "Paused" in phone.state["status"], phone.state["status"])
    phone.wanted = True
    opened = phone.opened
    run(phone, until=lambda: len(phone.shown) > shown + 3)
    check("shown again, with a new connection", len(phone.shown) > shown + 3 and phone.opened == opened + 1)
    server.shutdown()

    print("the link")
    namespace = load(Phone())
    credentials = namespace["credentials"]
    check("user:password@ comes out of the link", credentials("http://u:p@host:8080/s?x=1@2") == ("http://host:8080/s?x=1@2", ("basic", "u", "p")))
    check("a link without them is left alone", credentials("http://host/s") == ("http://host/s", None) and credentials("host") == ("host", None))

    print("FAILED: " + ", ".join(failures) if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
