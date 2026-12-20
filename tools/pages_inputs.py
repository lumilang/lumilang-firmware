#!/usr/bin/env python3
"""pages_inputs - what a push to main did not build, from the run that last published the page. @req CI-9

    python3 tools/pages_inputs.py fetch SHA DIR PREFIX...   put every artifact named PREFIX* that DIR lacks into DIR, from
                                                   the pages-inputs of the run on main at SHA; no PREFIX, no request
    python3 tools/pages_inputs.py unfetched        exit 0 when the last pages job on main that tried could not fetch
    python3 tools/pages_inputs.py selftest

A push is classified against the sha the page last published from (ci_changes.py `published=`), so a job it
skipped reads nothing that changed since that publish, and that publish's artifacts are this push's. The virtual
panel goes with the panel image it names.

Only the wanted files of the artifact are read, by range request, 16 at a time: one connection from the runners to
the artifact store can fall to 80 KB/s (2026-11-30), and each further connection adds as much again. A piece that
stalls or breaks resumes where it stopped. DIR is touched only once every file arrived and matches its CRC; anything
else fails the job, so nothing publishes. The `changes` job then asks `unfetched` and builds everything, so the next
push needs nothing from that run.
Reads GH_TOKEN and GITHUB_REPOSITORY.
"""
import collections
import http.client
import http.server
import io
import os
import random
import shutil
import sys
import tempfile
import threading
import time
import urllib.request
import zipfile
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from github_api import CannotAsk, CredentialStaysHome, api, slug

NAME = "pages-inputs"
# Published together or not at all: the virtual panel's bundle names the panel image's version.
FOLLOWS = {"virtual-panel": "panel-esp32s3"}
# build.yml's step name: `unfetched` finds a failed fetch by it, and `selftest` holds the two together.
FETCH_STEP = "What this run did not build, from the published run"
API_ORIGIN = "https://api.github.com"
PIECE_FLOOR_BYTES = 1 << 16
Limits = collections.namedtuple("Limits", "connections piece_bytes stall_seconds attempts pause_seconds deadline_seconds")
# The deadline is under the step's timeout-minutes, so a fetch that runs out says what had arrived.
LIMITS = Limits(connections=16, piece_bytes=1 << 20, stall_seconds=30, attempts=5, pause_seconds=1, deadline_seconds=480)


class FetchFailed(Exception):
    """The skipped artifacts did not all arrive whole."""


def kept_inputs(sha, get=api):
    """(run id, artifact) of the newest build.yml run at `sha` that still keeps pages-inputs, or None."""
    if not sha:
        return None
    runs = get(f"/repos/{slug()}/actions/workflows/build.yml/runs?head_sha={sha}&branch=main&per_page=20")["workflow_runs"]
    for run in sorted(runs, key=lambda listed: listed["created_at"], reverse=True):
        kept = get(f"/repos/{slug()}/actions/runs/{run['id']}/artifacts?name={NAME}")["artifacts"]
        kept = [artifact for artifact in kept if not artifact.get("expired")]
        if kept:
            return run["id"], max(kept, key=lambda artifact: artifact["id"])
    return None


def unfetched(get=api):
    """True when the newest pages job on main that got as far as the fetch failed in it."""
    runs = get(f"/repos/{slug()}/actions/workflows/build.yml/runs?branch=main&status=completed&per_page=10")["workflow_runs"]
    for run in sorted(runs, key=lambda listed: listed["created_at"], reverse=True):
        for job in get(f"/repos/{slug()}/actions/runs/{run['id']}/jobs?filter=latest&per_page=100")["jobs"]:
            for step in job.get("steps") or []:
                if step["name"] == FETCH_STEP and step["conclusion"] in ("success", "failure"):
                    return step["conclusion"] == "failure"
    return False


def artifact_ranges(artifact_id, token, origin=API_ORIGIN, limits=LIMITS):
    """open_range(start, end) of one artifact's zip: the API sends each request on to a freshly signed address."""
    opener = urllib.request.build_opener(CredentialStaysHome)
    address = f"{origin}/repos/{slug()}/actions/artifacts/{artifact_id}/zip"

    def open_range(start, end):
        headers = {"Authorization": f"token {token}", "Range": f"bytes={start}-{end - 1}", "User-Agent": "pages_inputs"}
        response = opener.open(urllib.request.Request(address, headers=headers), timeout=limits.stall_seconds)
        answered = response.headers.get("Content-Range")
        if response.status != 206 or not str(answered).startswith(f"bytes {start}-"):
            response.close()
            raise OSError(f"asked from byte {start}, answered {response.status} {answered}")
        return response
    return open_range


