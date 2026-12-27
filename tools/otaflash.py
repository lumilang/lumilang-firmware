#!/usr/bin/env python3
"""
otaflash — flash a development board with one command, over the broker.

@req DEV-14
@req OTA-11
@req OTA-13
@req OTA-15
@req DEV-55

    tools/otaflash.py <device-id> --approve      # enrol a board in the dev fleet
    tools/otaflash.py <device-id> [plugin ...]   # build this tree, push, confirm
    tools/otaflash.py <device-id> --revoke       # take it out again

    tools/otaflash.py <device-id> --image X.bin  # push an image that exists

A lab build is built as the account the board is logged in as (its retained announce), so the push needs no
new binding on the broker: the broker lets only that account speak on the board's namespace (DEV-55). That account's password is
the file named for it in $OTAFLASH_ACCOUNT_DIR (default ~/.config/otaflash/accounts); without it the push stops before
building. `--image` bytes cannot change account: ones that dial as another account than the board's are refused before any
byte moves, because the board would stay silent and roll back after about 10 min. So is a check that cannot run, and a
lab build without the dev manifest's signer (DEV-58). Nothing overrides any of them.

A 4 MB board on the chain-load table (OTA-11) refuses a push: its other slot
is the loader. It is ordered instead, and its loader fetches the image:

    tools/otaflash.py <device-id> --chain-url https://.../panel.bin --image X.bin   # X.bin: the bytes at the url
    tools/otaflash.py <device-id> --chain-topic [--image X.bin]   # dev images only (OTA-13)

A board whose up/device says its loader slot holds anything but the loader
(a first flash leaves the probe there) gets LOADER first, which needs both:

    tools/otaflash.py <device-id> --loader-url https://.../chainload.bin --loader-image chainload.bin [--chain-url ...]

--chain-topic leaves the image retained on disp/<id>/dn/fw/<n> (4-byte offset,
then the bytes) and clears it once the board is back on the new version.

A board whose health names an `ota_key` takes only images signed by that key:
a build is signed when PANEL_OTA_KEY holds it (a lab's development signing key), and
of an `--image` and its `-dev`/release sibling the one the board trusts is sent;
anything else is refused here before anything is sent.
    tools/otaflash.py <device-id> --watch 60     # just read what the board says
    tools/otaflash.py <device-id> --abort        # drop a transfer it is holding

The first three are the fleet workflow, one command each. A board refuses a
push until it has been approved, the approval lives in the board's own NVS so
it survives reboots and updates, and `--revoke` takes it back without anyone
touching the board. `--watch` prints the board's health, whose `ota_push`
field is "absent" (no receiver in this image at all), "unapproved" or
"approved" - so "which of these boards did I enrol" is a question with an
answer rather than a memory.

PROD-BLOCKER. This installs firmware on a device over a plaintext link; a
board built without a signing key checks nothing but the broker password. It exists because the
board cannot complete an HTTPS fetch — ~48.5 KB of internal DRAM free and
mbedtls_ssl_setup() wants 23,384 of it — so the update a `dn/ota` trigger
starts can never finish. Read DEV-14 in the register before pointing this at
anything but a bench, and never at a board somebody else owns.

Nobody flashing a development board should have to compose a set, find a
path in `panel/sets/`, or hand-run a publish, so this does the whole thing:

  1. reads the board's retained `disp/<id>/up/health` to learn which chip it
     is and what it is running now;
  2. composes and builds this tree for that chip with `plugin/plugc.py`;
  3. pushes the image over MQTT, paced by the board's own acknowledgements;
  4. waits for the board to come back and **confirms it is running the image
     that was just sent**, by reading `up/health` again.

Between 1 and 2 it refuses an image that would leave the board unreachable.
An image is not only newer or older than the one a board runs, it is also
*smaller*: the set composed here is what the board will have, and everything
outside it is gone. The board is reachable at all because of what is in that
set - the health topic, the log and the receiver this program is talking to
arrive over a plugin - so an image without one installs once and then answers
nothing, and getting the board back needs somebody standing next to it.
`disp/admin` spent 2026-09-05 exactly there, because a bare
`otaflash.py admin` composed `launcher` alone.

So there is a floor, and it is a property of the image rather than a
comparison with the board: **an installed image must leave the board
remotely reachable and flashable again**. It is declared in
`plugin/flashable.json` - one plugin declaring the `remote-control-link`
role and requiring `control` and a network transport - and read from there
rather than written down here, because it is a product rule and not a
constant belonging to this program.
Above the floor, dropping a plugin is a product decision: it passes, and is
printed. Below it, the push stops. So do two things this cannot check at
all: a board that does not answer `PLUGLIST`, and `--image` bytes composed
somewhere else. All three take --i-can-power-cycle-this-board, which prints
what is being given up before it proceeds. The default set is now the one
the board is already running, which the board answering at all proves clears
the floor.

Step 4 cannot rest on `version`: every lab build of one set is
<base>+<set>.dev, so a board that rolled back to one reports the version sent.
The health's `build`, the running ELF's SHA-256 prefix, is compared with the
digest in the bytes sent. An image that writes no `build` (an older one given
to --image) is confirmed by version and uptime, and the output says so.
Exit 0 means the board came back on the new firmware. Any other outcome is a
non-zero exit with the reason on stdout — including "it installed and I could
not confirm it", which is a different failure from "it refused" and is
reported as one.

The protocol, which panel/main/panel_ota_mqtt.c implements on the other end:

    disp/<id>/dn/ota/approve <id>, the board's own, so a mistyped device id
                             enrols nobody instead of enrolling somebody else
    disp/<id>/dn/ota/revoke  empty; takes the approval back, and drops a
                             transfer in flight with it
    disp/<id>/dn/ota/begin   {"size":N,"sha256":"…","target":"…","version":"…"}
    disp/<id>/dn/ota/data    4-byte big-endian offset, then that many bytes
    disp/<id>/dn/ota/end     "" or "commit" to install, "abort" to discard
    disp/<id>/up/ota         what the board says back, including every refusal
    disp/<id>/up/health      retained; the version, the chip, and whether this
                             board is an approved deployment target

Every topic is inside a grant the fleet's ACL already makes — a device reads
`disp/%u/dn/#` and writes `disp/%u/up/#`, the `server` account writes
`disp/+/dn/#` and reads `disp/+/up/#` — so none of this needs a broker
change.

Pacing is the board's, and it has to be explicit. MQTT QoS 1 is hop by hop:
the PUBACK this program waits for comes from the *broker*, which accepts
bytes far faster than the board writes them — measured on the bench, a
1.2 MB image "sent" in 0.1 s at 9 MB/s while the board was still on its
first tenth. Left there, the broker queues the rest, and mosquitto drops
whatever crosses max_queued_messages (1000 by default) without telling
either end; on the board that arrives as a gap and aborts the transfer with
a reason that points at the wrong thing.

So the board reports the byte offset it has reached every 32 KB, and this
holds a window open against it: no chunk goes out while more than --window
bytes are unaccounted for. That is a real end-to-end acknowledgement, which
the protocol does not otherwise have.

Credentials come from the environment (MQTT_HOST, MQTT_PORT, MQTT_USERNAME,
MQTT_PASSWORD) and from nowhere else. None of them is printed - not the
password, and not the username either, which is the board's broker identity.
This is a chatty program otherwise: it prints the host and port it reached,
what the board said about itself, every line the board publishes, and the
progress of the push. What it never prints is a credential.

What this file does not say, because it is about the broker rather than about
this program: `up/health` being retained means a payload is not liveness,
`heap_int` is only comparable settled-against-settled, and the `RESTART` verb
refuses some requests.

There may be no paho and no mosquitto_pub where this runs. The MQTT below is a
minimal 3.1.1 client: one connection that both publishes and subscribes, and
reassembles packets off the stream.
"""
import argparse
import hashlib
import json
import os
import re
import select
import socket
import ssl
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import imagefacts                                           # noqa: E402
import ota_signature                                        # noqa: E402
import time
from pathlib import Path
from urllib.parse import urlparse

ROOT = Path(__file__).resolve().parent.parent

# --------------------------------------------------------------------- MQTT

CONNECT, CONNACK = 0x10, 0x20
PUBLISH, PUBACK = 0x30, 0x40
SUBSCRIBE, SUBACK = 0x82, 0x90
PINGREQ, DISCONNECT = 0xC0, 0xE0


def _rl(n):
    """MQTT's remaining-length varint."""
    out = b""
    while True:
        d = n % 128
        n //= 128
        out += bytes([d | (0x80 if n else 0)])
        if not n:
            return out


def _s(x):
    b = x.encode() if isinstance(x, str) else x
    return struct.pack("!H", len(b)) + b


