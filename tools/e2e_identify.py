#!/usr/bin/env python3
"""The board-identification chain end to end (probe/FINGERPRINT.md §0, §5, §7): the probe's fingerprint, the
identify service, the flashing page, the glass confirmation, moderation, promotion, the library rebuild and the
match that follows it. One PASS/FAIL/PENDING line per link; exit 1 on any FAIL.

    python3 tools/e2e_identify.py [--api DIR] [--recorded] [--keep]
    python3 tools/e2e_identify.py --dev URL [--qemu esp32s3,esp32c3] [--no-build] [--page URL]
    python3 tools/e2e_identify.py --host all|PROFILE,... [--replay [CONSOLE]] [--dev URL [--page URL]] [--api DIR]
    python3 tools/e2e_identify.py --replay [CONSOLE] [--dev URL [--page URL]]
    python3 tools/e2e_identify.py --host ... [--replay] --against pin,main
    python3 tools/e2e_identify.py --host PROFILE --owner truth:BOARD [--wrong-first N] [--no-answer] [--answer-delay MS] [--lie lit|dark|flip]
    python3 tools/e2e_identify.py --owner scenarios

--api names a lumilang-fleet-api checkout; without it the lumilang-fleet-api submodule at its pin is the service.
--recorded parses probe/test/fp_runs/qemu-esp32s3.log instead of booting the probe in QEMU (also used when this
machine has no QEMU). --dev runs only the setup loop (WEB-34) against the fleet API at URL, the page's serial port a
QEMU probe of each chip (probe/test/qemu_fp.py --build-only, unless --no-build reuses /tmp/probe-qemu-<chip>/flash.bin):
the API's steps run on it, a lamp question is answered dark, the first install is reverted on the glass, the next kept. Needs a lab: cc, node, PIL, PyYAML, the host plugin harness, network for the clone.
--page drives a published bring-up page's bytes (GitHub Pages' install/index.html) instead of one built here.
--host runs the setup loop with the probe's host build as the serial port (probe/test/host `backtest serve`, one golden
profile each, HW-34), against --dev URL or, without it, the lumilang-fleet-api submodule (or --api DIR) in process: every answer
is a probe step, an owner question, a not-found or a candidate, the page shows its card, the first answer is a probe step,
a not-found with its reason or a question put before the first drive step (SRV-65), the service places the client outside the US (the decay) except for fp_gt911_s3 (the race), and in process the stored record carries the probe's pins, decay, adc and I2C pairs less those a scan read silent.
--replay makes a recorded real-board console the serial port (default DEV session 35984978's ESP32 classic, the lumilang-tools
golden `dev-35984978-esp32-classic`): hello answered, identify accepted, the scan step run, then a candidate declined and
posted as an attempt, or a not-found.

--owner truth:BOARD makes a simulated owner the page's person (tools/simulated_owner.js): the lamp, bars, fill and corner questions are answered from
boards/BOARD.yml against the map the probe is shown, where --host otherwise declines every candidate. --wrong-first N refuses the first N
candidates, --no-answer never answers, --answer-delay waits MS first, --lie says lit, dark or the opposite. `--owner scenarios` runs the
truthful flows (wrong candidate refused, e-paper without a lamp step, no drive before consent, a lamp question unanswered twice, an ask card
answered, skipped, and a photo ask skipped), ~40 s on a lab.
Facts the board file does not state end a scenario as PENDING: the owner never guesses.

--against names the copies a host or replay run drives: `pin` (the submodules), `main` (depth-1 fetches of lumilang-fleet-api's and
lumilang-tools' main into $E2E_MAIN_CACHE, default ~/.cache/df-e2e-main; board-fingerprint is what the service side loads, the page
keeps the pinned package). A fetch that fails leaves that repository at its pin and says so; a run that fails against main names
the repository and its sha.

E2E_FULL_REPLY=1 serves the replies whole (the figures before SRV-113). REPLY_LOG=FILE lists, per service reply, the fields it returned and those the page read (`node tools/replytrack.js --table FILE`).

The page runs in tools/pageharness.js, pointed at the local service (DF_SETUP_API); tools/e2e_identify.js is its
Node side. The board is nm-epd-420, removed from a temp copy of the package's library, so "now matches" means the
promoted sample did it. A new board id would not do: the service's QR plausibility needs the board's chip from its
catalogue (`board-unknown`), so its scans never count.

@req WEB-25 @req WEB-26 @req SRV-28 @req SRV-29 @req SRV-30 @req SRV-32 @req SRV-33 @req WEB-30 @req WEB-32 @req WEB-34 @req WEB-43 @req SRV-65
"""
import argparse
import glob
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PKG = ROOT / "lumilang-tools" / "packages" / "board-fingerprint"
LOG = ROOT / "probe" / "test" / "fp_runs" / "qemu-esp32s3.log"
BOARD, SAMPLE, RES = "nm-epd-420", "2026-09-18a-inv", "400x300"   # promoted; not in the temp library
PICKED = "esp32-4848s040c"   # a touch board of the catalogue, chosen from the list
OTHER, OTHER_SAMPLE = "esp32-4848s040c", "2026-09-18a-inv"  # one session: never listed
SERIAL = "SN-E2E-0042-SERIAL"
HOST = ROOT / "probe" / "test" / "host"
HOST_COUNTRY = {"fp_gt911_s3": "US"}   # placed in the US the page runs the race, not the decay (WEB-40); every other profile in DE
HOST_PROFILES = {"fp_esp32_classic": "build/esp32/backtest", "fp_t_display_s3": "build/backtest", "fp_gt911_s3": "build/backtest",
                 "fp_expander_s3": "build/backtest"}
REPLAY = PKG / "fixtures" / "golden" / "dev-35984978-esp32-classic.console"
PROBE_STEPS = ("scan", "rail", "lamp", "draw")
CARDS = {"none": "notfound", "not_found": "notfound", "untested": "untested", "confirm": "install", "ask": "ask"}
DAY_MS = 86_400_000
REPOSITORY_OWNER = "lumilang"
REPOSITORIES = {"lumilang-fleet-api": "private-server"}   # a checkout path whose repository has another name
MAIN_CACHE = Path(os.environ.get("E2E_MAIN_CACHE") or Path.home() / ".cache" / "df-e2e-main")
sys.path.insert(0, str(ROOT / "tools"))
import fingerprint_data  # noqa: E402
sys.path.insert(0, str(PKG / "python"))
import board_fingerprint as bfp  # noqa: E402

def owner_truth(board_id):
    """The board on the desk for tools/simulated_owner.js: its setup line and which facts its file states (the owner never guesses the rest)."""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardsite
    found = sorted((ROOT / "boards").rglob(f"{board_id}.yml"))
    if not found:
        return reference_truth(board_id)
    board = boardsite.read_board(found[0])
    line = boardsite.board_setup(board, unverified_ok=True)
    need(line, f"{board_id} has no setup line: nothing for the owner to compare a map with")
    panel = board["panel"]
    stated = {"backlight": isinstance(panel.get("backlight"), int) or panel.get("backlight") == "none", "rgb_order": "rgb_order" in panel}
    return {"id": board_id, "line": line, "inches": board.get("diagonal_inch"), "stated": stated}


