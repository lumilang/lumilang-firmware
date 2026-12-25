#!/usr/bin/env python3
"""mklib.py: a published version names its bytes forever, and a library only moves up.

@req FMT-5
@req WEB-18
"""
import http.server
import json
import os
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import mklib  # noqa: E402

FAILS = []
LIB = "ha-{v}.lib.json"


def check(ok, what):
    print(("  ok    " if ok else "  FAIL  ") + what)
    if not ok:
        FAILS.append(what)


def built(tmp, version, body="a"):
    p = Path(tmp) / f"built-{version}-{body}.lib.json"
    p.write_text(json.dumps({"lumilang": 1, "lib": "ha", "version": version, "components": {"x": body}}) + "\n")
    return p


def why(fn, *a, **k):
    try:
        fn(*a, **k)
    except mklib.Refused as e:
        return str(e)
    return ""


def order(root):
    return list(json.loads((Path(root) / "index.json").read_text()))


def test_publish(tmp):
    root = Path(tmp) / "lib"
    for v in ("1.0.0", "1.1.0", "1.2.0"):
        mklib.publish(built(tmp, v, v), root, v, LIB)
    check(order(root) == ["1.0.0", "1.1.0", "1.2.0"], "versions are listed in publish order")
    check((root / "1.1.0" / "ha-1.1.0.lib.json").read_bytes() == built(tmp, "1.1.0", "1.1.0").read_bytes(),
          "the served file is the built bytes, named for its version")
    mklib.publish(built(tmp, "1.1.0", "1.1.0"), root, "1.1.0", LIB)
    check(order(root) == ["1.0.0", "1.1.0", "1.2.0"], "republishing a version that is not last keeps the order")
    check("bump library.json" in why(mklib.publish, built(tmp, "1.1.0", "x"), root, "1.1.0", LIB),
          "other bytes at a published version are refused")
    mklib.publish(built(tmp, "1.1.0", "x"), root, "1.1.0", LIB, strict=False)
    check(built(tmp, "1.1.0", "1.1.0").read_bytes() == (root / "1.1.0" / "ha-1.1.0.lib.json").read_bytes(),
          "not strict (the virtual panel), the published bytes stay")
    for v in ("1.3.0", "1.4.0"):
        mklib.publish(built(tmp, v, v), root, v, LIB, pins=["1.0.0"], keep=2)
    check(order(root) == ["1.0.0", "1.3.0", "1.4.0"], "the last `keep` stay, plus the pins")
    check(not (root / "1.1.0").exists(), "a pruned version's folder goes")
    listed = json.loads((root / "index.json").read_text())
    check([version for version in listed if listed[version].get("pinned")] == ["1.0.0"], "only a pin is marked pinned")
    mklib.publish(built(tmp, "1.5.0", "1.5.0"), root, "1.5.0", LIB, pins=["1.0.0"], keep=1, named=["1.3.0"])
    check(order(root) == ["1.0.0", "1.3.0", "1.5.0"], "a named version stays, unmarked")


