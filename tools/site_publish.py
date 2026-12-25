#!/usr/bin/env python3
"""site_publish - the firmware site's publishes, through the in-cluster receiver that lumilang.ai/firmware/ serves. @req CI-9

    python3 tools/site_publish.py published               the commit the served site was published from, "" before the first
    python3 tools/site_publish.py pull DIR                the served tree into DIR (empty before the first), to carry files forward
    python3 tools/site_publish.py push DIR ID COMMIT      DIR, whole, as publish ID of COMMIT; served at once
    python3 tools/site_publish.py fingerprint DIR         one sha256 of DIR's paths and bytes, its record left out: a step pushes only a change
    python3 tools/site_publish.py selftest

`published` reads published.json from the site (PANEL_FIRMWARE_ORIGIN less its unlisted directory) with no token; `pull` and
`push` talk to the receiver at FIRMWARE_SITE_UPLOAD with the Bearer token FIRMWARE_SITE_TOKEN (lumilang/private-infra,
README "Firmware site"). A publish id is never reused; the receiver refuses one twice.
"""
import hashlib
import io
import json
import os
import re
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

RECORD = "published.json"
COMMIT = re.compile(r"^[0-9a-f]{40}$")
ATTEMPTS, PAUSE_SECONDS, TIMEOUT_SECONDS = 3, 10, 300


class Refused(Exception):
    """A publish that may not go on; the job fails and nothing is served from it."""


def site_root(environment=os.environ):
    """https://host/firmware/ from PANEL_FIRMWARE_ORIGIN https://host/firmware/cvsfl/: the site is the origin's parent."""
    origin = environment.get("PANEL_FIRMWARE_ORIGIN", "")
    if not origin.startswith("https://") or not origin.endswith("/"):
        raise Refused(f"refused: PANEL_FIRMWARE_ORIGIN is {origin!r}, not an https address ending in /")
    return origin.rstrip("/").rsplit("/", 1)[0] + "/"


def read_root(environment=os.environ):
    """site_root() as CI reads it: through FIRMWARE_SITE_READ (the in-cluster site) when set, the same path below it."""
    root, inside = site_root(environment), environment.get("FIRMWARE_SITE_READ", "").rstrip("/")
    return inside + "/" + root.split("://", 1)[1].split("/", 1)[1] if inside else root


def receiver(environment=os.environ):
    address, token = environment.get("FIRMWARE_SITE_UPLOAD", ""), environment.get("FIRMWARE_SITE_TOKEN", "")
    if not address or not token:
        raise Refused("refused: FIRMWARE_SITE_UPLOAD and FIRMWARE_SITE_TOKEN must both be set (the release environment holds the token)")
    return address.rstrip("/"), {"Authorization": f"Bearer {token}"}


def call(request, attempts=ATTEMPTS):
    """The response bytes; a 4xx is the receiver's verdict and raises at once, a lost connection or a 5xx is tried again."""
    for attempt in range(1, attempts + 1):
        try:
            with urllib.request.urlopen(request, timeout=TIMEOUT_SECONDS) as response:
                return response.read()
        except urllib.error.HTTPError as error:
            body = error.read().decode(errors="replace")[:400]
            if error.code < 500 or attempt == attempts:
                raise Refused(f"refused: {request.get_method()} {request.full_url} answered {error.code}: {body}") from None
        except (urllib.error.URLError, OSError) as error:
            if attempt == attempts:
                raise Refused(f"infra: {request.get_method()} {request.full_url} failed {attempts} times: {error}") from None
        print(f"::warning::{request.get_method()} {request.full_url}: attempt {attempt} failed, trying again", file=sys.stderr)
        time.sleep(PAUSE_SECONDS * attempt)


def published(environment=os.environ, root=None):
    try:
        record = json.loads(call(urllib.request.Request((root or site_root(environment)) + RECORD)))
    except Refused as refused:
        if " answered 404" in str(refused):
            return ""
        raise
    commit = record.get("commit", "") if isinstance(record, dict) else ""
    if not COMMIT.match(commit):
        raise Refused(f"refused: {RECORD} names {commit!r}, not a commit")
    return commit


def pull(directory, environment=os.environ):
    address, headers = receiver(environment)
    target = Path(directory)
    target.mkdir(parents=True, exist_ok=True)
    try:
        body = call(urllib.request.Request(f"{address}/v1/current.tar", headers=headers))
    except Refused as refused:
        if " answered 404" in str(refused):
            print("nothing published yet: the first publish carries nothing forward")
            return 0
        raise
    with tarfile.open(fileobj=io.BytesIO(body)) as archive:
        for member in archive.getmembers():
            if not (member.isfile() or member.isdir()) or member.name.startswith("/") or ".." in Path(member.name).parts:
                raise Refused(f"refused: the served tree holds {member.name!r}")
        archive.extractall(target)
    print(f"pulled the served tree: {sum(1 for path in target.rglob('*') if path.is_file())} files")
    return 0