class Conn:
    """One connection, publishing and subscribing at the same time.

    A push has to watch the board's answers *while* it is sending, so a
    refusal stops it on the next chunk rather than after the last one.
    """

    def __init__(self, host, port, user, password, client_id, ca=None, server_name=None):
        self.connection = socket.create_connection((host, port), timeout=20)
        if ca:
            self.connection = ssl.create_default_context(cafile=ca).wrap_socket(self.connection, server_hostname=server_name or host)
        p = (_s("MQTT") + bytes([4, 0xC2]) + struct.pack("!H", 60)
             + _s(client_id) + _s(user) + _s(password))
        self.connection.sendall(bytes([CONNECT]) + _rl(len(p)) + p)
        self.incoming = b""
        self.acked = set()
        self.next_id = 1
        self.last_ping = time.time()
        head, body = self._packet(20)
        if head is None or (head & 0xF0) != CONNACK:
            raise SystemExit("otaflash: no CONNACK from the broker")
        if body[1] != 0:
            # 4 is bad credentials, 5 is not authorised. The code is printed;
            # nothing from the environment is printed beside it.
            raise SystemExit("otaflash: the broker refused the connection "
                             "(CONNACK return code %d)" % body[1])

    def _packet(self, timeout):
        """The next whole packet off the stream, or (None, None) on timeout."""
        end = time.time() + timeout
        while True:
            length, at, scale, complete = 0, 1, 1, False
            while at < len(self.incoming):
                length += (self.incoming[at] & 127) * scale
                if not self.incoming[at] & 0x80:
                    complete = True
                    break
                scale *= 128
                at += 1
            if complete and len(self.incoming) >= at + 1 + length:
                head = self.incoming[0]
                body = self.incoming[at + 1:at + 1 + length]
                self.incoming = self.incoming[at + 1 + length:]
                return head, body
            left = end - time.time()
            if left <= 0:
                return None, None
            readable, _, _ = select.select([self.connection], [], [], min(left, 1.0))
            if not readable:
                continue
            data = self.connection.recv(65536)
            if not data:
                raise SystemExit("otaflash: the broker closed the connection")
            self.incoming += data

    def pump(self, timeout=0.0, flags=False):
        """Drain what has arrived. Returns [(topic, payload), ...]; with `flags`, [(topic, payload bytes, retained), ...]."""
        got = []
        while True:
            head, body = self._packet(timeout)
            timeout = 0.0
            if head is None:
                break
            kind = head & 0xF0
            if kind == PUBACK:
                self.acked.add(struct.unpack("!H", body[:2])[0])
            elif kind == PUBLISH:
                tl = struct.unpack("!H", body[:2])[0]
                topic = body[2:2 + tl].decode("utf8", "replace")
                off = 2 + tl + (2 if (head >> 1) & 3 else 0)
                got.append((topic, body[off:], head & 1) if flags else (topic, body[off:].decode("utf8", "replace")))
        if time.time() - self.last_ping > 25:
            self.connection.sendall(bytes([PINGREQ, 0]))
            self.last_ping = time.time()
        return got

    def _mid(self):
        self.next_id = self.next_id % 65535 + 1
        return self.next_id

    def subscribe(self, *topics):
        p = struct.pack("!H", self._mid())
        for t in topics:
            p += _s(t) + b"\x00"
        self.connection.sendall(bytes([SUBSCRIBE]) + _rl(len(p)) + p)

    def publish(self, topic, payload=b"", qos=1, wait=60.0, sink=None, retain=False):
        """Publish, and at QoS 1 wait for the acknowledgement.

        The wait is the flow control: the board acknowledges a chunk after it
        has written it to flash, so this returns exactly as fast as the flash
        does. `sink` sees anything that arrives while we wait, which is how a
        refusal stops a push on the next chunk rather than at the end.
        """
        mid = self._mid() if qos else 0
        p = _s(topic) + (struct.pack("!H", mid) if qos else b"") + payload
        self.connection.sendall(bytes([PUBLISH | (qos << 1) | int(retain)]) + _rl(len(p)) + p)
        if not qos:
            return True
        end = time.time() + wait
        while time.time() < end:
            for m in self.pump(0.5):
                if sink:
                    sink(m)
            if mid in self.acked:
                self.acked.discard(mid)
                return True
        return False

    def close(self):
        try:
            self.connection.sendall(bytes([DISCONNECT, 0]))
            self.connection.close()
        except OSError:
            pass


# ------------------------------------------------------------------ the image

CHIPS = {0x0000: "esp32", 0x0002: "esp32s2", 0x0005: "esp32c3",
         0x0009: "esp32s3", 0x000C: "esp32c2", 0x000D: "esp32c6",
         0x0010: "esp32h2", 0x0012: "esp32p4"}

APP_DESC_AT = 24 + 8            # image header, then the first segment header
APP_DESC_MAGIC = 0xABCD5432
HEALTH_BUILD_FORMAT = b',"build":"%s"\0'   # ctrl_channel.c's literal: an image without these bytes reports no `build`


def describe(blob):
    """What the image says it is — target, version, project, ELF digest — out
    of its own bytes, so what this sends and later expects back is derived from
    them rather than from what anybody believes about them.

    The board checks all of it again on arrival. Doing it here as well is not
    redundancy for its own sake: a target mismatch caught on this side costs
    nothing, and caught on the far side costs a megabyte of somebody's flash
    write budget before the refusal.
    """
    if len(blob) < APP_DESC_AT + 256:
        raise SystemExit("otaflash: %d bytes is too short to be an "
                         "application image" % len(blob))
    if blob[0] != 0xE9:
        raise SystemExit("otaflash: this is not an ESP application image "
                         "(first byte 0x%02x, expected 0xe9)" % blob[0])
    chip = struct.unpack_from("<H", blob, 12)[0]
    if struct.unpack_from("<I", blob, APP_DESC_AT)[0] != APP_DESC_MAGIC:
        raise SystemExit("otaflash: no application descriptor where one has "
                         "to be — is this a merged or padded flash image "
                         "rather than the app binary?")

    def txt(at, n):
        raw = blob[APP_DESC_AT + at:APP_DESC_AT + at + n]
        return raw.split(b"\0")[0].decode("utf8", "replace")

    digest_at = APP_DESC_AT + imagefacts.APP_ELF_SHA_OFFSET
    return {"target": CHIPS.get(chip, "0x%04x" % chip),
            "version": txt(16, 32),
            "project": txt(48, 32),
            "elf_sha256": blob[digest_at:digest_at + 32].hex(),
            "reports_build": HEALTH_BUILD_FORMAT in blob}


# ------------------------------------------------------------------ the build

# plugc.py's last line on success. Matched rather than guessed at, and the
# failure to match is reported as a change in plugc's contract rather than
# quietly falling back to a path this file made up.
BUILT_RE = re.compile(r"^built \S+ for (\S+): (\S+)\s+(\d+) bytes\s+-> (.+)$",
                      re.M)


def compose(target, ids, name=None, health=None, account=None, password=None):
    """Build this tree for `target`, and say what it built.

    A person flashing a board should not have to know that a set is composed,
    what its identifier is, or where `panel/sets/` puts the binary. So this
    runs the composer the same way `espsim` does and reads the answer out of
    its own report line.

    `--name` is passed for a reason that is about disk rather than tidiness:
    plugc names a set directory after its set id unless told otherwise, and
    espsim names it after the sorted plugin ids. Following espsim means a lab
    that has already booted this set flashes out of the same build tree
    instead of growing a second ~240 MB copy of it and building it cold. Disk
    on the node is the binding constraint here, not build time.
    """
    why = signature_refusal(health)
    if why:
        raise SystemExit("otaflash: " + why)
    name = name or "-".join(sorted(ids)) or "empty"
    environment = None
    if account:   # a build tree keeps the account it first configured, so each account gets its own
        name += "-as-" + account
        environment = dict(os.environ, PANEL_MQTT_USER=account, MQTT_LINK_ID=account,
                           PANEL_MQTT_PASS=password, MQTT_LINK_PASS=password)
    cmd = [sys.executable, "plugin/plugc.py", "--target", target, "build",
           "--name", name] + ids
    print("composing: %s" % " ".join(cmd[1:]), flush=True)
    run = subprocess.run(cmd, cwd=str(ROOT), text=True, capture_output=True, env=environment)
    sys.stdout.write(run.stdout)
    sys.stderr.write(run.stderr)
    if run.returncode != 0:
        raise SystemExit("otaflash: the build failed — plugc's output is "
                         "above. Nothing was sent to the board.")
    found = BUILT_RE.search(run.stdout)
    if not found:
        raise SystemExit("otaflash: the build succeeded but printed no image "
                         "path, so nothing was sent. Match BUILT_RE to "
                         "plugc.py build's report line.")
    return Path(found.group(4)), found.group(2)


# -------------------------------------------------------------------- the push

