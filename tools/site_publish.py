#!/usr/bin/env python3
"""site_publish - the firmware site's publishes, through the in-cluster receiver that lumilang.ai/firmware/ serves. @req CI-9

    python3 tools/site_publish.py published               the commit the served site was published from, "" before the first
    python3 tools/site_publish.py pull DIR                the served tree into DIR (empty before the first), to carry files forward
    python3 tools/site_publish.py push DIR ID COMMIT      DIR, whole, as publish ID of COMMIT; served at once
    python3 tools/site_publish.py newer DIR SERVED LAST COMMIT   "true" when DIR, built from COMMIT, may replace SERVED, published from LAST;
                                                          "false" for an older run; refused when nothing tells which is newer
    python3 tools/site_publish.py fingerprint DIR         one sha256 of DIR's paths and bytes, its record left out: a step pushes only a change
    python3 tools/site_publish.py selftest

`published` reads published.json from the site (PANEL_FIRMWARE_ORIGIN less its unlisted directory) with no token; `pull` and
`push` talk to the receiver at FIRMWARE_SITE_UPLOAD with the Bearer token FIRMWARE_SITE_TOKEN (lumilang/private-infra,
README "Firmware site"). A publish id is never reused; the receiver refuses one twice.

`newer` asks git, and where LAST is no commit of this repository (the site was published from another one) the build numbers in the
update images, which outlive a move (OTA-2). DIR must then outnumber SERVED, and FIRMWARE_SITE_TAKE_OVER must name LAST.
"""
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

RECORD = "published.json"
COMMIT = re.compile(r"^[0-9a-f]{40}$")
APP_MAGIC, APP_NUMBER = slice(0x20, 0x24), slice(0x24, 0x28)   # esp_app_desc_t: magic_word, secure_version (plugc.py NUMBER_FIELD)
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


def newest_build(directory):
    """The highest build number (esp_app_desc_t.secure_version) of the update images DIRECTORY's firmware.json names; Refused when it cannot be read."""
    manifests = sorted(Path(directory).glob("*/firmware/firmware.json"))
    if len(manifests) != 1:
        raise Refused(f"refused: {directory} holds {len(manifests)} update manifests, not one: no build number tells which site is newer")
    try:
        manifest = json.JSONDecoder().raw_decode(manifests[0].read_text())[0]   # a signature line follows the JSON
        numbers = []
        for entry in [manifest, *manifest.get("chips", {}).values()]:
            with open(manifests[0].parent / entry["url"], "rb") as image:
                head = image.read(APP_NUMBER.stop)
            if head[APP_MAGIC] != b"\x32\x54\xcd\xab" or len(head) < APP_NUMBER.stop:
                raise ValueError(f"{entry['url']} is no app image")
            numbers.append(int.from_bytes(head[APP_NUMBER], "little"))
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as error:
        raise Refused(f"refused: no build number can be read from {manifests[0]} ({error!r}): nothing tells which site is newer") from None
    if not max(numbers):
        raise Refused(f"refused: the images of {manifests[0]} carry no build number: nothing tells which site is newer")
    return max(numbers)


def newer(directory, served, last, commit, environment=os.environ, repository=None):
    """Whether DIRECTORY, built from `commit`, may replace SERVED, the pulled tree published from `last`."""
    if not last:
        if any(Path(served).rglob("*")):
            raise Refused(f"refused: a site is served but no {RECORD} says from which commit: nothing tells which is newer")
        return True

    def git(*words):
        return subprocess.run(["git", *words], cwd=repository, capture_output=True, text=True).returncode
    if git("cat-file", "-e", f"{last}^{{commit}}") == 0:
        ancestry = git("merge-base", "--is-ancestor", last, commit)
        if ancestry not in (0, 1):
            raise Refused(f"refused: git cannot say whether {commit} contains {last}, the served commit")
        if ancestry:
            print(f"::notice::the page was published from {last}, which {commit} does not contain; this older run publishes nothing", file=sys.stderr)
        return ancestry == 0
    ours, theirs = newest_build(directory), newest_build(served)
    if ours <= theirs:
        raise Refused(f"refused: the served site is of {last}, no commit of this repository, and its build {theirs} is not below this one's {ours}: "
                      "every panel that ran it would refuse this build (it counts minutes since 1970: which build published a number of the future?)")
    if environment.get("FIRMWARE_SITE_TAKE_OVER", "").strip() != last:
        raise Refused(f"refused: the served site is of {last}, no commit of this repository. To replace it once with this build ({ours}, above its {theirs}), "
                      f"set the Actions variable FIRMWARE_SITE_TAKE_OVER to {last}")
    print(f"::notice::this publish (build {ours}) takes over the site of {last} (build {theirs})", file=sys.stderr)
    return True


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