def push(directory, publish_id, commit, environment=os.environ):
    if not COMMIT.match(commit):
        raise Refused(f"refused: {commit!r} is not a commit")
    source = Path(directory)
    # The record goes in the tree, so the served site says what it was published from (`published`, ci_changes.py).
    (source / RECORD).write_text(json.dumps({"commit": commit, "id": publish_id}) + "\n")
    address, headers = receiver(environment)
    with tempfile.TemporaryFile() as packed:
        with tarfile.open(fileobj=packed, mode="w:gz", compresslevel=1) as archive:
            for path in sorted(source.rglob("*")):
                if path.is_symlink():
                    raise Refused(f"refused: {path} is a link; the site holds files and folders only")
                if path.is_file() and ".git" not in path.relative_to(source).parts:
                    archive.add(path, arcname=str(path.relative_to(source)), recursive=False)
        size = packed.tell()
        packed.seek(0)
        digest = hashlib.sha256()
        for chunk in iter(lambda: packed.read(1 << 20), b""):
            digest.update(chunk)
        packed.seek(0)
        request = urllib.request.Request(f"{address}/v1/sites/{publish_id}", packed.read(), method="PUT",
                                         headers={**headers, "X-Commit": commit, "X-Content-Sha256": digest.hexdigest(),
                                                  "Content-Type": "application/gzip"})
    record = json.loads(call(request, attempts=1))
    print(f"published {record['id']} of {record['commit']}: {record['files']} files, {record['shared']} unchanged, {size} bytes sent")
    return 0


def fingerprint(directory):
    source, digest = Path(directory), hashlib.sha256()
    for path in sorted(source.rglob("*")):
        relative = path.relative_to(source)
        if path.is_file() and str(relative) != RECORD and ".git" not in relative.parts:
            digest.update(str(relative).encode() + b"\0" + hashlib.sha256(path.read_bytes()).digest())
    return digest.hexdigest()


def selftest():
    import http.server
    import threading

    failures = []

    def check(ok, what):
        print(("ok   " if ok else "FAIL ") + what)
        ok or failures.append(what)

    state = {"tree": None, "ids": []}

    class Receiver(http.server.BaseHTTPRequestHandler):
        def reply(self, status, body):
            self.send_response(status)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            if self.path == "/firmware/published.json":
                return self.reply(200, state["tree"][RECORD]) if state["tree"] else self.reply(404, b"")
            if self.headers.get("Authorization") != "Bearer t":
                return self.reply(401, b"{}")
            if self.path != "/v1/current.tar" or not state["tree"]:
                return self.reply(404, b"{}")
            out = io.BytesIO()
            with tarfile.open(fileobj=out, mode="w") as archive:
                for name, data in state["tree"].items():
                    info = tarfile.TarInfo("./" + name)
                    info.size = len(data)
                    archive.addfile(info, io.BytesIO(data))
            self.reply(200, out.getvalue())

        def do_PUT(self):
            body = self.rfile.read(int(self.headers["Content-Length"]))
            publish_id = self.path.rsplit("/", 1)[1]
            if publish_id in state["ids"]:
                return self.reply(409, b'{"error": "published already"}')
            if hashlib.sha256(body).hexdigest() != self.headers["X-Content-Sha256"]:
                return self.reply(400, b'{"error": "sha256"}')
            with tarfile.open(fileobj=io.BytesIO(body)) as archive:
                state["tree"] = {member.name: archive.extractfile(member).read() for member in archive.getmembers() if member.isfile()}
            state["ids"].append(publish_id)
            self.reply(201, json.dumps({"id": publish_id, "commit": self.headers["X-Commit"], "files": len(state["tree"]), "shared": 0}).encode())

        def log_message(self, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Receiver)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base = f"http://127.0.0.1:{server.server_address[1]}"
    environment = {"PANEL_FIRMWARE_ORIGIN": "https://lumilang.example/firmware/cvsfl/", "FIRMWARE_SITE_UPLOAD": base, "FIRMWARE_SITE_TOKEN": "t"}
    check(site_root(environment) == "https://lumilang.example/firmware/", "the site is the firmware origin's parent")
    check(read_root(environment) == "https://lumilang.example/firmware/", "CI reads the public site without FIRMWARE_SITE_READ")
    check(read_root({**environment, "FIRMWARE_SITE_READ": "http://10.0.0.1/"}) == "http://10.0.0.1/firmware/",
          "and the same path in-cluster with it")
    try:
        site_root({"PANEL_FIRMWARE_ORIGIN": ""})
        check(False, "an unset origin is refused")
    except Refused:
        check(True, "an unset origin is refused")
    local, root = environment, base + "/firmware/"
    with tempfile.TemporaryDirectory() as folder:
        check(published(local, root) == "", "nothing published: no commit")
        check(pull(Path(folder) / "empty", local) == 0 and not any((Path(folder) / "empty").iterdir()), "nothing published: an empty tree")
        tree = Path(folder) / "site"
        (tree / "cvsfl/firmware").mkdir(parents=True)
        (tree / "cvsfl/firmware/firmware.json").write_text("{}")
        push(tree, "run-1", "a" * 40, local)
        check(published(local, root) == "a" * 40, "the served record names the commit")
        pulled = Path(folder) / "pulled"
        pull(pulled, local)
        check((pulled / "cvsfl/firmware/firmware.json").read_text() == "{}", "the served tree comes back")
        try:
            push(tree, "run-1", "a" * 40, local)
            check(False, "an id twice is refused")
        except Refused:
            check(True, "an id twice is refused")
        try:
            pull(pulled, dict(local, FIRMWARE_SITE_TOKEN=""))
            check(False, "no token, no call")
        except Refused:
            check(True, "no token, no call")
    server.shutdown()
    return 1 if failures else 0


def main(argv):
    if argv[1:2] == ["selftest"]:
        return selftest()
    if argv[1:2] == ["published"]:
        print(published())
        return 0
    if argv[1:2] == ["fingerprint"] and len(argv) == 3:
        print(fingerprint(argv[2]))
        return 0
    if argv[1:2] == ["pull"] and len(argv) == 3:
        return pull(argv[2])
    if argv[1:2] == ["push"] and len(argv) == 5:
        return push(argv[2], argv[3], argv[4])
    print(__doc__)
    return 2


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv))
    except Refused as refused:
        print(f"::error::{refused}")
        sys.exit(1)