# "45% (541662/1202672)" - the board saying where it has actually got to.
# This is the acknowledgement the protocol does not have; see --window.
AT_RE = re.compile(r"^\d+% \((\d+)/\d+\)$")

# The 4-byte big-endian offset every data message carries in front of its
# payload, which is how the board writes a chunk without trusting the order
# they arrive in.
OFFSET = struct.Struct("!I")


def chunks(blob, size):
    """(offset, wire payload) for each piece of `blob`, in order.

    Out here rather than inline in the push loop because it is the one part
    of the transfer that is arithmetic and nothing else, and getting it wrong
    is not visible from either end: an offset that skips or repeats produces
    a board that writes a full-length image whose SHA-256 is somebody else's.
    tools/test_otaflash.py holds it to covering every byte exactly once.
    """
    if size < 1:
        raise SystemExit("otaflash: --chunk must be at least 1 byte")
    for off in range(0, len(blob), size):
        yield off, OFFSET.pack(off) + blob[off:off + size]


def env(name):
    v = os.environ.get(name)
    if not v:
        raise SystemExit("otaflash: %s is not set. Credentials come from the "
                         "environment and from nowhere else." % name)
    return v


def booted_since(health, since_commit):
    """Is this health from a boot after the commit, as far as its `up_ms` says?"""
    uptime = health.get("up_ms")
    return isinstance(uptime, (int, float)) and uptime < since_commit * 1000 + 30000


def runs_sent(health, sent):
    """Does this health name the image `sent`, describe()'s answer for its bytes? @req DEV-14

    `build` decides where the health has one. A health without it cannot come from an image that writes it.
    """
    if health.get("version") != sent["version"]:
        return False
    build = health.get("build")
    if build:
        return sent["elf_sha256"].startswith(build)
    return not sent["reports_build"]


def confirmed(health, sent, before, since_commit):
    """Did the board come back on the image we just sent? @req DEV-14

    Naming it is proof when the board named another version or build before the push. Otherwise (the same bytes
    again, or no `build` and the same version) only a fresh uptime is.
    """
    if not runs_sent(health, sent):
        return False
    if not before or (before.get("version"), before.get("build")) != (health.get("version"), health.get("build")):
        return True
    return booted_since(health, since_commit)


def image_name(version, build):
    """An image as a message names it."""
    return "%s (%s)" % (version, "build %s" % build if build else "no build")


def say_confirmed(health, detail):
    """The confirmation, and what it rests on when the health names no build. @req DEV-14"""
    print("confirmed: running %s, %s" % (image_name(health.get("version"), health.get("build")), detail), flush=True)
    if not health.get("build"):
        print("  note: this health names no `build` (an older image), so only version and uptime vouch for it: a rollback "
              "to an image of the same version would read the same.", flush=True)


def settle(health, sent, before, since_commit):
    """What a health after the commit says: 0 confirmed, 2 the board booted something else, None keep waiting."""
    if confirmed(health, sent, before, since_commit):
        say_confirmed(health, "target %s, up %.0f s" % (health.get("target", "?"), (health.get("up_ms") or 0) / 1000.0))
        return 0
    # An old image's last tick can arrive before the restart, so only a fresh boot counts against the push.
    if health.get("version") and booted_since(health, since_commit) and not runs_sent(health, sent):
        print("otaflash: it came back on %s, not %s — the image was installed and something rolled it back, or the store "
              "replaced it (panel_ota.c installs a differing published version within a minute of the network)."
              % (image_name(health.get("version"), health.get("build")), image_name(sent["version"], sent["elf_sha256"][:9])),
              flush=True)
        return 2
    return None


# ------------------------------------------------------- what it is running

# The set id inside a version, which is <base>+<set>.<build> - what plugc
# builds and what up/health reports. Two images with the same set id hold the
# same plugins, so this alone answers "does this push take anything away"
# whenever the answer is no, without asking the board a second question.
SET_IN_VERSION = re.compile(r"\+([0-9a-f]{6,12})\.")

PLUGLIST_RE = re.compile(r"^@@PLUGLIST (\{.*\})$")
PLUGLIST_END_RE = re.compile(r"^@@PLUGLIST_END (\{.*\})$")

# Spelled out, and spelled as a sentence about the person rather than about
# the program: this is the flag that can end with somebody walking to a board.
# `-f` is typed by habit and `--force` is typed by reflex; this one is typed
# by a person who has decided. @req DEV-14
OVERRIDE = "--i-can-power-cycle-this-board"
REPORT_EVERY = 32768    # panel_ota_mqtt.c: the board reports its offset this often, so a window under it plus a chunk never moves


def set_of_version(version):
    """The set id an image version carries, or None if it carries none."""
    m = SET_IN_VERSION.search(version or "")
    return m.group(1) if m else None


def parse_pluglist(lines):
    """(sorted plugin ids, set id) out of a board's PLUGLIST answer.

    (None, None) until the answer is *complete*. @@PLUGLIST_END carries the
    count, and a list read short is a list whose missing entries this would
    then report as "not on the board" - which is the guard's own mistake,
    arrived at from the other side. Half an answer is no answer.
    """
    ids = []   # the composed set; PluginFS modules beyond it (state installed) are not in the board's count and survive an update
    for raw in lines:
        line = raw.strip()
        # END first: it starts with the other one's prefix. A line that opens
        # as either and then does not parse is a refusal rather than noise -
        # noise is a line the board meant for somebody else, and this is a
        # line meant for us that arrived wrong.
        if line.startswith("@@PLUGLIST_END"):
            m = PLUGLIST_END_RE.match(line)
            try:
                end = json.loads(m.group(1)) if m else None
            except ValueError:
                end = None
            if not isinstance(end, dict) or end.get("count") != len(ids):
                return None, None
            return sorted(ids), end.get("set")
        if line.startswith("@@PLUGLIST"):
            m = PLUGLIST_RE.match(line)
            try:
                entry = json.loads(m.group(1)) if m else None
                if entry.get("state") != "installed":
                    ids.append(entry["id"])
                    if ids[-1] is None:
                        return None, None
            except (ValueError, KeyError, AttributeError):
                return None, None
    return None, None


def board_key(health, none=None):
    """The key digest a board takes updates from, "?" when it checks one it
    does not name (an image from before ota_key), None when it checks none."""
    h = health or {}
    return h.get("ota_key") or ("?" if h.get("ota_sig") == "signed" else none)


def signature_refusal(health):
    """Why nothing built here could go to this board, or None. @req DEV-14"""
    if not board_key(health) or os.environ.get("PANEL_OTA_KEY"):
        return None
    return ("refused: the board takes only images signed by key %s and this "
            "environment has no PANEL_OTA_KEY to sign a build with. A lab signs "
            "its builds when it holds the ota-dev-key secret." % board_key(health))


def pick_variant(health, path):
    """`path`, or its -dev/release sibling, whichever the board's key signed;
    (None, why) when neither did. @req OTA-2"""
    want = board_key(health)
    if not want:
        return path, None
    stem = path.stem[:-4] if path.stem.endswith("-dev") else path.stem
    seen = []
    for p in (path, path.with_name(stem + ".bin"), path.with_name(stem + "-dev.bin")):
        key = p.is_file() and imagefacts.image_key(p.read_bytes())
        if key and (want == "?" or key == want):
            return p, None
        if p.is_file():
            seen.append("%s: %s" % (p.name, key or "unsigned"))
    return None, ("refused: the board takes only images signed by key %s, and "
                  "%s. It would write the image and then refuse it."
                  % (want, "; ".join(dict.fromkeys(seen))))


BIND_PROBE_SECONDS = 4
# A build define leaves each account a NUL-terminated string in the image; creds_new() caps a lab's `lab-<name>` at 31.
LAB_ACCOUNT_PATTERN = re.compile(rb"(?<![A-Za-z0-9_-])lab-[A-Za-z0-9_-]{1,27}(?=\0)")


def image_accounts(blob):
    """The lab accounts these bytes dial as, whoever built them. @req DEV-55"""
    return sorted({found.decode() for found in LAB_ACCOUNT_PATTERN.findall(blob)})


def lab_account():
    """The broker account an image built in this lab dials as, or None outside a lab."""
    user = os.environ.get("PANEL_MQTT_USER", "")   # mqttid: ok this lab's own account, not a panel's name
    return user if user.startswith("lab-") and os.environ.get("MQTT_LINK_BUILD_WINS") else None


ACCOUNT_PATTERN = re.compile(r"[A-Za-z0-9_-]{1,31}")


def account_password(account):
    """The password file `account` has in the accounts folder, or None; read, never printed. @req DEV-55"""
    if not ACCOUNT_PATTERN.fullmatch(account):
        return None
    folder = Path(os.environ.get("OTAFLASH_ACCOUNT_DIR") or "~/.config/otaflash/accounts").expanduser()
    try:
        return (folder / account).read_text().strip() or None
    except OSError:
        return None