def newer_selftest(folder, check):
    """newer() on a real repository: older and newer commits of it, and a served site whose commit it does not know."""
    identity = ["-c", "user.name=test", "-c", "user.email=test@example.invalid", "-c", "commit.gpgsign=false", "-c", "core.hooksPath=/dev/null"]

    def git(*words):
        return subprocess.run(["git", *identity, *words], cwd=folder / "repository", check=True, capture_output=True, text=True).stdout.strip()

    def tree(name, number, chips=None):
        images = folder / name / "cvsfl" / "firmware"
        images.mkdir(parents=True)
        entries = {"esp32s3": number, **(chips or {})}
        for chip, build in entries.items():
            (images / f"{chip}.bin").write_bytes(b"\xe9".ljust(0x20, b"\0") + b"\x32\x54\xcd\xab" + build.to_bytes(4, "little") + bytes(64))
        manifest = {"url": "esp32s3.bin", "chips": {chip: {"url": f"{chip}.bin"} for chip in chips or {}}}
        (images / "firmware.json").write_text(json.dumps(manifest) + "\nsig 00\n")
        return folder / name

    def verdict(*arguments, take_over=""):
        try:
            return newer(*arguments, {"FIRMWARE_SITE_TAKE_OVER": take_over}, folder / "repository")
        except Refused:
            return "refused"
    (folder / "repository").mkdir()
    git("init", "-q")
    commits = []
    for word in ("one", "two"):
        git("commit", "-q", "--allow-empty", "-m", word)
        commits.append(git("rev-parse", "HEAD"))
    first, second, foreign = *commits, "b" * 40
    low, high, mixed, empty = tree("low", 12912), tree("high", 13001), tree("mixed", 12912, {"esp32p4": 13002}), folder / "empty"
    empty.mkdir()
    bare = tree("bare", 0)
    check(verdict(high, low, first, second) is True, "newer: a descendant of the served commit publishes")
    check(verdict(high, low, second, first) is False, "newer: a run the served commit overtook publishes nothing")
    check(verdict(high, empty, "", second) is True, "newer: nothing served, the first publish goes on")
    check(verdict(high, low, "", second) == "refused", "newer: a served site that names no commit is not overwritten")
    check(verdict(high, low, foreign, second) == "refused", "newer: a site of another repository is not overwritten unasked")
    check(verdict(high, low, foreign, second, take_over=foreign) is True, "newer: it is once its commit is named, the build number being higher")
    check(verdict(high, low, "c" * 40, second, take_over=foreign) == "refused", "newer: the name of one served commit speaks for no other")
    for served, what in ((high, "an equal"), (mixed, "a higher chip's"), (bare, "no"), (empty, "no readable")):
        check(verdict(high, served, foreign, second, take_over=foreign) == "refused", f"newer: {what} build number refuses even when named")
    check(verdict(bare, low, foreign, second, take_over=foreign) == "refused", "newer: a build with no number replaces nothing")
    called = subprocess.run([sys.executable, str(Path(__file__).resolve()), "newer", str(high), str(low), "", second], cwd=folder / "repository", capture_output=True, text=True)
    check(called.returncode == 1 and not called.stdout and "::error::refused" in called.stderr, "newer: a refusal reaches the log, not the variable the job reads the answer into")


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
    with tempfile.TemporaryDirectory() as folder:
        newer_selftest(Path(folder), check)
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
    if argv[1:2] == ["newer"] and len(argv) == 6:
        print("true" if newer(*argv[2:6]) else "false")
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
        print(f"::error::{refused}", file=sys.stderr)   # stdout is what a caller reads into a variable
        sys.exit(1)