def reference_truth(board_id):
    """A board only the reference layer knows (boards/reference/boards): its SPI line from the pins it states; the colour order is never stated there."""
    import boardsite
    found = sorted((ROOT / "boards" / "reference" / "boards").glob(f"{board_id}.yaml"))
    need(found, f"no board file {board_id}.yml or reference/boards/{board_id}.yaml")
    board = boardsite.read_board(found[0])
    panel, pins = board["panel"], board["pins"]
    need(panel.get("bus") == "spi" and all(key in pins for key in ("sck", "mosi", "miso", "cs", "dc", "rst", "backlight")), f"{board_id}: only a fully pinned SPI board is built from the reference layer")
    signals = ",".join(str(pins[key]) for key in ("sck", "mosi", "miso", "cs", "dc", "rst", "backlight"))
    line = f"id={board_id} ctrl={panel['controller']} bus=spi w={panel['width']} h={panel['height']} dw=0 sig={signals} bl_low={0 if board.get('backlight_active') == 'high' else 1} shape=rect"
    return {"id": board_id, "line": line, "inches": panel.get("diagonal_inch"), "stated": {"backlight": True, "rgb_order": False}}


class Pending(Exception):
    """A link that cannot be driven yet, with what it needs: never a pass."""


def need(cond, msg):
    if not cond:
        raise AssertionError(msg)


def api_dependencies(api):
    """The service's generated vendor/ (lumilang-fleet-api's pins file, from this tree), then npm ci unless node_modules was installed from this checkout's lockfile: a runner keeps it across pins."""
    fetch = api / "scripts" / "fetch-upstream.sh"
    if fetch.is_file():
        run(["bash", str(fetch)], cwd=api, timeout=900, env=dict(os.environ, UPSTREAM_LUMILANG_FIRMWARE=str(ROOT), UPSTREAM_LUMILANG_TOOLS=str(ROOT / "lumilang-tools")))
    lock = hashlib.sha256((api / "package-lock.json").read_bytes()).hexdigest()
    stamp = api / "node_modules" / ".e2e-lockfile-sha256"
    if not stamp.is_file() or stamp.read_text().strip() != lock:
        run(["npm", "ci", "--no-audit", "--no-fund"], cwd=api, timeout=900)
        stamp.write_text(lock + "\n")


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    need(r.returncode == 0, f"{' '.join(map(str, cmd))[:120]} exited {r.returncode}: {(r.stderr or r.stdout)[-600:]}")
    return r.stdout


def http(method, url, body=None, headers=None):
    """-> (status, parsed JSON or raw bytes)."""
    data = json.dumps(body).encode() if body is not None else None
    h = {"content-type": "application/json"} if data is not None else {}
    req = urllib.request.Request(url, data=data, method=method, headers={**h, **(headers or {})})
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            status, raw, ctype = r.status, r.read(), r.headers.get("content-type", "")
    except urllib.error.HTTPError as e:
        status, raw, ctype = e.code, e.read(), e.headers.get("content-type", "")
    return status, json.loads(raw) if raw and "json" in ctype else raw