def board_standing(device, connection):
    """(ident, holder): the board's ident id and the account it is logged in as, from its retained announce, each None
    when unknown. @req DEV-55"""
    import boardident
    connection.subscribe("disp/%s/up/announce" % device)
    said = dict(boardident.announced(boardident.listen(connection, boardident.RETAINED_SECONDS))).get(device, {})
    ident = device if boardident.IDENT_RE.fullmatch(device) else str(said.get("ident"))
    ident = ident if boardident.IDENT_RE.fullmatch(ident) else None   # it goes into a command somebody runs
    return ident, (said.get("account") if device == ident else None)   # an account's own namespace proves no binding


def dial_as_holder(device, connection, own):
    """(account, password, why): a lab build for a board logged in as another lab account dials as that one. `account`
    is None when this lab's own account does; `why` is the one-line stop when its password is not here. @req DEV-55"""
    holder = board_standing(device, connection)[1] if own else None
    if not holder or holder == own or not holder.startswith("lab-"):
        return None, None, None
    password = account_password(holder)
    if password:
        return holder, password, None
    return None, None, ("refused: the board is logged in as %s and this image must dial as it, but this lab has no password "
                        "for it. Put it in the file %s in $OTAFLASH_ACCOUNT_DIR (default ~/.config/otaflash/accounts) "
                        "from that account's credentials, or push from lab %s, whose shell holds it."
                        % (holder, holder, holder[4:]))


def namespace_writable(server, lab_dial, ident):
    """True when this lab's account can publish under disp/<ident>/up/, seen by the server connection. Writes nothing retained."""
    topic = "disp/%s/up/bindcheck" % ident
    token = os.urandom(4).hex()
    server.subscribe(topic)
    server.pump(0.5)
    probe = lab_dial()
    try:
        for _ in range(BIND_PROBE_SECONDS):
            probe.publish(topic, token.encode(), qos=0)
            if any(seen == (topic, token) for seen in server.pump(1.0)):
                return True
    finally:
        probe.close()
    return False


def bind_refusal(account, ident, holder, own, writable):
    """Why an image dialing as `account` would be silent on the board, or None. `holder` is the account the board is
    logged in as on disp/<ident>/; only this lab's `own` credential can ask the broker, through `writable()`. @req DEV-55"""
    if not ident:
        return ("refused: this image dials as %s and the board names no ident id, so its binding cannot be checked. "
                "Name the board by its ident id." % account)
    if account == holder or (account == own and writable()):
        return None
    bind = "bind ident %s to account %s on the broker" % (ident, account)
    if holder and holder != "admin":
        return ("refused: this image dials as %s, but the board is logged in as %s, which holds disp/%s/. An ident has "
                "one account, so the board would stay silent on the broker and roll back after about 10 min. Bytes keep "
                "the account they were built for: push an image that dials as %s, or build one with this tool, which "
                "builds as the board's account." % (account, holder, ident, holder))
    elsewhere = "" if account == own else ", then push from lab %s, whose credential can show the binding" % account[4:]
    return ("refused: this image dials as %s, and nothing shows that %s may use disp/%s/, so the board would be silent "
            "on the broker. First %s%s." % (account, account, ident, bind, elsewhere))


def board_bind_refusal(device, connection, blob, built, own, lab_dial):
    """bind_refusal() for each lab account in the bytes; `own` is the account this run builds as. @req DEV-55"""
    accounts = image_accounts(blob)
    if not accounts:   # a fresh lab build that names none would mean the scan no longer finds what the build leaves
        return ("refused: this lab builds as %s, but the bytes just built name no lab account, so the binding cannot "
                "be checked." % own) if built and own else None
    if built and own and accounts != [own]:
        return "refused: the build dials as %s, not %s as asked; remove its build directory and push again." % (
            " and ".join(accounts), own)
    ident, holder = board_standing(device, connection)
    for account in accounts:
        why = bind_refusal(account, ident, holder, own, lambda: namespace_writable(connection, lab_dial, ident))
        if why:
            return why
    return None


def confirm_refusal(blob, built, health, account, signer):
    """Why this lab build could not leave probation on this board, or None: a signed one without the dev manifest
    signer's public key never verifies the manifest. `signer()` is that key's DER, read from the site. @req DEV-58"""
    if not built or not account or not imagefacts.image_key(blob) or (health or {}).get("ch", "dev") != "dev":
        return None
    if signer() not in blob:
        return ("refused: this image does not embed the dev manifest's signing key, so the board could not verify "
                "the manifest, never confirm and roll back. plugc embeds it in a lab build signed with the lab's "
                "dev key; check that build's log for the line naming the manifest's signer.")
    return None


def lab_refusal(device, connection, built, health, dialed=None):
    """A callable (path, blob) -> why this image would not speak or confirm on the board, or None; a check that cannot
    run refuses."""
    def ask(path, blob):
        uri = urlparse(os.environ.get("PANEL_MQTT_URI", ""))

        def lab_dial():
            return Conn(uri.hostname, uri.port or 8883, env("PANEL_MQTT_USER"), env("PANEL_MQTT_PASS"),   # mqttid: ok the lab's own account
                        "otaflash-bind-%d" % (os.getpid() % 100000), env("PANEL_MQTT_CA"), os.environ.get("PANEL_MQTT_CN"))

        own = dialed or lab_account()
        try:
            return (board_bind_refusal(device, connection, blob, built, own, lab_dial)
                    or confirm_refusal(blob, built, health, own, lambda: ota_signature.manifest_signer(
                        ota_signature.FIRMWARE_ORIGIN + ota_signature.DEV_MANIFEST)[0]))
        except (OSError, ValueError) as unreachable:
            return "refused: could not check that this image can speak and confirm (%s), so it is not pushed." % unreachable
    return ask


def image_to_push(health, path, built, also=None):
    """(path, bytes, None) for the image this board takes, or (.., .., why not); `also(path, blob)` may name another."""
    path, why = pick_variant(health, path)
    if why:
        return path, b"", why
    blob = path.read_bytes()
    return path, blob, image_refusal(path, blob, built) or (also and also(path, blob))


def image_refusal(path, blob, built):
    """Why these bytes are not the ones just built, or None."""
    version = describe(blob)["version"]
    if built and version != built:
        return ("%s carries version %s but the build reported %s — refusing "
                "to push an image that is not the one just built."
                % (path, version, built))
    return None


def resolve_set(target, ids):
    """Every plugin `ids` would actually compose into, and the set id - the
    dependencies plugc pulls in included, and without building anything.

    Imported rather than run and scraped. compose() shells out because what it
    wants is plugc's *build*, and BUILT_RE is the price of that; the guard
    wants plugc's answer, and a second output contract to keep in step would
    buy nothing. (None, None) means plugc refused, which is "what this push
    contains is unknown" and not "it removes nothing".
    """
    # Put plugin/ on the path only for as long as the import needs it, and
    # only if it is not already there. Left in place it accumulates a copy per
    # call and quietly reorders import resolution for everything after, which
    # makes a later failure depend on what ran before it.
    here = str(ROOT / "plugin")
    borrowed = here not in sys.path
    if borrowed:
        sys.path.insert(0, here)
    try:
        import plugc
        res = plugc.resolve_for_target([i for i in ids if i], target)
        return (sorted(p["id"] for p in res["plugins"].values()),
                plugc.set_id(res, target))
    except Exception as e:
        print("  note: plugc could not resolve that set: %s" % e, flush=True)
        return None, None
    finally:
        if borrowed and here in sys.path:
            sys.path.remove(here)


FLOOR = ROOT / "plugin" / "flashable.json"
FLOOR_NAME = "plugin/flashable.json"   # what a message says; FLOOR is where


def flashable_floor():
    """The minimum flashable set, as plugin/flashable.json declares it.

    Read rather than written down here. The floor is a product rule - what an
    image must contain to be installable on a board nobody can touch - and a
    rule of that kind living in a constant inside the one program that
    enforces it is how it goes stale without anyone noticing. plugin/
    targets.json makes the same argument about partition geometry.

    None means the declaration could not be read, which is not "no floor": a
    floor nothing could check is a check that did not happen, and set_verdict
    refuses on it.
    """
    try:
        bridge = json.loads(FLOOR.read_text())["min_flashable_set"]["bridge"]
        declares = bridge["declares"]
        all_of = [c for c in bridge["all_of"] if c]
        any_of = [c for c in bridge["any_of"] if c]
    except (OSError, ValueError, KeyError, TypeError):
        return None
    if not declares and not all_of and not any_of:
        return None
    return {"declares": declares, "all_of": all_of, "any_of": any_of,
            "why": bridge.get("why", "")}


