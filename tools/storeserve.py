#!/usr/bin/env python3
"""Serve a generated store next to QEMU, on the host end of the guest's link.

The guest reaches the pod's loopback at 10.0.2.2 (SLIRP), so binding here is
what puts a store in front of the panel without publishing anything. What it
serves is tools/mkstore.py's real output - catalogue.json and one channel per
published set - rather than a hand-written fixture, so the thing under test is
the generator as well as the plugin.

Images are served too. A channel's `url` is relative to the channel, and
mkstore writes it as ../../img/<set>.bin, so the tree it generates is the tree
that has to be served for a follow to resolve into a real download.
"""
import http.server
import os
import socketserver
import sys
from pathlib import Path

ROOT = Path(sys.argv[1] if len(sys.argv) > 1 else "/tmp/store-site")
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 8088


class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **kw):
        super().__init__(*a, directory=str(ROOT), **kw)

    def log_message(self, fmt, *args):
        # One line per request, on stderr, so a test can assert the panel
        # actually asked - a green screen and no request is a cache, not a
        # fetch.
        sys.stderr.write("store: %s\n" % (fmt % args))
        sys.stderr.flush()


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


if __name__ == "__main__":
    os.chdir(ROOT)
    with Server(("0.0.0.0", PORT), Handler) as srv:
        sys.stderr.write("store: serving %s on :%d\n" % (ROOT, PORT))
        sys.stderr.flush()
        srv.serve_forever()