class Node:
    """tools/e2e_identify.js: the service and the page, one JSON command a line."""

    def __init__(self, pkg):
        self.p = subprocess.Popen(["node", str(ROOT / "tools" / "e2e_identify.js"), str(pkg)], cwd=ROOT,
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def __call__(self, do, **kw):
        self.p.stdin.write(json.dumps({"do": do, **kw}) + "\n")
        self.p.stdin.flush()
        for line in self.p.stdout:
            if line.startswith("@@E2E "):
                out = json.loads(line[6:])
                need(out["ok"], f"{do}: {out.get('error', '')[:900]}")
                return out["value"]
        raise AssertionError(f"{do}: the Node side exited ({self.p.wait()})")

    def close(self):
        if self.p.poll() is None:
            try:
                self("quit")
            except AssertionError:
                pass
            try:
                self.p.wait(timeout=20)
            except subprocess.TimeoutExpired:
                self.p.kill()


class Chain:
    def __init__(self, args, scratch, pkg=PKG, api=None, label=""):
        self.args, self.tmp, self.s, self.failed = args, Path(scratch), {}, False  # namecheck: ok tmp and s predate the rule; the file is renamed in its directory pass
        self.pkg, self.api, self.label = pkg, api, label
        self.node = Node(pkg)

    def step(self, name, fn):
        name = f"{self.label}{name}"
        try:
            print(f"PASS     {name} - {fn()}", flush=True)
        except Pending as e:
            print(f"PENDING  {name} - {e}", flush=True)
        except KeyError as e:
            self.failed = True
            print(f"FAIL     {name} - cannot run: needs {e} from an earlier link", flush=True)
        except Exception as e:  # noqa: BLE001 - every link reports, the run goes on
            self.failed = True
            print(f"FAIL     {name} - {type(e).__name__}: {str(e)[:900]}", flush=True)

    def sql(self, q, *args):
        return self.node("sql", q=q, args=list(args))

    def maint(self, method, path, body=None):
        return http(method, self.s["maintain"] + path, body, {"authorization": f"Bearer {self.s['token']}"})

    # -- 1. the fingerprint ------------------------------------------------------------------------------------
    def fingerprint(self):
        qemu = glob.glob("/opt/esp/tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa") + \
            glob.glob(os.path.expanduser("~/.espressif/tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa"))
        source = "the recorded log"
        if qemu and os.environ.get("IDF_PATH") and not self.args.recorded:
            kept = LOG.read_bytes()
            try:
                run([sys.executable, str(ROOT / "probe" / "test" / "qemu_fp.py")], timeout=1800)
                text = LOG.read_text()
            finally:
                LOG.write_bytes(kept)   # the capture is this run's; the committed one stays
            source = "the probe booted in QEMU"
        else:
            text = LOG.read_text()
        lines = [x for x in text.splitlines() if x.startswith('{"t":"fp"')]
        need(lines, f"no fp line from {source}")
        py = [bfp.parse_record(x) for x in lines]
        js = self.node("parse", lines=lines)
        need(all(p["ok"] for p in py), f"Python refuses: {[p['errors'] for p in py if not p['ok']]}")
        need(all(p["ok"] for p in js), f"JS refuses: {[p['errors'] for p in js if not p['ok']]}")
        self.s["qemu"] = json.loads(lines[-1])
        return f"{len(lines)} fp lines from {source}; the JS package and its Python twin accept every one"

    # -- 2. the service ----------------------------------------------------------------------------------------
    def checkout(self):
        api = Path(self.args.api) if self.args.api else ROOT / "lumilang-fleet-api"
        need((api / "package.json").is_file(), f"no lumilang-fleet-api at {api}: check out the submodule")
        api_dependencies(api)
        return api

    def server(self):
        api = self.checkout()
        self.s.update(self.node("start", api=str(api)))
        pub, mnt = self.s["public"], self.s["maintain"]
        need(http("GET", pub + "/healthz")[0] == 200 and http("GET", mnt + "/healthz")[0] == 200, "a listener is down")
        need(http("GET", mnt + "/v1/boards/promotable")[0] == 401, "the maintainers' listener answers without a token")
        b = bfp.build_setup_payload({"client": {"kind": "page", "version": "e2e"}, "record": self.s["qemu"]})
        need(b["ok"], f"buildSetupPayload refuses the QEMU record: {b['errors']}")
        st, r = http("POST", pub + "/v1/identify", {"record": b["payload"]["record"], "client": {"kind": "page", "version": "e2e"}})
        need(st == 201, f"the QEMU record: POST /v1/identify answered {st} {r}")
        st2, _ = http("DELETE", f"{pub}/v1/identify/{r['session']['id']}", headers={"authorization": f"Bearer {r['session']['key']}"})
        need(st2 == 204, f"DELETE /v1/identify answered {st2}")
        head = run(["git", "-C", str(api), "rev-parse", "--short", "HEAD"]).strip()
        return f"lumilang-fleet-api {head} on PGlite: public {pub}, maintainers {mnt}; the QEMU record identified ({r['decision']}) and deleted"

    # -- 3. the page's identify path ----------------------------------------------------------------------------
    def library_copy(self):
        """A temp copy of the package with BOARD's samples removed, rebuilt: the page's library."""
        pkg = self.tmp / "board-fingerprint"
        shutil.copytree(self.pkg, pkg, ignore=shutil.ignore_patterns("node_modules"))
        gone = list((pkg / "library" / "samples").glob(f"{BOARD}--*.json"))
        need(gone, f"the bench library has no {BOARD} sample to remove")
        for f in gone:
            f.unlink()
        run([sys.executable, str(pkg / "python" / "build_library.py")])
        shutil.copy(pkg / "library.json", self.tmp / "library-before.json")
        self.s["pkg"], self.s["before"] = pkg, str(self.tmp / "library-before.json")

    def sample(self, board, name):
        library = json.loads((self.pkg / "library.json").read_text())
        return next(entry["fp"] for entry in library["boards"][board]["samples"] if entry["sample"] == name)

    def identify(self):
        self.library_copy()
        r = self.node("identify", fp=self.sample(BOARD, SAMPLE), board=BOARD, library=self.s["before"])
        self.s["first"] = r
        need(r["session"], f"the page kept no session: {r['requests']}")
        sent = [request for request in r["requests"] if request != "GET /v1/health"]   # the page's reachability check carries nothing
        need(sent[0] == "POST /v1/identify", f"first request: {r['requests']}")
        n = len(self.sql("select id from setups.sessions where id = $1", r["session"]["id"]))
        need(n == 1, "the session is not recorded")
        return f"POST /v1/identify from the page harness (DF_SETUP_API={self.s['public']}); session recorded; " \
               f"candidates {r['offered'] or 'none'}, {'accepted' if r['accepted'] else 'none was the board, picked from the list'}"

    def candidates(self):
        """WEB-34: the page matches nothing; it asks the service for candidates, one a request, and says what it did with each."""
        r = self.s["first"]
        asked = [x for x in r["requests"] if x.endswith("/candidates")]
        need(asked and r["offered"], f"the page asked for no candidate: {r['requests']}")
        need(len(asked) >= len(r["offered"]), f"{len(r['offered'])} offered, {len(asked)} asked: {r['requests']}")
        need(not any(x.endswith("/answers") for x in r["requests"]), f"the page still asks questions: {r['requests']}")
        sid = r["session"]["id"]
        served = self.sql("select body->>'board' as board from setups.trace where session_id = $1 and kind = 'candidate' order by seq", sid)
        need([x["board"] for x in served][:len(r["offered"])] == r["offered"], f"the service served {served}, the page showed {r['offered']}")
        return f"{len(asked)} POST …/candidates, {len(served)} served one at a time ({', '.join(r['offered'])}), none stored but as the trace"

    def outcome(self):
        r = self.s["first"]
        need(any(x.endswith("/outcome") for x in r["requests"]), f"no outcome request: {r['requests']}")
        sid = r["session"]["id"]
        st = self.sql("select state from setups.sessions where id = $1", sid)
        c = self.sql("select proof, weight from setups.confirmations where session_id = $1", sid)
        need(st == [{"state": "confirmed"}] and c == [{"proof": "none", "weight": 0.25}], f"state {st}, confirmation {c}")
        need(r["proof"] == [""] and not r["scanAsked"], f"the glass kept it, yet the page sent a proof: {r['proof']}")
        return "soft confirmation (none, 0.25); the glass kept the setting, so the page sent the panel no proof (WEB-25)"

    # -- 3. contribution and moderation -----------------------------------------------------------------------
    def photo(self):
        """The rendered PNG with an eXIf chunk holding a camera make and a serial, as a phone would add."""
        entries = [(0x010F, b"E2ECam\0"), (0x010E, SERIAL.encode() + b"\0")]
        off, ifd, data = 8 + 2 + 12 * len(entries) + 4, struct.pack("<H", len(entries)), b""
        for tag, val in entries:
            ifd += struct.pack("<HHII", tag, 2, len(val), off + len(data))
            data += val
        tiff = b"II*\0" + struct.pack("<I", 8) + ifd + struct.pack("<I", 0) + data
        chunk = struct.pack(">I", len(tiff)) + b"eXIf" + tiff + struct.pack(">I", zlib.crc32(b"eXIf" + tiff))
        from PIL import Image
        drawn = self.tmp / "drawn.png"
        Image.new("L", (400, 300), 255).save(drawn)   # a photo of the glass stands in; only its metadata is checked
        png = drawn.read_bytes()
        out = self.tmp / "pattern.png"
        out.write_bytes(png[:33] + chunk + png[33:])   # after the signature and IHDR
        need(Image.open(out).getexif().get(0x010E) == SERIAL, "the test photo carries no EXIF to strip")
        return out

    def contribution(self):
        r = self.node("contribute", photo=str(self.photo()), maker="Netmind", model="NM-EPD-420", shop="https://shop.example/epd420")
        need(r["unticked"] == 0, "the page sent the contribution before the licence was ticked")
        need(r["requests"] == [f"POST /v1/identify/{self.s['first']['session']['id']}/contribution"], f"requests {r['requests']}")
        need([a["status"] for a in r["answers"]] == [201], f"the service answered the page's contribution {r['answers']}")
        st, q = self.maint("GET", "/v1/contributions")
        mine = [c for c in q["contributions"] if c["board"] == BOARD]
        need(st == 200 and len(mine) == 1 and mine[0]["status"] == "pending", f"queue {q}")
        st, stored = self.maint("GET", f"/v1/contributions/{mine[0]['id']}/photo")
        need(st == 200 and isinstance(stored, bytes) and len(stored) > 1000, f"stored photo: {st}")
        for bad in (b"Exif", b"eXIf", SERIAL.encode(), b"E2ECam"):
            need(bad not in stored, f"the stored photo still holds {bad!r}")
        self.s["cid"] = mine[0]["id"]
        return f"multipart from the page with the rendered PNG, sent only once ticked; pending; stored photo " \
               f"({len(stored)} bytes) has no EXIF"

    def approve(self):
        cid = self.s["cid"]
        st, _ = http("POST", f"{self.s['public']}/v1/contributions/{cid}/approve", {}, {"authorization": f"Bearer {self.s['token']}"})
        need(st == 404, f"the public listener answered {st} to an approval")
        st, r = self.maint("POST", f"/v1/contributions/{cid}/approve", {})
        need(st == 200 and r["status"] == "approved", f"approve: {st} {r}")
        return "approved on the maintainers' listener; the public one has no such route (404)"

    # -- 3. more sessions, promotion, the rebuilt library ------------------------------------------------------
    def session(self):
        r = self.node("identify", fp=self.sample(BOARD, SAMPLE), board=BOARD, library=self.s["before"])
        need(r["proof"] == [""], f"the glass kept it, yet the page sent a proof: {r['proof']}")

    def more_sessions(self):
        self.session()
        self.node("clock", advance=DAY_MS)
        self.session()
        self.session()
        days = self.sql("select count(distinct day)::int as n from setups.pending_confirmations where board = $1", BOARD)
        need(days == [{"n": 2}], f"days {days}")
        return "three more page sessions, each kept on the glass, on two test-clock days"

    def promotable(self):
        st, r = self.maint("GET", "/v1/boards/promotable")
        got = [(c["board"], c["score"], c["sessions"], c["days"], c["promotable"]) for c in r["clusters"]]
        need(st == 200 and got == [(BOARD, 4, 4, 2, True)], f"promotable: {got}")
        self.s["export"] = self.tmp / "promotable.json"
        self.s["export"].write_text(json.dumps(r["clusters"]))
        return f"GET /v1/boards/promotable lists {BOARD}: score 4, 4 sessions kept on the glass, 2 days"

    def single_session(self):
        r = self.node("identify", fp=self.sample(OTHER, OTHER_SAMPLE), board=OTHER, library=self.s["before"])
        need(r["accepted"], f"the page did not match {OTHER}: {r}")
        st, w = self.maint("GET", "/v1/boards/promotable")
        need(st == 200 and OTHER not in [c["board"] for c in w["clusters"]], f"{OTHER} is listed: {w}")
        st, w = self.maint("GET", "/v1/boards/promotable?include=waiting")
        other = [(c["sessions"], c["promotable"]) for c in w["clusters"] if c["board"] == OTHER]
        need(other == [(1, False)], f"the one-session {OTHER} cluster: {other}")
        return f"one {OTHER} session (Use {OTHER}, kept on the glass) waits for a maintainer, unlisted"

    def build_library(self):
        pkg = self.s["pkg"]
        out = run([sys.executable, str(pkg / "python" / "build_library.py"), "--promoted", str(self.s["export"])])
        added = sorted(p.name for p in (pkg / "library" / "samples").glob(f"{BOARD}--*.json"))
        need(added == [f"{BOARD}--confirmed-0001.json"], f"samples added: {added}")
        s = json.loads((pkg / "library" / "samples" / added[0]).read_text())
        need(s["prov"]["origin"] == "confirmed", f"prov {s['prov']}")
        self.s["after"] = str(pkg / "library.json")
        return f"{added[0]} ({s['prov']['evidence']}); {out.strip()}"

    def rematch(self):
        """The rebuilt library matches the sample the service promoted; the JS and the Python matcher agree."""
        fp = self.sample(BOARD, SAMPLE)
        before = self.node("match", fp=fp, library=self.s["before"])
        need((before["decision"], before["best"]) != ("match", BOARD), f"{BOARD} already matched before the rebuild: {before}")
        after = self.node("match", fp=fp, library=self.s["after"])
        lib = bfp.load_library(json.loads(Path(self.s["after"]).read_text()))["library"]
        py = bfp.match(bfp.parse_record(fp)["record"], lib, can=[])
        need(after == {"decision": "match", "best": BOARD}, f"JS matcher: {after}")
        need((py["decision"], py["best"]) == ("match", BOARD), f"Python matcher: {py['decision']} {py['best']}")
        return f"before: {before['decision']}; after: match {BOARD} (the JS and the Python matcher the service vendors)"

    def queue(self):
        """SRV-32: a session whose person declined every candidate and picked BOARD from the list is open as corrected; its
        decision ends in the board's id, name and the setup line from its board file, exactly what the page sends that board."""
        r = self.node("identify", fp=self.sample(OTHER, OTHER_SAMPLE), board=BOARD, decline=True, library=self.s["before"])
        need(not r["accepted"] and r["offered"], f"the page accepted a candidate it should have declined: {r['offered']}")
        session_id = r["session"]["id"]
        status, listing = self.maint("GET", "/v1/queue")
        item = next((entry for entry in listing.get("items", []) if entry["id"] == session_id), None) if status == 200 else None
        need(item and item["reasons"] and (item["outcome"] or {}).get("board") == BOARD, f"the open queue: {status} {item}")
        sys.path.insert(0, str(ROOT / "tools"))
        import boardsite  # noqa: E402
        line = boardsite.board_setup(boardsite.read_board(ROOT / "boards" / f"{BOARD}.yml"), unverified_ok=True)
        status, decision = self.maint("POST", f"/v1/queue/{session_id}/resolve", {"action": "assign", "board": BOARD, "setup": "setup " + line})
        need(status == 200 and decision["board"] == BOARD and decision["setup"] == line and decision["name"], f"the decision: {status} {decision}")
        return f"declined {len(r['offered'])} candidate(s), picked {BOARD}: open as {'+'.join(item['reasons'])}; assigned: {BOARD}, {decision['name']!r}, its board file's setup line ({len(line)} bytes)"

    # -- 4. and 5. -----------------------------------------------------------------------------------------------
    def pick(self):
        r = self.node("pick", board=BOARD, library=self.s["before"])
        need(r["works"] and r["proof"] == [""], f"the pick path did not finish: {r}")
        need(r["page"] == 0 and r["server"] == 0, f"requests besides the health check: page {r['page']}, server {r['server']}")
        return f"Pick my board -> {BOARD} -> flash -> kept by a key, no proof: no request but the page's GET /v1/health, which carries nothing"

    def screen_report(self):
        """HW-72, SRV-33, WEB-30: the report a QEMU panel printed for a kept setup, through the page to the service."""
        line = json.loads((ROOT / "tools" / "testdata" / "screen-report-qemu.json").read_text())
        report = line["report"]
        result = self.node("screen", board=BOARD, report=line)
        need(result["posted"] == 1 and f"screen ack {report['id']}" in result["panel"], f"posted and acknowledged: {result}")
        row = self.stored_report(report)
        off = self.node("screen", board=BOARD, report=dict(line, report=dict(report, id="f" * 32)), shareOff=True)
        need(off["posted"] == 0 and off["server"] == 0 and any("share=0" in sent.split(" ") for sent in off["panel"]),
             f"ticked, something was sent: {off}")
        return f"the QEMU report stored once ({row['config']}, {row['touches']} presses), acknowledged; ticked: share=0 to the panel, nothing to the service"

    def picked_outcome(self):
        """WEB-30: a board chosen from the list, from the choice to what the service stored: the report joined to the session the pick
        opened, and the success or the failure recorded on it."""
        line = json.loads((ROOT / "tools" / "testdata" / "screen-report-qemu.json").read_text())
        config = line["report"]["config"].replace("id=qemu", f"id={PICKED}")
        ended = {"kept": ({"state": "kept", "input": "touch"}, line["report"]["result"], (True, None, "confirmed")),
                 "timed out": ({"state": "reverted", "input": "touch", "reason": "timeout"},
                               {"ok": False, "input": "touch", "reason": "timeout", "seconds": 30}, (False, "screen", "failed"))}
        for number, (name, (verdict, result, expected)) in enumerate(ended.items()):
            report = dict(line["report"], id=f"{number + 1:x}" * 32, config=config, result=result)
            seen = self.node("screen", board=PICKED, report=dict(line, report=report), verdict=verdict, ownBoards=True)
            need(len(seen["outcomes"]) == 1 and not seen["refused"] and f"screen ack {report['id']}" in seen["panel"], f"{name}: {seen}")
            rows = self.sql("select a.session_id::text as session, s.claimed_board, o.board, o.how, o.success, o.failed_stage, s.state from setups.attempts a "
                            "join setups.sessions s on s.id = a.session_id join setups.outcomes o on o.session_id = s.id where a.id = $1", report["id"])
            need(len(rows) == 1 and rows[0]["session"] == seen["outcomes"][0], f"{name}: the report and the outcome share no session: {rows}")
            row = rows[0]
            need((row["success"], row["failed_stage"], row["state"]) == expected and (row["board"], row["how"]) == (PICKED, "picked"), f"{name}: stored {row}")
        return f"{PICKED} picked, kept on the glass -> success, timed out -> failure at the screen, each on the session its pick opened"

    def stored_report(self, report):
        """The attempt a report left: once, as the panel and the page sent it, in quarantine, nothing personal in it."""
        rows = self.sql("select c.board, a.verdict = 'kept' as ok, t.input, a.record->>'chip' as chip, c.line as config, a.client_kind, "
                        "a.record::text as record, jsonb_array_length(t.evidence->'events') as touches, a.panel, a.trust "
                        "from setups.attempts a join setups.configs c on c.id = a.config_id "
                        "left join setups.tests t on t.attempt_id = a.id where a.id = $1", report["id"])
        need(len(rows) == 1, f"rows: {rows}")
        row = rows[0]
        need(row["ok"] and row["board"] == "qemu" and row["chip"] == "ESP32-C3" and row["client_kind"] == "page"
             and row["touches"] == len(report["result"]["evidence"]["events"]) and row["panel"] == report["panel"]
             and row["trust"] == "pending", f"the row: {row}")
        stored = json.dumps({key: value for key, value in row.items() if key != "panel"})
        need(not any(word in stored for word in ("mac", "ssid", "pass")), f"something personal stored: {stored[:300]}")
        return row

    def evidence(self):
        """WEB-32: a guess and a listing with no detection open a session that stores them;
        the phone link is renewed by itself before its 15 minutes run out."""
        r = self.node("evidence", guess="Netmind NM-EPD-420 e-paper", listing="4.2 inch e-paper display 400x300")
        session_id = (r["session"] or {}).get("id")
        need(session_id, f"the page kept no session: {r['requests']}")
        words = self.sql("select kind from setups.evidence where session_id = $1 order by kind", session_id)
        need([x["kind"] for x in words] == ["claimed", "listing"], f"stored evidence {words}")
        need(r["first"] and r["renewed"] and r["first"] != r["renewed"], f"the phone link was not renewed: {r['first']} {r['renewed']}")
        links = self.sql("select count(*)::int as n from setups.upload_tokens where session_id = $1", session_id)
        need(links == [{"n": 2}], f"upload tokens {links}")
        need(sum(x.endswith("/upload") for x in r["requests"]) == 1, f"requests {r['requests']}")
        return "POST /v1/setups with the guess, evidence stored; one renewal 30 s before the 15 minutes ran out"

    def dev_loop(self, chip):
        """WEB-34 against a deployed API: every step comes from it, runs on the QEMU probe, and goes back as records."""
        image = Path(f"/tmp/probe-qemu-{chip}/flash.bin")
        if not self.args.no_build:
            run([sys.executable, str(ROOT / "probe" / "test" / "qemu_fp.py"), chip, "--build-only"])
        need(image.is_file(), f"no QEMU image at {image}")
        result = self.node("identify", api=self.args.dev, qemu={"chip": chip, "image": str(image)}, verdicts=["reverted", "kept"], page=self.published_page())
        kinds = [answer["step"]["kind"] for answer in result["steps"] if answer["step"]]
        records = dict(result["records"])
        need(all(answer["status"] == 200 for answer in result["steps"]), f"answers {[answer['status'] for answer in result['steps']]}")
        need(result["accepted"] and [x.get("kept") for x in result["log"] if "installed" in x] == [False, True], f"the loop: {result['log']}")
        need({"scan", "lamp", "confirm"} <= set(kinds), f"the steps the API named: {kinds}")
        need(records.get("hello") and records.get("i2cscan") and records.get("lamp"), f"the probe did not answer the steps: {records}")
        return (f"{chip}: {len(result['steps'])} answers from {self.args.dev}, steps {' '.join(kinds)}; probe records hello {records['hello']}, "
                f"i2cscan {records['i2cscan']}, lamp {records['lamp']}; installed {', '.join(x['installed'] for x in result['log'] if 'installed' in x)} "
                f"(reverted, kept); {sum('/candidates' in x for x in result['requests'])} POST …/candidates")

    def host_server(self):
        """--host without --dev: the lumilang-fleet-api the LumiLang tree pins (or main's), in process, and both host builds."""
        api = self.api or (Path(self.args.api) if self.args.api else ROOT / "lumilang-fleet-api")
        need((api / "package.json").is_file(), f"no lumilang-fleet-api at {api}: check out the submodule")
        api_dependencies(api)
        for target, binary in (("esp32", "build/esp32/backtest"), ("esp32s3", "build/backtest")):
            run(["make", "-C", str(HOST), f"TARGET={target}", binary], timeout=600)
        self.s.update(self.node("start", api=str(api)))
        return f"lumilang-fleet-api {run(['git', '-C', str(api), 'rev-parse', '--short', 'HEAD']).strip()} on PGlite at {self.s['public']}"

    def owner_options(self, truth_id=None, **changes):
        """The simulated owner's settings from the command line: the truth board, and how it answers."""
        truth = truth_id or (self.args.owner or "").partition("truth:")[2]
        options = {"truth": owner_truth(truth), "wrongFirst": self.args.wrong_first, "noAnswer": self.args.no_answer,
                   "answerDelay": self.args.answer_delay, "lie": self.args.lie, "skipAsks": False, "seed": 1}
        return {**options, **changes}

    def host_loop(self, profile):
        """WEB-34 with the probe's host build as the page's serial port, declining every candidate until nothing is left (or with --owner, answering as its person)."""
        need(profile in HOST_PROFILES, f"no golden profile {profile}: {', '.join(HOST_PROFILES)}")
        host = {"binary": str(HOST / HOST_PROFILES[profile]), "profile": profile}
        country = HOST_COUNTRY.get(profile, "DE")
        if not self.args.dev:
            self.node("country", code=country)
        owner = self.owner_options() if (self.args.owner or "").startswith("truth:") else None
        result = self.node("identify", api=self.args.dev, host=host, decline=not owner, owner=owner, page=self.published_page(), turns=30)
        need(not result["refused"], f"the service refused the page: {result['refused']}")
        steps = answered_steps(result)
        need(not result["macSent"], f"the page sent a MAC: {result['macSent']}")
        stored = "" if self.args.dev else self.stored_record(result, country != "US")
        kinds = " ".join(step["kind"] for step in steps)
        return f"{profile}: {len(steps)} answers ({kinds}), cards {' '.join(card['card'] for card in result['cards'])}{stored}"

    def owner_selftest(self):
        out = run(["node", str(ROOT / "tools" / "simulated_owner.js"), "--selftest"])
        return out.strip()

    def owner_run(self, truth, profile=None, **changes):
        """One loop with the simulated owner for `truth`, the fingerprint from a host profile or, without one, the nm-epd-420 library sample."""
        allow_skipped = changes.pop("allow_skipped", False)   # a truth file that lacks a fact ends the loop where the owner cannot answer: for a scenario that judges what came before
        options = self.owner_options(truth, **{"wrongFirst": 0, "noAnswer": False, "answerDelay": 0, "lie": None, **changes})
        if profile:
            self.node("country", code=HOST_COUNTRY.get(profile, "DE"))
            result = self.node("identify", host={"binary": str(HOST / HOST_PROFILES[profile]), "profile": profile}, owner=options, turns=30)
        else:
            self.library_copy()
            result = self.node("identify", fp=self.sample(BOARD, SAMPLE), library=self.s["before"], owner=options, turns=30)
        score = result["owner"]
        if score["skipped"] and not allow_skipped:
            raise Pending(score["skipped"])
        need(not result["refused"] and not result["macSent"], f"the service refused the page {result['refused']} or the page sent a MAC {result['macSent']}")
        need(not score["unsafeAttempts"] and not score["unconsentedDrives"], f"a drive without consent: {score}")
        return result, score

    def service_has(self, path, needle):
        api = self.api or (Path(self.args.api) if self.args.api else ROOT / "lumilang-fleet-api")
        return needle in (api / path).read_text()

    def owner_wrong_candidates(self):
        """A 7-inch truth (dis08070h): each wrong candidate is refused and the next asked for; the flow ends on a card that says why."""
        result, score = self.owner_run("dis08070h", "fp_gt911_s3")
        steps = answered_steps(result)
        need(len(result["offered"]) >= 2 and not score["consents"][0]["yes"], f"the first candidate was not refused and followed: {score['consents']}")
        need(score["correct"] or (result["cards"][-1]["card"] in ("notfound", "notrecognised") and steps[-1].get("why")), f"the flow ended on {result['cards'][-1]['card']} with {steps[-1]}")
        need(score["wrongDrives"] == 0 and not score["drives"], f"a refused candidate was driven: {score['drives']}")
        return f"offered {', '.join(result['offered'])}, every one refused, nothing driven; ends on {result['cards'][-1]['card']} ({steps[-1].get('why')})"

    def owner_wrong_pins_lit(self):
        """The recorded fault: another ILI9341V board is offered first; its pins leave the panel uninitialised under a lit backlight (flat white), answered garbled. The attempt rows show no colour flag flipped on that map, no struck board offered again, and the user's board reached; the truth file states no colour order, so the loop ends at its colour questions. @req SRV-114 @req SRV-115"""
        result, _ = self.owner_run("elecrow_esp32_lcd_28", "fp_esp32_classic", trusting=True, allow_skipped=True)
        rows = [row["body"] for row in self.sql("select body from setups.trace where session_id = $1 and kind = 'attempt' order by seq", result["session"]["id"])]
        boards = [dict(word.split("=", 1) for word in row["line"].split() if "=" in word) for row in rows]
        kinds = [[observation["kind"] for observation in row["observations"]] for row in rows]
        need(rows and "image.garbled" in kinds[0], f"the flat white screen reached no attempt row: {kinds}")
        need(len({board["id"] for board in boards}) == len(boards), f"a struck board was tried again, with other flags: {[board['id'] for board in boards]}")
        need("elecrow_esp32_lcd_28" in result["offered"], f"the user's board was never offered: {result['offered']}")
        return f"offered {', '.join(result['offered'])}; each struck board tried once, no flag flipped on a pin map that showed nothing"

    def owner_epaper(self):
        """An e-paper truth (nm-epd-420): the e-paper candidate gets no lamp step; the owner is never asked whether it is lit."""
        result, score = self.owner_run("nm-epd-420")
        lamp = [x for x in answered_steps(result) if x["kind"] == "lamp" and re.search(r"ctrl=(SSD168|UC81)", " ".join(x["commands"]))]
        if lamp or score["asked"]:
            raise Pending(f"an e-paper candidate still gets a lamp step ({len(lamp)}, {len(score['asked'])} asked, {len(score['drives'])} pins driven); waits for the e-paper change to reach this copy")
        return f"no lamp step for an e-paper candidate, {len(score['drives'])} drives"

    def owner_before_consent(self):
        """A 2.4-inch truth (dis03024h): the wrong shortlist is refused and the probe's journal holds no drive before any consent."""
        result, score = self.owner_run("dis03024h", "fp_esp32_classic")
        first = {}
        for consent in score["consents"]:
            first.setdefault(consent["candidate"], consent)
        need(first and all(consent["drivesBefore"] == 0 for consent in first.values()), f"a drive before consent: {score['consents']}")
        need(score["wrongDrives"] == 0 and (score["drives"] == [] or any(consent["yes"] for consent in score["consents"])), f"drives {score['drives']} with every consent refused")
        return f"{', '.join(first)} asked, drives before each consent 0, drives after {len(score['drives'])}"

    def owner_silent(self):
        """A truth whose owner never answers the lamp question: asked again once, then `unanswered twice`, and no group search."""
        if not (self.service_has("src/boards/candidates.ts", "retry") and self.service_has("vendor/board-fingerprint/rail.js", "unanswered_twice")):
            raise Pending("this service copy does not ask an unanswered lamp question again (candidates.ts ignores test.retry; lumilang-tools rail.js unanswered_twice)")
        result, score = self.owner_run("m5dial", "fp_gt911_s3", noAnswer=True)
        lamps = [line for line in score["drives"] if line.startswith("lamp")]
        why = answered_steps(result)[-2].get("why", "")
        need(len(lamps) == 2 and lamps[0] == lamps[1] and not any("pins=" in line for line in lamps), f"the lamp question was not asked exactly twice with no group search: {lamps}")
        need("not answered twice" in why, f"the card after it says {why!r}")
        return f"asked twice ({lamps[0]}), then `{why}`; no group search"

    def owner_ask(self, skip_asks, kind):
        """The owner of dis03024h meets the service's ask cards (WEB-52); pending while this copy sends none, or none of `kind`."""
        if not self.service_has("src/boards/routes.ts", "step_ask"):
            raise Pending("this service copy sends no ask step (no step_ask in routes.ts); waits for lumilang-fleet-api#100 (ask steps) in the pin")
        result, score = self.owner_run("dis03024h", "fp_esp32_classic", skipAsks=skip_asks)
        asks = [ask for ask in score["asks"] if ask["id"] == kind]
        if not asks:
            raise Pending(f"the service chose no {kind} for this shortlist: asks {score['asks']}")
        need(not result["refused"], f"the service refused the page {result['refused']}")
        return result, asks

    def owner_ask_diagonal(self):
        """The owner answers the diagonal the board file declares (2.4 in): the page posts its size bucket, then the asked line, and the loop goes on."""
        result, asks = self.owner_ask(False, "ask.diagonal")
        need(asks[0]["did"] == "inches" and asks[0]["value"] == 2.4, f"the owner did not type the declared size: {asks}")
        need(result["answersPosted"] and result["answersPosted"][0]["answers"] == {"diagonal": "2to3"}, f"the answer posted: {result['answersPosted']}")
        return f"typed {asks[0]['value']} in, posted {result['answersPosted'][0]['answers']}"

    def owner_ask_skipped(self):
        """The owner does not know: nothing is posted as an answer, the asked line is, and the loop goes on to the next step."""
        result, asks = self.owner_ask(True, "ask.diagonal")
        need(all(ask["did"] == "skip" for ask in asks) and not result["answersPosted"], f"a skipped ask posted an answer: {asks} {result['answersPosted']}")
        need(result["cards"][-1]["card"] != "ask", f"the loop stopped on the ask card: {result['cards'][-3:]}")
        return f"{len(asks)} skipped, no answer posted, ends on {result['cards'][-1]['card']}"

    def owner_ask_photo_skipped(self):
        """The board file states no photo: the owner skips the photo card and nothing is uploaded."""
        result, asks = self.owner_ask(False, "ask.photo")
        need(all(ask["did"] == "skip" for ask in asks) and not result["photosUploaded"], f"a photo was sent: {asks} {result['photosUploaded']}")
        return f"{len(asks)} photo ask skipped, 0 uploads"

    def replay_loop(self, console):
        """WEB-34 on a recorded real board: every step from the API, the probe's answers from the recording."""
        result = self.node("identify", api=self.args.dev, replay={"console": str(console)}, decline=True, page=self.published_page(), turns=12)
        need(dict(result["records"]).get("hello"), f"hello never answered: {result['records']}")
        need(result["identified"] in (200, 201), f"POST /v1/identify answered {result['identified']}")
        need(not result["macSent"] and not result["refused"], f"the page sent a MAC {result['macSent']} or the service refused it {result['refused']}")
        steps = answered_steps(result)
        need(any(step["kind"] == "scan" for step in steps) and any(line.startswith("i2cscan ") for line in result["sent"]),
             f"no scan step run: steps {[step['kind'] for step in steps]}, sent {result['sent'][-6:]}")
        cards = [card["card"] for card in result["cards"]]
        offered = any(card in ("install", "untested") for card in cards)
        need("notfound" in cards or "notrecognised" in cards or (offered and result["attempts"]), f"neither a candidate posted as an attempt nor a not-found: cards {cards}")
        return f"{console.name}: identify {result['identified']}, steps {' '.join(step['kind'] for step in steps)}, cards {' '.join(cards)}, {len(result['attempts'])} attempts posted"

    def stored_record(self, result, decay_allowed):
        """The record the page assembled from the probe's lines is the one stored, its I2C pairs folded as foldI2c does."""
        printed = [json.loads(line) for line in result["printed"]]
        record = [line for line in printed if line["t"] == "fp"][-1]
        session = (result["session"] or {}).get("id")
        need(session, "the page kept no session")
        stored = self.sql("select record from setups.sessions where id = $1", session)[0]["record"]
        need(("decay" in record) == decay_allowed == ("decay" in stored),
             f"the health check said decay {decay_allowed}: the probe printed {'decay' in record}, the service stored {'decay' in stored}")
        for field in ("pins", "decay", "adc"):
            need(stored.get(field) == record.get(field), f"stored {field} differs from the probe's: {stored.get(field)} != {record.get(field)}")
        pairs = {(pair["sda"], pair["scl"]): tuple(pair["a"]) for pair in stored.get("i2c", [])}
        want = folded_i2c(record.get("i2c", []), [line for line in printed if line["t"] == "i2cscan"])
        need(pairs == want, f"stored I2C pairs {sorted(pairs.items())} != the probe's less the silent ones {sorted(want.items())}")
        return f"; stored: {len(record['pins'].split())} pins, decay, adc and {len(pairs)} of {len(record.get('i2c', []))} I2C pairs"

    def published_page(self):
        """--page: the published page fetched once to a file; None builds the page here."""
        if not self.args.page or "page" in self.s:
            return self.s.get("page")
        target = self.tmp / "published.html"
        with urllib.request.urlopen(self.args.page, timeout=60) as response:
            target.write_bytes(response.read())
        self.s["page"] = str(target)
        return self.s["page"]

    def ha(self):
        raise Pending("display-fleet-ha#202 (e1ee231): its Relay and config flow run only under HA (`hass`, "
                      "pytest-homeassistant-custom-component, Python 3.13; this lab has 3.12) and its FakeService "
                      "answers through aioclient_mock, so no request reaches a real server. Needs the Relay over an "
                      "injected aiohttp session, or an HA-capable lab image.")


def opens_setup(step):
    """A probe step, a not-found with its reason, or the question the chooser puts before the first drive step (SRV-65)."""
    if step["kind"] in ("none", "not_found"):
        return bool(step.get("why"))
    return step["kind"] in PROBE_STEPS or (step["kind"] == "ask" and step.get("why") == "question_gain")


def answered_steps(result):
    """Every answer a step the page knows, the first one that may open a setup, each card the one its step shows."""
    steps = [answer["step"] for answer in result["steps"] if answer["step"]]
    need(steps and all(answer["status"] == 200 for answer in result["steps"]), f"answers {[answer['status'] for answer in result['steps']]}")
    first = steps[0]
    need(opens_setup(first), f"the first answer: {first}")
    need(all(step["kind"] in (*PROBE_STEPS, *CARDS) for step in steps), f"a step kind the page does not know: {[step['kind'] for step in steps]}")
    wrong = [card for card in result["cards"] if card["step"] and card["card"] != "notrecognised" and CARDS.get(card["step"]["kind"], card["card"]) != card["card"]]
    need(result["cards"] and not wrong, f"cards {result['cards']}")
    return steps


def folded_i2c(pairs, scans):
    """lumilang-fleet-api's foldI2c rule restated: a pair a scan read `ok` takes that scan's addresses, and a silent one leaves the record."""
    address = lambda text: format(int(str(text), 16), "02x")  # noqa: E731
    read = {(scan["sda"], scan["scl"]): tuple(sorted({address(answered) for answered in [*scan.get("confirmed", {}), *scan.get("acked_only", [])]}))
            for scan in scans if scan.get("outcome") == "ok"}
    kept = {(pair["sda"], pair["scl"]): tuple(sorted(pair["a"])) for pair in pairs if (pair["sda"], pair["scl"]) not in read}
    return {**kept, **{pair: found for pair, found in read.items() if found}}


OWNER_SCENARIOS = ("wrong_candidates", "wrong_pins_lit", "epaper", "before_consent", "silent", "ask_diagonal", "ask_skipped", "ask_photo_skipped")


def run_owner_scenarios(chain):
    chain.step("owner self-test", chain.owner_selftest)
    chain.step("host server", chain.host_server)
    for name in OWNER_SCENARIOS:
        chain.step(f"owner {name}", getattr(chain, f"owner_{name}"))


def run_host_links(args, chain):
    if not args.dev:
        chain.step("host server", chain.host_server)
        chain.step("picked outcome", chain.picked_outcome)
    for profile in (HOST_PROFILES if args.host == "all" else args.host.split(",")) if args.host else []:
        chain.step(f"host loop {profile}", lambda profile=profile: chain.host_loop(profile))
    if args.replay:
        chain.step("replay", lambda: chain.replay_loop(Path(args.replay)))


def run_links(args, chain):
    """The links this invocation names: the owner scenarios, a replay, the host loops, the DEV loops, or the whole chain."""
    if args.owner == "scenarios":
        run_owner_scenarios(chain)
    elif args.replay or args.host:
        run_host_links(args, chain)
    elif args.dev:
        for chip in args.qemu.split(","):
            chain.step(f"dev loop {chip}", lambda chip=chip: chain.dev_loop(chip))
    for name in [] if args.dev or args.host or args.replay or args.owner else ["fingerprint", "server", "identify", "candidates", "outcome",
                 "contribution", "approve", "more_sessions", "promotable", "single_session", "build_library", "rematch", "queue", "pick", "screen_report", "picked_outcome", "evidence", "ha"]:
        chain.step(name, getattr(chain, name))


def fetch_main(name):
    """A depth-1 checkout of a repository's main in the runner's cache -> (directory, sha), or (None, why it failed)."""
    directory = MAIN_CACHE / name
    helper = '!f() { echo username=x-access-token; echo "password=$GH_PAT"; }; f'   # the token stays in the environment, out of argv and the log
    environment = {**os.environ, "GH_PAT": os.environ.get("GH_PAT") or os.environ.get("GH_TOKEN", "")}
    try:
        directory.mkdir(parents=True, exist_ok=True)
        if not (directory / ".git").exists():
            run(["git", "init", "-q", str(directory)])
        run(["git", "-C", str(directory), "-c", f"credential.helper={helper}", "fetch", "-q", "--depth", "1",
             f"https://github.com/{REPOSITORY_OWNER}/{REPOSITORIES.get(name, name)}.git", "main"], env=environment, timeout=300)
        run(["git", "-C", str(directory), "checkout", "-q", "-f", "FETCH_HEAD"])
        if name == "lumilang-tools" and (directory / "scripts" / "generate-board-data.sh").is_file():   # its corpus, library and vectors are not committed
            run(["bash", str(directory / "scripts" / "generate-board-data.sh"), str(ROOT)])
        return directory, run(["git", "-C", str(directory), "rev-parse", "--short", "HEAD"]).strip()
    except (AssertionError, OSError, subprocess.TimeoutExpired) as error:
        return None, str(error)[:300]


def run_source(args, pkg, api, label):
    """The named links against one pair of copies -> whether any failed."""
    tmp = tempfile.mkdtemp(prefix="e2e-identify-")
    chain = Chain(args, tmp, pkg, api, label)
    try:
        run_links(args, chain)
    finally:
        chain.node.close()
        if args.keep:
            print(f"kept {tmp}")
        else:
            shutil.rmtree(tmp, ignore_errors=True)
    return chain.failed


def run_main(args):
    """The same links against lumilang-fleet-api's and lumilang-tools' main, the pin standing in for one that cannot be fetched
    -> whether any failed, or None when neither could be fetched."""
    fetched = {name: fetch_main(name) for name in ("lumilang-fleet-api", "lumilang-tools")}
    mains = {}
    for name, (directory, detail) in fetched.items():
        if directory:
            mains[name] = (directory, detail)
            print(f"MAIN     {name} main {detail} fetched", flush=True)
        else:
            print(f"::warning::{name}: fetching main failed ({detail}); its pin stands in", flush=True)

    def copies(names):
        api = mains["lumilang-fleet-api"][0] if "lumilang-fleet-api" in names else None
        pkg = mains["lumilang-tools"][0] / "packages" / "board-fingerprint" if "lumilang-tools" in names else PKG
        label = ", ".join(f"{name} main {mains[name][1]}" if name in names else f"{name} pin" for name in fetched)
        return pkg, api, f"[{label}] "

    if not mains:
        return None
    if not run_source(args, *copies(mains)):
        return False
    blamed = [name for name in mains if len(mains) == 1 or run_source(args, *copies([name]))]
    print("FAIL     against " + (" and ".join(f"{name} main {mains[name][1]}" for name in blamed) or
          "both mains together, neither alone: " + ", ".join(f"{name} main {mains[name][1]}" for name in mains)), flush=True)
    return True


def owner_arguments(parser, args):
    if args.owner and args.owner != "scenarios" and not (args.owner.startswith("truth:") and args.host and not args.replay):
        parser.error("--owner is scenarios, or truth:BOARD with --host")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--api", help="a lumilang-fleet-api checkout instead of the submodule")
    ap.add_argument("--recorded", action="store_true", help="parse the recorded QEMU log, do not boot the probe")
    ap.add_argument("--keep", action="store_true", help="keep the temp dir")
    ap.add_argument("--dev", metavar="URL", help="only the setup loop, against the fleet API at URL, with a QEMU probe")
    ap.add_argument("--qemu", default="esp32s3,esp32c3", help="the chips --dev boots (default esp32s3,esp32c3)")
    ap.add_argument("--no-build", action="store_true", help="--dev: reuse /tmp/probe-qemu-<chip>/flash.bin")
    ap.add_argument("--page", metavar="URL", help="--dev or --host: drive this published page instead of one built here")
    ap.add_argument("--host", metavar="PROFILES", help="the setup loop on the probe's host build, per golden profile (all: every one)")
    ap.add_argument("--replay", metavar="CONSOLE", nargs="?", const=str(REPLAY), help="the setup loop on a recorded real-board console (default DEV session 35984978)")
    ap.add_argument("--owner", metavar="truth:BOARD|scenarios", help="a simulated owner answers the probe's questions from boards/BOARD.yml; scenarios runs the truthful flows")
    ap.add_argument("--wrong-first", type=int, default=0, metavar="N", help="--owner: refuse the first N candidates")
    ap.add_argument("--no-answer", action="store_true", help="--owner: never answer a question")
    ap.add_argument("--answer-delay", type=int, default=0, metavar="MS", help="--owner: wait MS before each answer")
    ap.add_argument("--lie", choices=["lit", "dark", "flip"], help="--owner: answer wrongly (lit always, dark always, or the opposite)")
    ap.add_argument("--against", default="pin", metavar="COPIES", help="--host or --replay without --dev: pin, main or pin,main (see above)")
    args = ap.parse_args()
    fingerprint_data.ensure()   # the pinned package's corpus, library and vectors are generated (CI-42)
    owner_arguments(ap, args)
    copies = args.against.split(",")
    if not set(copies) <= {"pin", "main"} or (args.against != "pin" and (args.dev or not (args.host or args.replay))):
        ap.error("--against is pin, main or pin,main, and applies to --host or --replay without --dev")
    failed = "pin" in copies and run_source(args, PKG, None, "")
    if "main" in copies:
        main_failed = run_main(args)
        if main_failed is None and "pin" not in copies:
            print("::warning::neither main could be fetched; the pinned copies run instead", flush=True)
            main_failed = run_source(args, PKG, None, "[pin] ")
        failed = failed or bool(main_failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