def manifest(pid):
    """A plugin's own manifest, or None if this tree does not have it."""
    try:
        return json.loads((ROOT / "plugin" / "plugins" / pid
                           / "plugin.json").read_text())
    except (OSError, ValueError):
        return None


def bridges(ids, floor):
    """Which of `ids` satisfy the floor on their own, per their manifests.

    Both halves, because each covers the other's weakness. The declared role
    (`reachability`) is what separates a plugin that answers verbs on the
    control channel from one that carries the channel off the board -
    cap-contract, net-agent and net-scan require exactly what mqtt-link
    requires and none of them is a way back to a board, so capabilities alone
    would pass an image that strands one. The capability requirements are what
    the composer actually enforces, so a manifest that claims the role while
    asking for no transport does not get to satisfy the floor on the strength
    of its own say-so.

    No plugin id appears here or in flashable.json: this asks the manifests.
    """
    if not floor:
        return []
    out = []
    for pid in ids:
        man = manifest(pid)
        if man is None:
            continue
        if floor["declares"] and man.get("reachability") != floor["declares"]:
            continue
        caps = {r.get("cap") for r in man.get("requires", [])}
        if (set(floor["all_of"]) <= caps
                and (not floor["any_of"] or caps & set(floor["any_of"]))):
            out.append(pid)
    return out


def known_bridges(floor):
    """Every plugin in this tree that would satisfy the floor, for the
    refusal to name - a rule is only actionable if it says what satisfies it."""
    try:
        ids = sorted(d.name for d in (ROOT / "plugin" / "plugins").iterdir()
                     if (d / "plugin.json").is_file())
    except OSError:
        return []
    return bridges(ids, floor)


def set_verdict(running, running_set, pushed, pushed_set, floor):
    """May this image be installed on a board nobody can touch? @req DEV-14

    The rule is a floor and not a comparison. "Do not remove what the board
    happens to be running today" would be a rule about the board rather than
    about the image: it blocks a legitimate slimming and it never states the
    property that matters, which is that **an installed image leaves the board
    reachable and flashable again**. That property is absolute, so this asks
    it of the image: does the set carry a plugin that bridges the control
    channel onto a network, as plugin/flashable.json declares the floor to be.
    Above the floor, dropping a plugin is a product decision and passes - said
    out loud, because it is still worth seeing.

    Two things this cannot check are refusals rather than assumptions. If the
    board did not answer, this is talking to something whose state it does not
    know, and the confirmation step at the end cannot work either. If the
    bytes were not composed here, they say which set they are and not what is
    in it. Neither is permission to guess, and both take the same override.

    `running` is the plugin ids the board answered with, or None; `pushed`
    likewise for the image about to go out; `floor` is flashable_floor(), or
    None when the declaration could not be read - which is itself a refusal,
    because a floor nothing could check is a check that did not happen.

    Returns (ok, [lines]) and prints nothing, so tools/test_otaflash.py can
    take every branch of it without a broker.
    """
    if running_set and pushed_set and running_set == pushed_set:
        return True, ["this is the set the board already runs (%s), so it "
                      "stands wherever the board already stands." % running_set]
    if running is None:
        return False, [
            "the board did not say what it is running, so there is nothing "
            "here that knows the state of the thing being flashed.",
            "An unknown board is not permission to guess - one answering "
            "nothing now may be a board that is already half way to lost, and "
            "the confirmation this ends with cannot work either.",
            "Read it first - `otaflash.py <id> --watch 70` says whether it is "
            "alive - or name the whole set you mean it to end up with.",
        ]
    if pushed is None:
        return False, [
            "what this image contains cannot be read from here (its set id is "
            "%s, and the board runs %s), so whether it meets the minimum "
            "flashable set is unknown."
            % (pushed_set or "unknown", running_set or "?"),
            "Compose the set instead of pushing bytes - `otaflash.py <id> %s` "
            "- and this can check it." % " ".join(running),
        ]
    if not floor:
        return False, [
            "the minimum flashable set could not be read from %s, so nothing "
            "checked this image." % FLOOR_NAME,
            "A floor nothing can check is a check that did not happen. Fix "
            "the declaration rather than pushing past it.",
        ]
    need = []
    if floor["declares"]:
        need.append("declaring reachability %s" % floor["declares"])
    if floor["all_of"]:
        need.append("requiring " + ", ".join(floor["all_of"]))
    if floor["any_of"]:
        need.append("one of " + ", ".join(floor["any_of"]))
    need = " and ".join(need)
    keeps = bridges(pushed, floor)
    if not keeps:
        cands = [c for c in known_bridges(floor) if c not in pushed]
        return False, [
            "this image does not meet the minimum flashable set: nothing in "
            "%s bridges the control channel onto a network."
            % (" ".join(pushed) or "an empty set"),
            "%s declares the floor: one plugin %s. %s"
            % (FLOOR_NAME, need, floor["why"].split(". ")[0] + "."),
            "Install it and the board has no health topic, no log and no OTA "
            "receiver: no remote way to see it, talk to it or flash it again, "
            "and recovery is a power cycle, by hand, at the board.",
            "Plugins in this tree that meet it: %s. Add one - `otaflash.py "
            "<id> %s %s`."
            % (", ".join(cands) or "none", " ".join(pushed),
               cands[0] if cands else "<a bridge plugin>"),
        ]
    lines = ["meets the minimum flashable set: %s keeps the control channel "
             "on the network." % ", ".join(keeps)]
    dropped = sorted(set(running) - set(pushed))
    added = sorted(set(pushed) - set(running))
    if dropped:
        # Above the floor this is a product decision, not a hazard - but it is
        # a decision somebody may be making by accident, so it is said out
        # loud rather than passed over in silence.
        lines.append("dropping %s, which the board runs and this image does "
                     "not carry. Above the floor that is a choice, not a "
                     "hazard." % ", ".join(dropped))
    if added:
        lines.append("adding %s." % ", ".join(added))
    return True, lines


def report_verdict(ok, lines, override):
    """Print the set check and say whether the push may go on. @req DEV-14"""
    if ok:
        for line in lines:
            print("set check: %s" % line, flush=True)
        return True
    if not override:
        print("otaflash: %s" % lines[0], flush=True)
        rest = lines[1:]
    else:
        # The override is not a way to skip the check, it is a way to accept its
        # answer: the answer is printed either way, and printed before a byte
        # goes out rather than into the log somebody reads afterwards.
        print("otaflash: %s - proceeding. What is being given up:" % OVERRIDE,
              flush=True)
        rest = lines
    for line in rest:
        print("  %s" % line, flush=True)
    if not override:
        print("  %s pushes it anyway, for a board you can reach with your "
              "hands." % OVERRIDE, flush=True)
    return override


def identity_gate(name):
    """(namespace, refusal or None) for `name`: tools/boardident.py's gate. @req DEV-35"""
    import boardident
    return boardident.gate(name)


def resolve_device(a):
    """A push or an approval reaches every board on a namespace: exit 2, said, while more than one answers; else
    `a.device` becomes the namespace the name resolves to. Reading and withdrawing are not gated. @req DEV-35"""
    if a.watch is not None or a.revoke or a.abort:
        return
    ns, why = identity_gate(a.device)
    if why:
        print("otaflash: %s - nothing sent" % why, flush=True)
        raise SystemExit(2)
    if ns != a.device:
        print("otaflash: %s answers on disp/%s/" % (a.device, ns), flush=True)
        a.device = ns