def gh_pages(tmp, files):
    repo = Path(tmp) / "gh"
    repo.mkdir()
    for path, blob in files.items():
        (repo / path).parent.mkdir(parents=True, exist_ok=True)
        (repo / path).write_bytes(blob)
    for cmd in (["init", "-q"], ["add", "-A"], ["-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "p"]):
        subprocess.run(["git", "-C", str(repo), *cmd], check=True, capture_output=True)
    return repo


def test_check(tmp):
    pub = Path(tmp) / "pub"
    for v in ("1.0.0", "1.2.0", "1.1.0"):
        mklib.publish(built(tmp, v, v), pub, v, LIB)
    files = {f"s/lib/ha/{p.relative_to(pub)}": p.read_bytes() for p in pub.rglob("*") if p.is_file()}
    repo = gh_pages(tmp, files)
    cwd = Path.cwd()
    os.chdir(repo)
    try:
        empty = mklib.check(built(tmp, "1.0.0"), "HEAD", "s/lib/other")
        check("the first published" in empty, "nothing published yet is not a failure, and needs no --against")
        check("unchanged" in mklib.check(built(tmp, "1.1.0", "1.1.0"), "HEAD", "s/lib/ha"),
              "unchanged bytes at a published version pass")
        check("bump" in why(mklib.check, built(tmp, "1.1.0", "z"), "HEAD", "s/lib/ha"),
              "a PR that changes a published version is refused")
        check("not above 1.2.0" in why(mklib.check, built(tmp, "1.1.5"), "HEAD", "s/lib/ha"),
              "a version below the highest published is refused, whatever the list order")
        prev = Path(tmp) / "prev.lib.json"
        out = mklib.check(built(tmp, "1.3.0"), "HEAD", "s/lib/ha", prev)
        check("against 1.2.0" in out and prev.read_bytes() == files["s/lib/ha/1.2.0/ha-1.2.0.lib.json"],
              "--against is the highest published version of the same major (semver, not list order)")
        prev.unlink()
        out = mklib.check(built(tmp, "2.0.0"), "HEAD", "s/lib/ha", prev)
        check("new major" in out and not prev.exists(), "a new major is not held to the old one's contract")
        check(why(mklib.check, built(tmp, "3.0.0"), "no-such-ref", "s/lib/ha").startswith("infra:"),
              "a git failure is reported as infrastructure, not a library error")
    finally:
        os.chdir(cwd)


class Pages(http.server.BaseHTTPRequestHandler):
    files, asked, fail_first = {}, [], 0

    def do_GET(self):
        Pages.asked.append(self.path)
        body = None if Pages.fail_first else Pages.files.get(self.path.split("?")[0])
        Pages.fail_first = max(0, Pages.fail_first - 1)
        self.send_response(200 if body is not None else 404)
        self.end_headers()
        if body is not None:
            self.wfile.write(body)

    def log_message(self, *a):
        pass


def test_readback(tmp):
    root = Path(tmp) / "rb"
    mklib.publish(built(tmp, "1.0.0"), root, "1.0.0", LIB)
    srv = http.server.HTTPServer(("127.0.0.1", 0), Pages)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    base = f"http://127.0.0.1:{srv.server_address[1]}/"
    try:
        Pages.files = {"/lib/ha/index.json": (root / "index.json").read_bytes(),
                       "/lib/ha/1.0.0/ha-1.0.0.lib.json": (root / "1.0.0" / "ha-1.0.0.lib.json").read_bytes()}
        Pages.asked, Pages.fail_first = [], 1
        check(why(mklib.readback, base, "lib/ha", "1.0.0", LIB, tries=3, pause=0) == "",
              "readback accepts the file index.json names, after a 404 while Pages catches up")
        check(all("?" in p for p in Pages.asked) and len(set(Pages.asked)) == len(Pages.asked),
              "every request is cache-busted, and differently each attempt")
        Pages.files["/lib/ha/1.0.0/ha-1.0.0.lib.json"] = b"other bytes"
        check("is not the file" in why(mklib.readback, base, "lib/ha", "1.0.0", LIB, tries=1, pause=0),
              "readback refuses bytes the index does not name")
        check("does not list 9.9.9" in why(mklib.readback, base, "lib/ha", "9.9.9", LIB, tries=2, pause=0),
              "readback refuses a version Pages never listed")
    finally:
        srv.shutdown()


def test_check_against_the_site(folder):
    published = Path(folder) / "published"
    for version in ("1.0.0", "1.2.0"):
        mklib.publish(built(folder, version, version), published, version, LIB)
    server = http.server.HTTPServer(("127.0.0.1", 0), Pages)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    site = f"http://127.0.0.1:{server.server_address[1]}/"
    try:
        Pages.files = {f"/s/lib/ha/{path.relative_to(published)}": path.read_bytes() for path in published.rglob("*") if path.is_file()}
        Pages.asked, Pages.fail_first = [], 0
        previous = Path(folder) / "previous.lib.json"
        out = mklib.check(built(folder, "1.3.0"), site, "s/lib/ha", previous)
        check("against 1.2.0" in out and previous.read_bytes() == Pages.files["/s/lib/ha/1.2.0/ha-1.2.0.lib.json"],
              "the served site stands for the published libraries, --against included")
        check("the first published" in mklib.check(built(folder, "1.0.0"), site, "s/lib/other"), "a 404 on the site is nothing published")
        check("not above 1.2.0" in why(mklib.check, built(folder, "1.1.5"), site, "s/lib/ha"), "a version below the site's highest is refused")
    finally:
        server.shutdown()
    check(why(mklib.check, built(folder, "3.0.0"), site, "s/lib/ha").startswith("infra:"), "an unreachable site is infrastructure")


def main():
    for test in (test_publish, test_check, test_check_against_the_site, test_readback):
        with tempfile.TemporaryDirectory() as tmp:
            test(tmp)
    print(f"\n{len(FAILS)} failed")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