def missing_ranges(held, start, end):
    """The parts of [start, end) outside `held`, a sorted list of disjoint ranges."""
    gaps = []
    for held_start, held_end in held:
        if held_end <= start or held_start >= end:
            continue
        if held_start > start:
            gaps.append((start, held_start))
        start = held_end
    return gaps + [(start, end)] if start < end else gaps


def merged_ranges(ranges):
    merged = []
    for start, end in sorted(ranges):
        if merged and start <= merged[-1][1]:
            merged[-1] = (merged[-1][0], max(end, merged[-1][1]))
        else:
            merged.append((start, end))
    return merged


class RemoteFile(io.RawIOBase):
    """A file of `size` bytes kept sparse at `path`; a range is fetched the first time it is wanted."""

    def __init__(self, path, size, open_range, limits=LIMITS):
        super().__init__()
        self.handle = open(path, "w+b")
        self.handle.truncate(size)
        self.size, self.open_range, self.limits = size, open_range, limits
        self.deadline = time.monotonic() + limits.deadline_seconds
        self.position, self.held, self.arrived, self.requests = 0, [], 0, 0
        self.lock = threading.Lock()

    def seekable(self):
        return True

    def readable(self):
        return True

    def seek(self, offset, whence=os.SEEK_SET):
        self.position = offset + {os.SEEK_SET: 0, os.SEEK_CUR: self.position, os.SEEK_END: self.size}[whence]
        return self.position

    def tell(self):
        return self.position

    def read(self, count=-1):
        end = self.size if count is None or count < 0 else min(self.size, self.position + count)
        self.hold([(self.position, end)])
        data = os.pread(self.handle.fileno(), max(0, end - self.position), self.position)
        self.position += len(data)
        return data

    def close(self):
        self.handle.close()
        super().close()

    def hold(self, wanted):
        """Fetches whatever of the `wanted` ranges is not here yet, `connections` pieces at a time."""
        gaps = [gap for start, end in merged_ranges(wanted) for gap in missing_ranges(self.held, start, end)]
        # A small fetch is cut finer, so that it too has every connection working.
        share = -(-sum(end - start for start, end in gaps) // self.limits.connections)
        step = max(PIECE_FLOOR_BYTES, min(self.limits.piece_bytes, share))
        pieces = [(start, min(start + step, end)) for gap_start, end in gaps for start in range(gap_start, end, step)]
        if pieces:
            with ThreadPoolExecutor(self.limits.connections) as pool:
                list(pool.map(lambda piece: self.fetch_piece(*piece), pieces))
            self.held = merged_ranges(self.held + gaps)

    def fetch_piece(self, position, end):
        barren, reason = 0, "the bytes were still arriving"
        while position < end:
            if time.monotonic() >= self.deadline:
                raise FetchFailed(f"out of time ({self.limits.deadline_seconds} s) before byte {position}: {reason}")
            before = position
            with self.lock:
                self.requests += 1
            try:
                with self.open_range(position, end) as response:
                    while position < end and time.monotonic() < self.deadline:
                        block = response.read1(min(1 << 16, end - position))
                        if not block:
                            reason = "the connection closed early"
                            break
                        os.pwrite(self.handle.fileno(), block, position)
                        position += len(block)
                        with self.lock:
                            self.arrived += len(block)
            except (OSError, http.client.HTTPException) as error:
                reason = f"{type(error).__name__}: {error}"
            barren = 0 if position > before else barren + 1
            if barren >= self.limits.attempts:
                raise FetchFailed(f"{barren} requests from byte {position} brought nothing: {reason}")
            time.sleep(max(0, min(barren * self.limits.pause_seconds, self.deadline - time.monotonic())))


def top_folder(member):
    return member.filename.split("/")[0]


def wanted_artifacts(names, have, prefixes):
    """The artifacts to take of `names`: every PREFIX* that `have` lacks, and what follows one of them. A PREFIX
    that neither side then holds fails; an artifact of a job that ran is never taken."""
    take = {name for name in names if name.startswith(tuple(prefixes))} - have
    take |= {name for name, leader in FOLLOWS.items() if leader in take and name in names}
    absent = [prefix + "*" for prefix in prefixes if not any(name.startswith(prefix) for name in have | take)]
    if absent:
        raise FetchFailed(f"the kept inputs hold no {', '.join(absent)}")
    return take


def unpack(remote, archive, members, folder):
    """Fetches the ranges `members` lie in, then writes them under `folder`."""
    offsets = sorted(member.header_offset for member in archive.infolist()) + [archive.start_dir]
    following = dict(zip(offsets, offsets[1:]))
    remote.hold([(member.header_offset, following[member.header_offset]) for member in members])
    for member in members:
        archive.extract(member, folder)   # reading a member to its end checks its CRC


def take_artifacts(remote, destination, prefixes):
    """Moves the wanted artifacts of the zip `remote` into `destination`, once all of them arrived whole."""
    destination = Path(destination)
    destination.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(remote) as archive, tempfile.TemporaryDirectory(dir=destination.resolve().parent) as staging:
        names = {top_folder(member) for member in archive.infolist() if "/" in member.filename}
        take = wanted_artifacts(names, {path.name for path in destination.iterdir()}, prefixes)
        unpack(remote, archive, [member for member in archive.infolist() if top_folder(member) in take], staging)
        for name in sorted(take):
            shutil.rmtree(destination / name, ignore_errors=True)
            shutil.move(str(Path(staging, name)), str(destination / name))
    return sorted(take)


def fetch_artifacts(size, open_range, destination, prefixes, limits=LIMITS):
    """(names taken, bytes read, requests, seconds); FetchFailed leaves `destination` as it was."""
    started = time.monotonic()
    with tempfile.TemporaryDirectory() as scratch, RemoteFile(Path(scratch, "inputs.zip"), size, open_range, limits) as remote:
        try:
            remote.hold([(max(0, size - (1 << 16)), size)])   # zipfile's first reads in one request
            names = take_artifacts(remote, destination, prefixes)
        except (FetchFailed, zipfile.BadZipFile, zlib.error, EOFError) as error:
            raise FetchFailed(f"{error}; {remote.arrived:,} B had arrived in {time.monotonic() - started:.0f} s") from error
        return names, remote.arrived, remote.requests, time.monotonic() - started


def asked_again(path, get=api, attempts=3):
    for attempt in range(1, attempts):
        try:
            return get(path)
        except CannotAsk as error:
            print(f"pages_inputs: GitHub not read, asking again: {error}", file=sys.stderr)
            time.sleep(5 * attempt)
    return get(path)


def fetch(sha, destination, prefixes):
    if not prefixes:
        print("pages_inputs: every job ran: nothing is needed from the published run")
        return 0
    try:
        found = kept_inputs(sha, asked_again)
        if not found:
            raise FetchFailed(f"no run on main at {sha or '(no published sha)'} keeps {NAME}, "
                              f"and this run skipped what makes {' '.join(prefixes)}")
        run_id, artifact = found
        token = os.environ.get("GH_TOKEN")
        if not token:
            raise FetchFailed("GH_TOKEN is not set")
        size = artifact["size_in_bytes"]
        print(f"pages_inputs: {' '.join(prefixes)} from run {run_id}, artifact {artifact['id']} of {size:,} B", flush=True)
        names, arrived, requests, seconds = fetch_artifacts(size, artifact_ranges(artifact["id"], token), destination, prefixes)
    except (FetchFailed, CannotAsk) as error:
        print(f"::error::pages_inputs: {error}. Nothing is published; the next push to main builds every artifact itself.")
        return 1
    for name in names:
        print(f"reused {name} from the published run")
    print(f"pages_inputs: read {arrived:,} of {size:,} B in {requests} requests, {seconds:.1f} s, "
          f"{arrived / 1024 / max(seconds, 0.001):.0f} KB/s")
    return 0


class StreamOnly(io.RawIOBase):
    """What makes zipfile write data descriptors, as upload-artifact does."""

    def __init__(self):
        super().__init__()
        self.written = bytearray()

    def writable(self):
        return True

    def write(self, data):
        self.written += data
        return len(data)


class FaultyStore(http.server.BaseHTTPRequestHandler):
    """The API (sends a range request on to another host) and the artifact store, with the faults a test sets."""

    def log_message(self, *arguments):
        pass

    def do_GET(self):   # namecheck: ok http.server's handler name
        server = self.server
        if self.path.startswith("/repos/"):
            self.send_response(302)
            self.send_header("Location", f"http://localhost:{server.server_port}/blob")
            self.end_headers()
            return
        start, last = (int(edge) for edge in self.headers["Range"].removeprefix("bytes=").split("-"))
        with server.lock:
            server.asked.append((start, last + 1))
            server.leaked |= "Authorization" in self.headers
            fault = server.faults.pop(0) if server.faults else server.lasting
        if fault == "refuse":
            self.send_error(503)
            return
        body = server.body[start:last + 1]
        if fault == "whole":
            self.send_response(200)
            body = server.body
        else:
            self.send_response(206)
            self.send_header("Content-Range", f"bytes {start}-{start + len(body) - 1}/{len(server.body)}")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if fault in ("cut", "stall"):
            body = body[:len(body) // 2]
        for offset in range(0, len(body), 8192):
            self.wfile.write(body[offset:offset + 8192])
            if server.rate:
                time.sleep(8192 / server.rate)
        if fault == "stall":
            self.wfile.flush()
            time.sleep(30)   # past the test's deadline: only the client's stall timeout gets it back


class QuietServer(http.server.ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 64

    def handle_error(self, request, client_address):
        pass   # a client that gave up on a stalled answer


def sample_inputs():
    """(zip bytes, {member: bytes}): two small probes, the panel pair, and a large member no publish reads."""
    noise = random.Random(9)
    files = {"census-inputs-panel/big.o": noise.randbytes(2_000_000)}
    for name, count in (("probe-esp32/probe.bin", 90_000), ("probe-esp32s3/probe.bin", 90_000), ("panel-esp32s3/panel.bin", 150_000),
                        ("virtual-panel/virtual-panel.tgz", 20_000), ("websim/render.wasm", 40_000)):
        files[name] = noise.randbytes(count)
    stream = StreamOnly()
    with zipfile.ZipFile(stream, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in files.items():
            archive.writestr(name, data)
    return bytes(stream.written), files


class Bench:
    """The sample inputs behind the faulty store on this machine, and one fetch of them at a time."""

    def __init__(self):
        self.body, self.files = sample_inputs()
        self.probes = {name: data for name, data in self.files.items() if name.startswith("probe-")}
        self.server = QuietServer(("127.0.0.1", 0), FaultyStore)
        self.server.lock = threading.Lock()
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.origin = f"http://127.0.0.1:{self.server.server_port}"
        self.failed = []

    def check(self, label, ok):
        print(("ok   " if ok else "FAIL ") + label)
        self.failed.extend([] if ok else [label])

    def fetch(self, prefixes, faults=(), lasting=None, rate=0, content=None, present=(), **changed):
        """(error or None, {relative path: bytes} left in the destination, seconds)."""
        server = self.server
        server.body, server.rate = content or self.body, rate
        server.faults, server.lasting, server.asked, server.leaked = list(faults), lasting, [], False
        limits = Limits(connections=16, piece_bytes=1 << 17, stall_seconds=1, attempts=4, pause_seconds=0.05,
                        deadline_seconds=20)._replace(**changed)
        with tempfile.TemporaryDirectory() as scratch:
            destination = Path(scratch, "artifacts")
            for name in present:
                (destination / name).mkdir(parents=True)
                (destination / name / "own").write_bytes(b"this run's")
            started, failure = time.monotonic(), None
            try:
                fetch_artifacts(len(server.body), artifact_ranges(7, "secret", self.origin, limits), destination, prefixes, limits)
            except FetchFailed as error:
                failure = str(error)
            written = destination.rglob("*") if destination.exists() else []
            left = {path.relative_to(destination).as_posix(): path.read_bytes() for path in written if path.is_file()}
            return failure, left, time.monotonic() - started


def check_whole_fetches(bench):
    unwanted_end = zipfile.ZipFile(io.BytesIO(bench.body)).getinfo("probe-esp32/probe.bin").header_offset
    failure, left, _ = bench.fetch(["probe-"])
    bench.check("the skipped artifacts arrive byte for byte", failure is None and left == bench.probes)
    bench.check("what nothing wants is not read", all(start >= unwanted_end for start, _ in bench.server.asked))
    bench.check("the token stays with the API", bench.server.asked and not bench.server.leaked)
    failure, left, _ = bench.fetch(["panel-", "probe-"], present=("virtual-panel", "probe-esp32"))
    bench.check("what this run built stays its own", failure is None and left["probe-esp32/own"] == b"this run's")
    bench.check("the virtual panel follows the panel image it names", "virtual-panel/own" not in left
                and left.get("virtual-panel/virtual-panel.tgz") == bench.files["virtual-panel/virtual-panel.tgz"])


def check_slow_store(bench):
    # 2 MB at 250 KB/s is 8 s through one connection.
    failure, left, _ = bench.fetch(["census-inputs-"], rate=250_000, connections=1, deadline_seconds=3)
    bench.check("one slow connection runs out of time, and leaves nothing",
                failure is not None and "out of time" in failure and not left)
    failure, left, seconds = bench.fetch(["census-inputs-"], rate=250_000, deadline_seconds=6)
    bench.check(f"16 connections at the same speed each finish in time ({seconds:.1f} s)", failure is None and len(left) == 1)


def check_broken_store(bench):
    for fault, label in (("stall", "a stalled piece"), ("cut", "a cut connection"), ("refuse", "a refused request")):
        failure, left, _ = bench.fetch(["probe-"], faults=[None, fault, fault], deadline_seconds=10)
        bench.check(f"{label} is asked again and resumed",
                    failure is None and left == bench.probes and not bench.server.faults)
    for fault, label, reason in (("refuse", "a store that keeps refusing", "503"),
                                 ("whole", "a store that ignores the range", "answered 200")):
        failure, left, _ = bench.fetch(["probe-"], lasting=fault)
        bench.check(f"{label} fails and leaves nothing", failure is not None and reason in failure and not left)
    spoiled = bytearray(bench.body)
    spoiled[bench.body.index(b"probe-esp32s3/probe.bin") + 1000] ^= 1
    failure, left, _ = bench.fetch(["probe-"], content=bytes(spoiled))
    bench.check("a wrong byte fails the CRC, and the whole artifact beside it is not left either",
                failure is not None and not left)
    failure, left, _ = bench.fetch(["probe-", "lumilangdocs"])
    bench.check("a skipped artifact the kept inputs lack fails", failure is not None and "lumilangdocs" in failure and not left)


def run_listing(listed):
    """A `get` over runs 0, 1, ..., newest first; `listed(run id)` answers any other question about one."""
    def get(path):
        if "/runs?" in path:
            return {"workflow_runs": [{"id": index, "created_at": f"2026-10-14T{20 - index:02}:00:00Z"} for index in range(3)]}
        return listed(int(path.split("/runs/")[1].split("/")[0]))
    return get


def check_which_run(bench):
    kept = [[{"id": 10, "expired": True}], [{"id": 11, "expired": False}], [{"id": 12, "expired": False}]]
    get = run_listing(lambda run: {"artifacts": kept[run]})
    bench.check("the newest run that still keeps the inputs is found", kept_inputs("a" * 40, get) == (1, kept[1][0]))
    bench.check("no published sha finds nothing", kept_inputs("", get) is None)

    def fetch_step(*conclusions):
        return run_listing(lambda run: {"jobs": [{"steps": [{"name": FETCH_STEP, "conclusion": conclusions[run]}]}]})

    bench.check("a failed fetch is seen past a newer job that never reached it",
                unfetched(fetch_step("skipped", "failure", "success")))
    bench.check("a later fetch that worked clears it", not unfetched(fetch_step("success", "failure", "failure")))
    workflow = (Path(__file__).resolve().parent.parent / ".github/workflows/build.yml").read_text()
    bench.check("build.yml fetches in the step `unfetched` looks for, and the changes job asks it",
                f"- name: {FETCH_STEP}\n" in workflow and "tools/pages_inputs.py unfetched" in workflow)


def selftest():
    os.environ.setdefault("GITHUB_REPOSITORY", "owner/repository")
    bench = Bench()
    for checks in (check_whole_fetches, check_slow_store, check_broken_store, check_which_run):
        checks(bench)
    bench.server.shutdown()
    bench.server.server_close()
    bench.check("with nothing skipped nothing is asked", fetch("a" * 40, "unused", []) == 0 and not Path("unused").exists())
    print("pages_inputs selftest: " + ("ok" if not bench.failed else f"{len(bench.failed)} failed"))
    return 1 if bench.failed else 0


def main(argv):
    if argv[:1] == ["selftest"]:
        return selftest()
    if argv[:1] == ["fetch"] and len(argv) >= 3:
        return fetch(argv[1], argv[2], argv[3:])
    if argv == ["unfetched"]:
        try:
            if unfetched():
                print("pages_inputs: the last pages job that tried could not fetch the published run's inputs")
                return 0
        except CannotAsk as error:
            print(f"pages_inputs: GitHub not read, the push is classified as usual: {error}", file=sys.stderr)
        return 1
    print(__doc__)
    return 0 if argv[:1] in (["--help"], ["-h"]) else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