def main(held):
    ap = argparse.ArgumentParser(
        description="Flash a development board over the debug broker in one "
                    "command (DEV-14). PROD-BLOCKER: plaintext transport, "
                    "bench boards only; a board that checks signatures gets "
                    "only images signed with PANEL_OTA_KEY. A push exits 0 when "
                    "health names the image sent by its ELF digest (`build`), or "
                    "for an image that reports none by version and uptime. A "
                    "lab build dials as the account the board is logged in as "
                    "(password: file in $OTAFLASH_ACCOUNT_DIR); --image bytes "
                    "for another account are refused.",
        epilog="Credentials: MQTT_HOST, MQTT_PORT, MQTT_USERNAME, "
               "MQTT_PASSWORD, and a lab's PANEL_MQTT_* to test its own "
               "binding. Nothing is read from anywhere else, and no "
               "credential is printed - status and progress are.")
    ap.add_argument("device", help="the board's ident id, or a name that "
                                   "tools/boardident.py resolves")
    ap.add_argument("ids", nargs="*", metavar="plugin",
                    help="the plugin set to compose. The default is the set "
                         "the board is already running, which is the only "
                         "default that cannot take a plugin off it; if the "
                         "board does not say, $SIM_SET or launcher alone, and "
                         "then the set check below has nothing to compare and "
                         "refuses")
    ap.add_argument("--image", metavar="BIN",
                    help="push this app binary instead of building one")
    ap.add_argument("--target", metavar="CHIP",
                    help="compose for this chip instead of asking the board")
    ap.add_argument("--name", metavar="DIR",
                    help="the set directory under panel/sets/<target>/ "
                         "(default: the sorted plugin ids, which is what "
                         "espsim uses, so a booted lab is flashed out of the "
                         "build tree it already has)")
    ap.add_argument("--chunk", type=int, default=2048,
                    help="payload bytes per message, before the 4-byte "
                         "offset prefix (default 2048)")
    ap.add_argument("--window", type=int, default=65536,
                    help="bytes allowed to be in flight beyond the last "
                         "offset the board reported (default 65536). The "
                         "broker's PUBACK is not the board's, so this is the "
                         "only thing stopping a push outrunning the flash "
                         "and overflowing the broker's queue")
    ap.add_argument("--timeout", type=float, default=60.0,
                    help="seconds to wait for one acknowledgement (60)")
    ap.add_argument("--health-wait", type=float, default=10.0,
                    help="seconds to wait for the board's retained health "
                         "before giving up on asking it anything (10)")
    ap.add_argument("--confirm-timeout", type=float, default=180.0,
                    help="seconds to wait for the board to come back and say "
                         "what it is running (180). mqtt-link publishes "
                         "health every MQTT_LINK_HEALTH_S, 60 by default, so "
                         "this is mostly spent waiting for that tick")
    ap.add_argument("--no-confirm", action="store_true",
                    help="exit 0 once the board says it installed, without "
                         "waiting to see it come back. Say so deliberately: "
                         "an image that installs and does not boot is exactly "
                         "what the confirmation is for")
    ap.add_argument("--dry-run", action="store_true",
                    help="stop after the set check: say what would be "
                         "composed and pushed, build nothing, send nothing")
    ap.add_argument("--pluglist-wait", type=float, default=15.0,
                    help="seconds to wait for the board's PLUGLIST answer, "
                         "which is what says this push is not taking a plugin "
                         "away from it (15)")
    ap.add_argument(OVERRIDE, dest="override", action="store_true",
                    help="push a set that drops plugins the board is running, "
                         "or one whose effect cannot be worked out, anyway. "
                         "What is lost is printed before anything is sent. "
                         "Named at length on purpose: it is the option whose "
                         "worst case is somebody walking to the board")
    approval = ap.add_mutually_exclusive_group()
    approval.add_argument("--approve", action="store_true",
                          help="enrol this board as a deployment target and exit. "
                               "The board stores it in NVS, so it holds across "
                               "reboots and across updates; a board that has never "
                               "been approved refuses every push")
    approval.add_argument("--revoke", action="store_true",
                          help="take that approval back and exit. Takes effect at "
                               "once, including on a push already in flight")
    ap.add_argument("--abort", action="store_true",
                    help="tell the board to drop a transfer, and exit")
    chain = ap.add_mutually_exclusive_group()
    chain.add_argument("--chain-url", metavar="URL",
                       help="order a chain-loading board's loader to fetch the image from URL (OTA-11)")
    chain.add_argument("--chain-topic", action="store_true",
                       help="leave the image retained on dn/fw/<n> and order the loader to fetch it; dev images only (OTA-13)")
    ap.add_argument("--loader-url", metavar="URL",
                    help="install the chain loader from URL into the loader slot first (LOADER, OTA-15); "
                         "alone, only that; with --chain-url, only when up/device says the slot holds something else")
    ap.add_argument("--loader-image", metavar="BIN", help="the loader's bytes at --loader-url")
    ap.add_argument("--chain-chunk", type=int, default=16384,
                    help="bytes per retained chunk for --chain-topic (default 16384)")
    ap.add_argument("--watch", type=float, metavar="SECONDS",
                    help="just read the board's up/ota and up/health, and exit")
    a = ap.parse_args()
    chain_args(ap, a)
    window_refusal(ap, a)

    resolve_device(a)

    host, port = env("MQTT_HOST"), int(os.environ.get("MQTT_PORT", "1883"))
    user, pw = env("MQTT_USERNAME"), env("MQTT_PASSWORD")
    dn = "disp/%s/dn/ota" % a.device
    up = "disp/%s/up/ota" % a.device
    health = "disp/%s/up/health" % a.device
    # The control channel, for one question: which plugins are in the image
    # this board is running. It is the same channel `mcp/` and the harness
    # drive, and PLUGLIST changes nothing on the board.
    dn_ctrl = "disp/%s/dn/ctrl" % a.device
    up_ctrl = "disp/%s/up/ctrl" % a.device
    up_device = "disp/%s/up/device" % a.device   # retained: what the loader slot holds (OTA-15)
    up_log = "disp/%s/up/log" % a.device

    def dial():
        # Stored before subscribing, so a subscribe that raises still gets closed.
        c = held["c"] = Conn(host, port, user, pw, "otaflash-%d" % (os.getpid() % 100000))
        c.subscribe(up, health, up_ctrl, up_device, up_log)
        return c

    c = dial()
    # Never the account: it is half of a credential, and this line lands in CI logs and pasted terminals.
    print("connected %s:%d" % (host, port), flush=True)

    seen = {"health": None, "lines": [], "stop": None, "at": 0, "ctrl": [], "device": None, "loader": [],
            "receive_only": False}

    def sink(msg):
        topic, payload = msg
        if topic == health:
            try:
                seen["health"] = json.loads(payload)
            except ValueError:
                pass
            return
        if topic in (up_device, up_log):
            keep_loader_news(seen, topic == up_device, payload)
            return
        if topic == up_ctrl:
            # Collected, not printed: "  <- " means the push channel, and a
            # PLUGLIST answer scrolling through it would read as the board
            # saying something about the transfer. The summary is printed.
            seen["ctrl"].extend(payload.splitlines())
            return
        if topic != up:
            return   # the bind check's announce can carry an install claim: never printed
        print("  <- %s" % payload, flush=True)
        seen["lines"].append(payload)
        m = AT_RE.match(payload)
        if m:
            seen["at"] = int(m.group(1))
        if payload.startswith("refused") or payload.startswith("aborted"):
            seen["stop"] = payload
        if payload.startswith("receive-only:"):
            seen["receive_only"], seen["stop"] = True, seen["stop"] or payload

    def drain(seconds):
        end = time.time() + seconds
        while time.time() < end:
            for m in c.pump(0.5):
                sink(m)

    if a.watch is not None:
        drain(a.watch)
        if seen["health"]:
            print("health: %s" % json.dumps(seen["health"]), flush=True)
        return 0

    if a.approve or a.revoke:
        return grant(a, c, dn, up, seen, drain, sink)

    if a.abort:
        c.publish(dn + "/end", b"abort", wait=a.timeout, sink=sink)
        drain(3)
        return 0

    # 1. Ask the board what it is. The health topic is retained, so this is
    #    one round trip and not a wait for the next tick — unless the board
    #    has never published one, which is what the timeout is for.
    drain(a.health_wait)
    if a.loader_only:
        return install_loader(a, c, seen, drain, sink, dn_ctrl)
    before = seen["health"]
    target = a.target
    if before:
        say_board(before)
        target = target or before.get("target") or None
    if not target:
        print("otaflash: the board did not say which chip it is — no "
              "retained %s, or one published by an image older than the "
              "version/target fields. Pass --target." % health, flush=True)
        return 2
    if a.target and before and before.get("target") \
            and a.target != before.get("target"):
        print("otaflash: --target %s but the board says it is %s. Refusing "
              "rather than composing for a chip this is not."
              % (a.target, before["target"]), flush=True)
        return 2

    # 1b. Ask it what it is running, before composing anything. @req DEV-14
    #
    #     The retained health already carries the set id, which is enough to
    #     say "same set" - but not enough to say what a *different* set takes
    #     away, and a refusal that cannot name what is lost gets overridden
    #     blindly. Only the board's own PLUGLIST names the plugins. It is also
    #     the one read here a dead board cannot fake: health is retained, so
    #     the broker keeps answering with it long after the board stopped.
    def ask_running():
        if not c.publish(dn_ctrl, b"PLUGLIST", wait=a.timeout, sink=sink):
            return None, None
        end = time.time() + a.pluglist_wait
        while time.time() < end:
            drain(0.5)
            ids, sid = parse_pluglist(seen["ctrl"])
            if ids is not None:
                return ids, sid
        return None, None

    floor = flashable_floor()
    if floor:
        print("minimum flashable set: one plugin declaring reachability "
              "%s and requiring %s" % (floor["declares"],
                                       ", ".join(floor["all_of"])
                                       + (" and one of "
                                          + ", ".join(floor["any_of"])
                                          if floor["any_of"] else "")),
              flush=True)

    running, running_set = ask_running()
    if running:
        print("board runs: %s (set %s)" % (" ".join(running), running_set),
              flush=True)
    else:
        print("board did not answer PLUGLIST within %.0f s - what it is "
              "running is unknown to this push." % a.pluglist_wait, flush=True)

    # 2. Build, unless there is already an image to send.
    dialed = None
    if a.image:
        path, built = Path(a.image), None
    else:
        if a.ids:
            ids = [i for i in a.ids if i]
        elif running:
            # A bare `launcher` default once pushed an image below the floor at a remote-only board. @req DEV-14
            ids = list(running)
            print("no plugins named: composing the set the board runs, %s"
                  % " ".join(ids), flush=True)
        else:
            ids = [i for i in (os.environ.get("SIM_SET", "").split()
                               or ["launcher"]) if i]
        pushed, pushed_set = resolve_set(target, ids)
        ok, why = set_verdict(running, running_set, pushed, pushed_set, floor)
        if not report_verdict(ok, why, a.override):
            return 2
        if a.dry_run:
            print("dry run: would compose %s (set %s) for %s and push it to "
                  "%s. Nothing was built and nothing was sent."
                  % (" ".join(ids), pushed_set or "?", target, a.device),
                  flush=True)
            return 0
        dialed, password, why = dial_as_holder(a.device, c, lab_account())
        if why:
            print("otaflash: " + why, flush=True)
            return 2
        # A build outlasts the 60 s keepalive and nothing pings during it (#260).
        c.close()
        path, built = compose(target, ids, a.name, before, dialed, password)
        c = dial()

    path, blob, why = image_to_push(before, path, built, lab_refusal(a.device, c, built, before, dialed))
    if why:
        print("otaflash: " + why, flush=True)
        return 2
    info = describe(blob)
    built = info["version"]
    if info["target"] != target:
        print("otaflash: the image is for %s and the board is %s."
              % (info["target"], target), flush=True)
        return 2

    if a.image:
        # An image this did not compose says what set it is in its own
        # version and says nothing about which plugins that set holds, so the
        # floor cannot be checked against it: the set the board runs clears
        # the floor by observation, and any other set is unknown rather than
        # assumed to clear it.
        ok, why = set_verdict(running, running_set, None,
                              set_of_version(info["version"]), floor)
        if not report_verdict(ok, why, a.override):
            return 2
    if a.dry_run:
        print("dry run: would push %s (%s, set %s) to %s. Nothing was sent."
              % (path, built, set_of_version(built) or "?", a.device),
              flush=True)
        return 0

    digest = hashlib.sha256(blob).hexdigest()
    print("pushing %s: %d bytes, %s %s, target %s"
          % (path, len(blob), info["project"], built, target), flush=True)
    print("  sha256 %s, build %s" % (digest, info["elf_sha256"][:9]), flush=True)
    if before and before.get("version") == built:
        print("  note: the board already reports this version. It will still "
              "be installed; the version will not tell the two apart.", flush=True)

    if a.chain_mode:
        return loader_then_chain(a, c, blob, digest, built, before, seen, drain, sink, dn_ctrl)

    # 3. The push. A board whose apps hold the RAM a transfer needs can lose it, restart with no app started and say
    #    `receive-only:`; it gets the push once more. @req OTA-23
    def push_once():
        if seen["receive_only"]:   # a line from before this begin is not about this push
            seen.update(stop=None, receive_only=False)
        header = {"size": len(blob), "sha256": digest,
                  "target": target, "version": built}
        if not c.publish(dn + "/begin", json.dumps(header).encode(),
                         wait=a.timeout, sink=sink):
            print("otaflash: the board never acknowledged the header. Is it "
                  "connected, was it built with PANEL_MQTT_OTA, and has it been "
                  "--approve'd?", flush=True)
            return 2
        # It answers a begin it accepted and answers one it refused. Give it a
        # moment to say which before a megabyte goes out.
        for _ in range(25):
            drain(0.2)
            if seen["stop"] or any(line.startswith("begin:") for line in seen["lines"]):
                break
        if seen["stop"]:
            return 2

        sent, started = 0, time.time()
        for offset, wire in chunks(blob, a.chunk):
            # Wait for the board to catch up before adding to what the broker is
            # holding for it. Without this the push is bounded by the broker's
            # queue rather than by the flash, and crossing that queue loses
            # chunks silently.
            waited = time.time()
            while offset - seen["at"] > a.window and not seen["stop"]:
                drain(0.5)
                if time.time() - waited > a.timeout:
                    print("otaflash: the board has not reported past %d while %d "
                          "bytes are in flight — it stopped writing."
                          % (seen["at"], offset - seen["at"]), flush=True)
                    return 2
            if seen["stop"]:
                print("otaflash: refused at %d of %d bytes."
                      % (offset, len(blob)), flush=True)
                return 2
            if not c.publish(dn + "/data", wire, wait=a.timeout, sink=sink):
                print("otaflash: no acknowledgement for the chunk at %d — the "
                      "board stopped taking bytes." % offset, flush=True)
                return 2
            if seen["stop"]:
                print("otaflash: refused at %d of %d bytes."
                      % (offset, len(blob)), flush=True)
                return 2
            sent = offset + len(wire) - OFFSET.size

        # Everything is on the wire; the board may still be writing the tail.
        waited = time.time()
        while seen["at"] < len(blob) and not seen["stop"] \
                and time.time() - waited < a.timeout:
            drain(0.5)
        elapsed = max(time.time() - started, 1e-6)
        print("sent %d bytes in %.1f s (%.1f KB/s), board has %d, committing"
              % (sent, elapsed, sent / elapsed / 1024, seen["at"]), flush=True)
        c.publish(dn + "/end", b"commit", wait=a.timeout, sink=sink)

        installed = False
        end = time.time() + 30
        while time.time() < end and not installed and not seen["stop"]:
            drain(1.0)
            installed = any(line.startswith("installed") for line in seen["lines"])
        if seen["stop"]:
            return 2
        if not installed:
            print("otaflash: the board never said it installed. What it did say "
                  "is above, and %s carries the rest." % up, flush=True)
            return 2
        return 0

    status = push_once()
    if status and seen["receive_only"]:
        print("otaflash: the board lost the push and now receives with no app started; sending it again", flush=True)
        drain(3)   # refusals of the lost push's last chunks come first
        seen.update(stop=None, lines=[], at=0)
        status = push_once()
    if status:
        return status

    t_commit = time.time()
    if a.no_confirm:
        print("installed. Not waiting to see it come back (--no-confirm).",
              flush=True)
        return 0

    # 4. Come back and prove it. The board restarts, its broker session goes
    #    with it, and the next health message it publishes is the answer.
    print("installed — waiting up to %.0f s for it to come back on %s"
          % (a.confirm_timeout, built), flush=True)
    seen["health"] = None
    end = time.time() + a.confirm_timeout
    while time.time() < end:
        drain(1.0)
        verdict = settle(seen["health"], info, before, time.time() - t_commit) if seen["health"] else None
        if verdict is not None:
            return verdict
        seen["health"] = None
    print("otaflash: it said it installed and never came back on %s within "
          "%.0f s. Either it did not boot — in which case rollback returns it "
          "to what it was running, which costs a reboot and not the board — "
          "or nothing is publishing %s and there is nothing here to read."
          % (image_name(built, info["elf_sha256"][:9]), a.confirm_timeout, health), flush=True)
    return 3


