#!/usr/bin/env python3
"""A camera that serves an MJPEG stream (multipart/x-mixed-replace) of a generated animation, for the Android app's
camera screen and tests. @req APP-25

    python3 plugin/test/mock_mjpeg_camera.py [--port 8099] [--size 640x480] [--fps 25] [--quality 80]
        [--no-length] [--auth USER:PASSWORD] [--drop-after N] [--stall-after N] [--junk-every N] [--content-type TYPE]

GET /stream is the stream; GET /snapshot one frame as image/jpeg. Frames are drawn from their number (a ball, a bar and
the number itself, so a picture says which frame it is) and carry it in a JPEG comment `frame N`; the same N gives the
same bytes. --no-length leaves Content-Length out of each part, so a reader must find the end of the image;
--auth asks for Basic credentials (else 401); --drop-after closes the connection after N frames and --stall-after
stops sending after N frames while it stays open; --junk-every makes every Nth frame garbage; --content-type
changes the stream's. Prints the address and, when the stream ends, the frames it sent.
"""
import argparse
import base64
import io
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from PIL import Image, ImageDraw

BOUNDARY = "mockframe"
LOOP = 50   # frames drawn once and sent again, so a high rate costs no drawing


def frame_bytes(number, width, height, quality):
    """The JPEG of frame `number`: a ball on a gradient, a bar and the number, with `frame N` in a comment."""
    ramp = Image.linear_gradient("L").resize((width, height))
    image = Image.merge("RGB", (ramp, ramp.transpose(Image.Transpose.FLIP_TOP_BOTTOM), Image.new("L", (width, height), 90)))
    draw = ImageDraw.Draw(image)
    position = number % LOOP / LOOP
    radius = height // 8
    centre = (int(radius + position * (width - 2 * radius)), height // 2)
    draw.ellipse([centre[0] - radius, centre[1] - radius, centre[0] + radius, centre[1] + radius], fill=(240, 60, 40))
    draw.rectangle([0, height - height // 12, int(position * width), height], fill=(255, 255, 255))
    draw.text((8, 8), f"frame {number}", fill=(255, 255, 255))
    out = io.BytesIO()
    image.save(out, "JPEG", quality=quality, comment=f"frame {number}".encode())
    return out.getvalue()


class Camera:
    def __init__(self, width, height, fps, quality, options):
        self.width, self.height, self.fps, self.quality = width, height, fps, quality
        self.options = options
        self.sent = 0
        self.frames = {}

    def frame(self, number):
        if self.options.junk_every and number % self.options.junk_every == 0:
            return b"\xff\xd8 this frame is not a picture \xff\xd9"
        key = number % LOOP
        if key not in self.frames:
            self.frames[key] = frame_bytes(number % LOOP, self.width, self.height, self.quality)
        return self.frames[key]

    def allowed(self, header):
        if not self.options.auth:
            return True
        return header == "Basic " + base64.b64encode(self.options.auth.encode()).decode()


def handler_for(camera):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *unused):
            pass

        def do_GET(self):
            if not camera.allowed(self.headers.get("Authorization", "")):
                self.send_response(401)
                self.send_header("WWW-Authenticate", 'Basic realm="camera"')
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            if self.path.startswith("/snapshot"):
                body = camera.frame(1)
                self.send_response(200)
                self.send_header("Content-Type", "image/jpeg")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            elif self.path.startswith("/stream"):
                self.stream()
            else:
                self.send_error(404)

        def stream(self):
            kind = camera.options.content_type or f"multipart/x-mixed-replace; boundary={BOUNDARY}"
            self.send_response(200)
            self.send_header("Content-Type", kind)
            self.send_header("Connection", "close")
            self.end_headers()
            self.close_connection = True
            started, number = time.monotonic(), 0
            try:
                while True:
                    if camera.options.drop_after and number >= camera.options.drop_after:
                        return
                    if camera.options.stall_after and number >= camera.options.stall_after:
                        time.sleep(3600)
                    body = camera.frame(number)
                    head = f"--{BOUNDARY}\r\nContent-Type: image/jpeg\r\n"
                    head += "" if camera.options.no_length else f"Content-Length: {len(body)}\r\n"
                    self.wfile.write(head.encode() + b"\r\n" + body + b"\r\n")
                    self.wfile.flush()
                    number += 1
                    camera.sent += 1
                    time.sleep(max(0.0, started + number / camera.fps - time.monotonic()))
            except (BrokenPipeError, ConnectionResetError):
                pass

    return Handler


def serve(port=0, size=(640, 480), fps=25, quality=80, host="127.0.0.1", **options):
    """(the server, the camera): started on a thread of its own; port 0 takes a free one."""
    defaults = dict(no_length=False, auth="", drop_after=0, stall_after=0, junk_every=0, content_type="")
    camera = Camera(size[0], size[1], fps, quality, argparse.Namespace(**{**defaults, **options}))
    server = ThreadingHTTPServer((host, port), handler_for(camera))
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server, camera


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--port", type=int, default=8099)
    parser.add_argument("--size", default="640x480")
    parser.add_argument("--fps", type=float, default=25)
    parser.add_argument("--quality", type=int, default=80)
    parser.add_argument("--no-length", action="store_true")
    parser.add_argument("--auth", default="")
    parser.add_argument("--drop-after", type=int, default=0)
    parser.add_argument("--stall-after", type=int, default=0)
    parser.add_argument("--junk-every", type=int, default=0)
    parser.add_argument("--content-type", default="")
    parser.add_argument("--host", default="127.0.0.1", help="the address to listen on; 0.0.0.0 for an emulator's 10.0.2.2")
    arguments = parser.parse_args()
    width, height = (int(side) for side in arguments.size.split("x"))
    options = {name: value for name, value in vars(arguments).items() if name not in ("port", "size", "fps", "quality", "host")}
    camera = Camera(width, height, arguments.fps, arguments.quality, argparse.Namespace(**options))
    server = ThreadingHTTPServer((arguments.host, arguments.port), handler_for(camera))
    server.daemon_threads = True
    print(f"camera on http://{arguments.host}:{arguments.port}/stream, {width}x{height} at {arguments.fps:g} frames a second", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print(f"{camera.sent} frames sent", file=sys.stderr)


if __name__ == "__main__":
    main()