def say_board(health):
    """The board's retained health in one line, and what its ota_push means for a push."""
    print("board says: version %s, target %s, ota_push %s, key %s, up %.0f s"
          % (health.get("version", "?"), health.get("target", "?"),
             health.get("ota_push", "?"), board_key(health, "none (checks no signature)"),
             (health.get("up_ms") or 0) / 1000.0), flush=True)
    if health.get("ota_push") == "unapproved":
        print("  note: this board is not an approved deployment target. "
              "It will refuse the push below; `--approve` enrols it.",
              flush=True)
    elif health.get("ota_push") == "absent":
        print("  note: this board's image carries no push receiver "
              "(built without PANEL_MQTT_OTA). Nothing here can flash "
              "it; it needs a development build over a cable first.",
              flush=True)


def keep_loader_news(seen, is_device, payload):
    """up/device as JSON, and up/log's `loader install` lines, printed. @req OTA-15"""
    if is_device:
        try:
            seen["device"] = json.loads(payload)
        except ValueError:
            pass
    elif "loader install" in payload:
        print("  <- %s" % payload, flush=True)
        seen["loader"].append(payload)


def window_refusal(parser, arguments):
    """Exit 2 for a window the board's reports cannot move: it reports every REPORT_EVERY bytes. @req DEV-55"""
    if arguments.window < REPORT_EVERY + arguments.chunk:
        parser.error("--window %d is under %d, the board's report interval plus one chunk: the push would wait for a report "
                 "that cannot come" % (arguments.window, REPORT_EVERY + arguments.chunk))


def chain_args(ap, a):
    """a.chain_mode, and a url refused without the image it names. @req OTA-11 @req OTA-15"""
    a.chain_mode = bool(a.chain_url or a.chain_topic)
    if a.chain_url and not a.image:
        ap.error("--chain-url needs --image: the bytes at the url, whose size, sha256 and version the order names")
    if bool(a.loader_url) != bool(a.loader_image):
        ap.error("--loader-url and --loader-image go together: the order names the size, sha256 and version of the bytes")
    a.loader_only = bool(a.loader_url) and not a.chain_mode


def loader_verdict(device, have_loader_url):
    """Before a CHAIN: "" (go on), "install" (LOADER first), or why not. @req OTA-15"""
    held = (device or {}).get("loader")
    if held in (None, "chainload"):
        return ""          # no up/device, or no chain table, says nothing: the board's own CHAIN refusal does
    if have_loader_url:
        return "install"
    return ("the board's loader slot holds %s, not the loader, and CHAIN would refuse: "
            "add --loader-url URL --loader-image chainload.bin" % held)


def loader_then_chain(arguments, connection, blob, digest, built, before, seen, drain, sink, control_topic):
    """The chain order, after LOADER where up/device says the loader slot lacks the loader. @req OTA-15"""
    verdict = loader_verdict(seen["device"], bool(arguments.loader_url))
    if verdict == "install" and install_loader(arguments, connection, seen, drain, sink, control_topic) == 0:
        verdict = ""
    if verdict:
        print("otaflash: %s" % ("the loader did not install" if verdict == "install" else verdict), flush=True)
        return 2
    return chain_order(arguments, connection, blob, digest, built, before, seen, drain, sink, control_topic)


def install_loader(arguments, connection, seen, drain, sink, control_topic):
    """LOADER, then up/device naming the loader at its version, or the board's failure line. @req OTA-15"""
    blob = Path(arguments.loader_image).read_bytes()
    info = describe(blob)
    if info["project"] != "chainload":
        print("otaflash: %s is %s, not the chain loader" % (arguments.loader_image, info["project"]), flush=True)
        return 2
    order = "src=url url=%s size=%d sha256=%s version=%s board=%s" % (
        arguments.loader_url, len(blob), hashlib.sha256(blob).hexdigest(), info["version"], arguments.device)
    print("installing the loader: LOADER %s" % order, flush=True)
    seen["ctrl"], seen["loader"] = [], []
    if not connection.publish(control_topic, ("LOADER " + order).encode(), wait=arguments.timeout, sink=sink):
        return 2
    said = loader_reply(seen, drain)
    if not said.startswith("@@LOADER"):
        print("otaflash: %s" % (said or "no answer to LOADER within 20 s"), flush=True)
        return 2
    return loader_landed(arguments, seen, drain, info["version"])


def loader_reply(seen, drain):
    """The board's @@LOADER or @@ERR LOADER within 20 s; "" for none."""
    end = time.time() + 20
    while time.time() < end:
        drain(0.5)
        said = [line for line in seen["ctrl"] if line.startswith(("@@LOADER", "@@ERR LOADER"))]
        if said:
            return said[0]
    return ""


def loader_landed(arguments, seen, drain, version):
    """0 once up/device names the loader at `version`; 2 on the board's failure line; 3 on the deadline."""
    seen["device"] = None
    end = time.time() + arguments.confirm_timeout
    while time.time() < end:
        drain(1.0)
        device = seen["device"] or {}
        if device.get("loader") == "chainload" and device.get("loader_version") == version:
            print("loader installed: %s" % version, flush=True)
            return 0
        if any("loader install failed" in line for line in seen["loader"]):
            return 2
    print("otaflash: up/device did not name the loader %s within %.0f s" % (version, arguments.confirm_timeout),
          flush=True)
    return 3


def grant(a, c, dn, up, seen, drain, sink):
    """--approve / --revoke: the verb, then the board's own answer on up/ota."""
    # An approve carries the board's own id and a revoke carries nothing.
    # The asymmetry is the receiver's and the reason is there: approve
    # grants and has to be exact, revoke withdraws and has to be hard to
    # fail. See panel/main/panel_ota_mqtt.c, do_approve().
    verb, body, want = (("approve", a.device.encode(), "approved:")
                        if a.approve else ("revoke", b"", "revoked:"))
    if not c.publish(dn + "/" + verb, body, wait=a.timeout, sink=sink):
        print("otaflash: the broker never acknowledged the %s. Are the "
              "credentials the ones that may write disp/+/dn/#?" % verb,
              flush=True)
        return 2
    # The board answers on up/ota either way, and the answer is the whole
    # result: exiting 0 on a publish that reached the broker would say
    # nothing about whether a board was listening, which is exactly the
    # silence this path refuses to have anywhere else.
    end = time.time() + 15
    while time.time() < end:
        drain(0.5)
        if any(l.startswith(want) for l in seen["lines"]) or seen["stop"]:
            break
    if any(l.startswith(want) for l in seen["lines"]):
        return 0
    if seen["stop"]:
        return 2
    print("otaflash: no answer on %s within 15 s. Either nothing is "
          "listening on %s, or this image was built without "
          "PANEL_MQTT_OTA and carries no receiver to approve - "
          "`--watch 70` shows ota_push in its health." % (up, dn),
          flush=True)
    return 2


def leave_chunks(a, c, blob, fw, n, sink):
    """The image as n retained chunks, each a 4-byte offset then its bytes; False if the broker refused one."""
    print("leaving %d chunks of %d bytes retained on %s<n>" % (n, a.chain_chunk, fw), flush=True)
    for i in range(n):
        off = i * a.chain_chunk
        if not c.publish(fw + str(i), OFFSET.pack(off) + blob[off:off + a.chain_chunk],
                         wait=a.timeout, sink=sink, retain=True):
            print("otaflash: the broker did not take chunk %d" % i, flush=True)
            return False
    return True


CHAIN_TAKEN = ("@@CHAIN", "loader: order")


def order_reply(c, a, order, version, seen, drain, sink, dn_ctrl):
    """CHAIN <order> on dn/ctrl, then the app's @@CHAIN or @@ERR CHAIN, or the loader starting it (None: no answer)."""
    seen["ctrl"] = []
    earlier = len(seen["lines"])
    if not c.publish(dn_ctrl, ("CHAIN " + order).encode(), wait=a.timeout, sink=sink):
        return None
    end = time.time() + 20
    said = []
    while time.time() < end and not said:
        drain(0.5)
        # The app restarts 1.5 s after its reply, which may not leave first; the loader's own line counts too.
        said = [line for line in seen["ctrl"] if line.startswith(("@@CHAIN", "@@ERR CHAIN"))] \
            or [line for line in seen["lines"][earlier:] if line.startswith("loader: order") and line.endswith(" " + version)]
    return said[0] if said else None


def chain_order(a, c, blob, digest, built, before, seen, drain, sink, dn_ctrl):
    """Order a chain-loading board: (retained chunks, then) CHAIN, then wait for the new version. @req OTA-11"""
    fw = "disp/%s/dn/fw/" % a.device
    n = (len(blob) + a.chain_chunk - 1) // a.chain_chunk
    if a.chain_topic:
        if not leave_chunks(a, c, blob, fw, n, sink):
            return 2
        order = "src=topic size=%d sha256=%s chunk=%d version=%s" % (len(blob), digest, a.chain_chunk, built)
    else:
        order = "src=url url=%s size=%d sha256=%s version=%s" % (a.chain_url, len(blob), digest, built)
    order += " board=%s" % a.device
    print("ordering: CHAIN %s" % order, flush=True)
    said = order_reply(c, a, order, built, seen, drain, sink, dn_ctrl)
    if not (said or "").startswith(CHAIN_TAKEN):
        print("otaflash: %s" % (said or "no answer to CHAIN within 20 s - is the board on its control channel?"),
              flush=True)
        return 2
    print("  board: %s" % said, flush=True)
    t0 = time.time()
    seen["health"] = None
    sent = describe(blob)
    while time.time() < t0 + a.confirm_timeout:
        drain(1.0)
        h, seen["health"] = seen["health"], None
        if h and confirmed(h, sent, before, time.time() - t0):
            say_confirmed(h, "after %.0f s" % (time.time() - t0))
            for i in range(n if a.chain_topic else 0):
                c.publish(fw + str(i), b"", wait=a.timeout, sink=sink, retain=True)
            return 0
    print("otaflash: not back on %s within %.0f s. The loader's own lines are above (`loader: ...`); "
          "it keeps retrying, and a new CHAIN replaces its order." % (image_name(built, sent["elf_sha256"][:9]), a.confirm_timeout), flush=True)
    return 3


def cli():
    held = {}
    try:
        return main(held)
    finally:
        if held:
            held["c"].close()


if __name__ == "__main__":
    sys.exit(cli())
