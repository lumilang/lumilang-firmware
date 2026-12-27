#!/usr/bin/env python3
# @req DEV-14
# @req OTA-15
# @req DEV-55
"""
The arithmetic and the parsing inside tools/otaflash.py, asked without a
board, a broker or a network.

    python3 tools/test_otaflash.py

otaflash is a program whose failures are mostly invisible from either end.
A push that skips or repeats an offset produces a board that writes a
full-length image and then rejects a SHA-256 that never had a chance of
matching - after a megabyte, over a link that takes minutes. A header parsed
one field out sends a c3 image at an s3 and calls it a target match. A
`built` line that plugc no longer prints in the shape this reads makes the
tool push a path it made up. None of that shows up in a green flash of a
board that happened to be the right chip.

So the parts that are arithmetic and parsing and nothing else are pulled out
here: chunk offsets that cover every byte exactly once, the image header,
the two regexes this reads other programs' output with, and the confirmation
that decides whether a board came back on the image it was sent - including
a rollback to an image of the same version, which main() is run against with a
stand-in board and clock.

The last check is not arithmetic: it reads otaflash.py's own source and
asserts no print() in it can reach the broker credentials. That is here
because the promise is in the --help text, and a promise about output is
only worth what something checks it against. @req DEV-14
"""
import ast
import contextlib
import io
import json
import os
import re
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import boardident  # noqa: E402
import otaflash  # noqa: E402
from test_mksite import app_image  # noqa: E402

failures = []
for lab_variable in ("PANEL_MQTT_USER", "MQTT_LINK_BUILD_WINS"):   # a lab's shell sets them; a test that needs one sets its own
    os.environ.pop(lab_variable, None)


def check(what, ok, detail=""):
    print(("  ok   " if ok else "  FAIL ") + what)
    if not ok:
        failures.append("%s%s" % (what, (" [%s]" % detail) if detail else ""))


def refuses(what, fn, needle=""):
    """`fn` must raise SystemExit, and say something that names the reason."""
    try:
        fn()
    except SystemExit as e:
        said = str(e)
        check(what, needle.lower() in said.lower(), said[:120])
        return
    check(what, False, "it returned instead of refusing")


def image(version="1.2.3+abc.dev", project="panel", chip=0x0005, pad=0x400, digest="", reports_build=False):
    """An app image with a chip id, which test_mksite's fixture leaves zero.

    Reusing that fixture rather than writing a second one keeps one answer to
    "what does an ESP application image look like" in the tree; the chip id
    is the field otaflash reads and mksite does not.
    """
    b = bytearray(app_image(version=version, project=project, pad=pad))
    struct.pack_into("<H", b, 12, chip)
    b[0xB0:0xB0 + len(digest) // 2] = bytes.fromhex(digest)   # where esptool writes the ELF's SHA-256
    if reports_build:
        b[0x200:0x200 + len(otaflash.HEALTH_BUILD_FORMAT)] = otaflash.HEALTH_BUILD_FORMAT
    return bytes(b)


# ------------------------------------------------------- chunking and offsets

def test_chunks_cover_every_byte_exactly_once():
    blob = bytes(range(256)) * 7 + b"tail"          # 1796, not a round chunk
    size = 250
    pieces = list(otaflash.chunks(blob, size))

    check("the offsets start at 0 and step by the chunk size",
          [off for off, _ in pieces] == list(range(0, len(blob), size)),
          str([off for off, _ in pieces]))
    check("there is one chunk per chunk-sized piece, the last one short",
          len(pieces) == 8 and len(pieces[-1][1]) - 4 == len(blob) % size,
          "%d chunks, last payload %d" % (len(pieces), len(pieces[-1][1]) - 4))

    # What the board actually does with these: write each payload at the
    # offset in front of it. If that reassembly is not the original blob, the
    # SHA-256 in the header cannot match and the transfer was wasted.
    flash = bytearray(len(blob))
    seen = bytearray(len(blob))
    for _off, wire in pieces:
        at = struct.unpack("!I", wire[:4])[0]
        body = wire[4:]
        check_range = range(at, at + len(body))
        flash[at:at + len(body)] = body
        for i in check_range:
            seen[i] += 1
    check("the offset on the wire is the offset yielded, big-endian",
          all(struct.unpack("!I", w[:4])[0] == o for o, w in pieces))
    check("reassembling at those offsets gives the image back",
          bytes(flash) == blob)
    check("no byte is sent twice and none is skipped",
          set(seen) == {1}, "counts seen: %s" % sorted(set(seen)))
    check("the payloads add up to the image, prefixes excluded",
          sum(len(w) - 4 for _, w in pieces) == len(blob))


def test_chunks_edges():
    check("a chunk larger than the image is one chunk",
          [o for o, _ in otaflash.chunks(b"x" * 10, 4096)] == [0])
    check("an image that divides evenly has no empty last chunk",
          [o for o, _ in otaflash.chunks(b"x" * 12, 4)] == [0, 4, 8])
    check("a one-byte chunk is legal, if silly",
          len(list(otaflash.chunks(b"abc", 1))) == 3)
    refuses("--chunk 0 is refused rather than looping forever",
            lambda: list(otaflash.chunks(b"abc", 0)), "at least 1 byte")
    refuses("a negative chunk is refused too",
            lambda: list(otaflash.chunks(b"abc", -4096)), "at least 1 byte")


def test_the_window_arithmetic_is_bytes_in_flight():
    """The push holds `off - reported > window`. Stated here because the
    quantity is easy to write as the wrong one: it is the gap between what
    has been handed to the broker and what the board says it has written,
    not the total sent and not the chunk index."""
    window = 131072
    reported = 500000
    offs = [off for off, _ in otaflash.chunks(b"\0" * 700000, 4096)]
    blocked = [o for o in offs if o - reported > window]
    check("nothing before reported+window is held back",
          min(blocked) == 634880 and all(o > reported for o in blocked),
          "first held offset %d" % min(blocked))
    check("a board that has reported nothing still gets the first window out",
          len([o for o in offs if o - 0 <= window]) == 33,
          str(len([o for o in offs if o - 0 <= window])))


# ------------------------------------------------------ the wire encodings

def test_remaining_length_varint():
    """MQTT's remaining-length. Named in the review that asked for this file,
    and worth it: the encoding changes width at 128, 16384 and 2097152, and a
    push sends chunks whose packets straddle the first two of those. Get it
    wrong and the broker reads a length that is not the packet's, which is a
    connection that dies mid-transfer rather than an error anyone can read."""
    for n, want in ((0, b"\x00"), (1, b"\x01"), (127, b"\x7f"),
                    (128, b"\x80\x01"), (129, b"\x81\x01"),
                    (16383, b"\xff\x7f"), (16384, b"\x80\x80\x01"),
                    (2097151, b"\xff\xff\x7f"),
                    (2097152, b"\x80\x80\x80\x01")):
        check("remaining length %d encodes as %r" % (n, want),
              otaflash._rl(n) == want, repr(otaflash._rl(n)))

    def decode(b):
        n, m = 0, 1
        for i, byte in enumerate(b):
            n += (byte & 127) * m
            if not byte & 0x80:
                return n, i + 1
            m *= 128
        return None, None

    check("every width round-trips through a reader of the same varint",
          all(decode(otaflash._rl(n)) == (n, len(otaflash._rl(n)))
              for n in (0, 1, 127, 128, 8192, 16383, 16384, 100000,
                        2097151, 2097152, 4194304)))

    # The packet a default push actually sends: topic, packet id, the 4-byte
    # offset and a 4096-byte payload. Two varint bytes, and one byte off here
    # is a transfer that stops without saying why.
    body = (otaflash._s("disp/board-1/dn/ota/data") + b"\x00\x01"
            + otaflash.OFFSET.pack(0) + b"\0" * 4096)
    check("a full-size data packet's length is a two-byte varint",
          len(otaflash._rl(len(body))) == 2 and 128 <= len(body) < 16384,
          "%d bytes" % len(body))


def test_string_fields_are_length_prefixed():
    check("a string field is its big-endian length then its bytes",
          otaflash._s("ota") == b"\x00\x03ota", repr(otaflash._s("ota")))
    check("bytes are taken as they are, not re-encoded",
          otaflash._s(b"\xff\xfe") == b"\x00\x02\xff\xfe")
    check("a non-ASCII topic is length-prefixed in bytes, not characters",
          otaflash._s("caf\u00e9") == b"\x00\x05caf\xc3\xa9",
          repr(otaflash._s("caf\u00e9")))


# ------------------------------------------------------------ the image header

def test_describe_reads_the_header():
    d = otaflash.describe(image(version="0.4.1+9f3.dev", project="panel",
                                chip=0x0009))
    check("the target comes out of the chip id at offset 12",
          d["target"] == "esp32s3", d["target"])
    check("the version comes out of the app descriptor",
          d["version"] == "0.4.1+9f3.dev", d["version"])
    check("so does the project name", d["project"] == "panel", d["project"])
    check("a chip id nothing knows is reported as the number, not guessed",
          otaflash.describe(image(chip=0x7FFF))["target"] == "0x7fff",
          otaflash.describe(image(chip=0x7FFF))["target"])
    check("every chip in the table is a distinct name",
          len(set(otaflash.CHIPS.values())) == len(otaflash.CHIPS))


def test_describe_refuses_what_is_not_an_app_image():
    refuses("a file too short to hold a descriptor is refused",
            lambda: otaflash.describe(b"\xe9" + b"\0" * 32), "too short")
    bad_magic = bytearray(image())
    bad_magic[0] = 0x00
    refuses("a file that does not start 0xe9 is refused",
            lambda: otaflash.describe(bytes(bad_magic)),
            "not an ESP application image")
    no_desc = bytearray(image())
    struct.pack_into("<I", no_desc, otaflash.APP_DESC_AT, 0xDEADBEEF)
    refuses("a merged or padded flash image is refused, and says so",
            lambda: otaflash.describe(bytes(no_desc)),
            "no application descriptor")
    # The refusal is the point: a bootloader image starts 0xe9 too, so "it
    # looks like an image" is exactly the mistake the descriptor check exists
    # to catch before a megabyte of somebody's flash budget is spent on it.
    boot = bytearray(b"\0" * 0x400)
    boot[0] = 0xE9
    refuses("a bootloader image is not accepted as an app image",
            lambda: otaflash.describe(bytes(boot)),
            "no application descriptor")


# ------------------------------------------ what other programs print at this

def test_built_re_reads_plugcs_report_line():
    # plugin/plugc.py cmd_build():
    #   print(f"built {name} for {a.target}: {version}  {size} bytes  -> {out}")
    line = ("composing something first\n"
            "built launcher-clock for esp32c3: 0.4.1+2b7.dev  1202672 bytes"
            "  -> /home/x/panel/sets/esp32c3/launcher-clock/build/panel.bin\n")
    m = otaflash.BUILT_RE.search(line)
    check("the report line is matched at all", m is not None)
    if m:
        check("the target is read out of it", m.group(1) == "esp32c3",
              m.group(1))
        check("the version is read out of it",
              m.group(2) == "0.4.1+2b7.dev", m.group(2))
        check("the byte count is read out of it", m.group(3) == "1202672",
              m.group(3))
        check("the image path is the rest of the line",
              m.group(4).endswith("/launcher-clock/build/panel.bin"),
              m.group(4))
    check("a path containing spaces survives",
          otaflash.BUILT_RE.search(
              "built s for esp32c3: 1  2 bytes  -> /a b/c.bin").group(4)
          == "/a b/c.bin")
    check("the bundled line plugc also prints is not mistaken for it",
          otaflash.BUILT_RE.search(
              "bundled launcher: clock  99 bytes  -> /a/b.bin") is None)
    check("a line without the arrow is not matched, so a made-up path "
          "cannot be pushed",
          otaflash.BUILT_RE.search(
              "built s for esp32c3: 1  2 bytes\n") is None)


def test_at_re_reads_the_boards_progress():
    m = otaflash.AT_RE.match("45% (541662/1202672)")
    check("the board's progress line yields the byte it has reached",
          m is not None and int(m.group(1)) == 541662)
    check("0% is a real report and not a falsy one",
          otaflash.AT_RE.match("0% (0/1202672)").group(1) == "0")
    for other in ("installed 1202672 bytes", "refused: unapproved",
                  "begin: 1202672", "aborted: gap at 4096", "45%", ""):
        check("%r is not read as a progress report" % other,
              otaflash.AT_RE.match(other) is None)


# --------------------------------------------------------- did it come back

def test_confirmed_needs_the_version_and_sometimes_a_reboot():
    built = "0.4.1+2b7.dev"
    sent = otaflash.describe(image(version=built))
    was_other = {"version": "0.4.0+2b7.dev"}
    was_same = {"version": built}

    check("a board that came back on the built version, from another one, "
          "is confirmed",
          otaflash.confirmed({"version": built, "up_ms": 999999},
                             sent, was_other, 30) is True)
    check("a board still reporting the old version is not confirmed",
          otaflash.confirmed({"version": "0.4.0+2b7.dev"}, sent,
                             was_other, 30) is False)
    check("a board reporting no version at all is not confirmed",
          otaflash.confirmed({}, sent, was_other, 30) is False)
    check("with no prior health, the version alone is taken as proof",
          otaflash.confirmed({"version": built}, sent, None, 30) is True)

    # A rebuild carries the version the board already runs; with no `build` on
    # either side the string says nothing, and only a fresh uptime does.
    check("with no build, a rebuild of the same version is confirmed by a fresh uptime",
          otaflash.confirmed({"version": built, "up_ms": 12000},
                             sent, was_same, 20) is True)
    check("...and is not confirmed by an uptime older than the commit",
          otaflash.confirmed({"version": built, "up_ms": 3600000},
                             sent, was_same, 20) is False)
    check("...nor by a health message carrying no uptime",
          otaflash.confirmed({"version": built}, sent, was_same, 20) is False)
    check("...nor by an uptime that is not a number",
          otaflash.confirmed({"version": built, "up_ms": "12000"},
                             sent, was_same, 20) is False)
    check("a board that never rebooted is not confirmed however long we wait",
          otaflash.confirmed({"version": built, "up_ms": 5000000},
                             sent, was_same, 4000) is False)


VERSION = "0.1.3+abcdef12.dev"                 # every lab build of one set has this version
RUNNING_DIGEST, SENT_DIGEST = "1a" * 32, "2b" * 32


def health(digest=None, up_ms=5000):
    """A board's health after a boot; `digest` None is an image from before `build`."""
    said = {"version": VERSION, "target": "esp32c3", "up_ms": up_ms}
    if digest:
        said["build"] = digest[:9]
    return said


def test_the_build_decides_where_the_version_cannot():
    sent = otaflash.describe(image(version=VERSION, digest=SENT_DIGEST, reports_build=True))
    check("the image names its ELF digest and that it reports one",
          (sent["elf_sha256"], sent["reports_build"]) == (SENT_DIGEST, True))
    check("a longer build prefix of the sent image is it", otaflash.runs_sent(dict(health(), build=SENT_DIGEST[:12]), sent))
    check("the sent build under another version is not",
          not otaflash.runs_sent(dict(health(SENT_DIGEST), version="0.1.4+abcdef12.dev"), sent))
    check("the same bytes pushed again need a fresh boot",
          not otaflash.confirmed(health(SENT_DIGEST, 3600000), sent, health(SENT_DIGEST, 3500000), 30)
          and otaflash.confirmed(health(SENT_DIGEST), sent, health(SENT_DIGEST, 3500000), 30))
    written = otaflash.HEALTH_BUILD_FORMAT.rstrip(b"\0").decode().replace('"', '\\"')
    check("ctrl_channel.c writes `build` with the literal otaflash looks for in an image",
          '"%s"' % written in (ROOT / "panel" / "main" / "ctrl_channel.c").read_text())


class StandInBoard:
    """otaflash.Conn and its clock: a board that takes a push, then reports `after`."""
    device = "b1"

    def __init__(self, before, after):
        self.after, self.committed, self.now = after, False, 0.0
        self.queue = [("up/health", json.dumps(before))]

    def time(self):
        self.now += 0.05
        return self.now

    def subscribe(self, *topics):
        pass

    def close(self):
        pass

    def pump(self, timeout=0.0):
        queued, self.queue = self.queue, []
        if self.committed:
            queued.append(("up/health", json.dumps(self.after)))
        return [("disp/%s/%s" % (self.device, topic), payload) for topic, payload in queued]

    def publish(self, topic, payload=b"", **_):
        if topic.endswith("/dn/ctrl"):
            self.queue.append(("up/ctrl", '@@PLUGLIST {"id": "launcher"}\n@@PLUGLIST_END {"count": 1, "set": "abcdef12"}'))
        elif topic.endswith("/begin"):
            self.queue.append(("up/ota", "begin: ok"))
        elif topic.endswith("/data"):
            written = struct.unpack("!I", payload[:4])[0] + len(payload) - 4
            self.queue.append(("up/ota", "50%% (%d/%d)" % (written, written)))
        elif topic.endswith("/end"):
            self.queue.append(("up/ota", "installed"))
            self.committed = True
        return True


class LosingBoard(StandInBoard):
    """Loses its first `lost` pushes and comes back saying it only receives; `stale` says so before any push."""

    def __init__(self, before, after, lost, stale=False):
        super().__init__(before, after)
        self.lost, self.begins = lost, 0
        if stale:
            self.queue.append(("up/ota", "receive-only: no app is started, send the push again"))

    def publish(self, topic, payload=b"", **options):
        self.begins += topic.endswith("/begin")
        if topic.endswith("/data") and self.begins <= self.lost:
            self.queue.append(("up/ota", "receive-only: no app is started, send the push again"))
            return True
        return super().publish(topic, payload, **options)


def push(blob, board, *flags, environment=None):
    """(exit code, output) of main() pushing `blob` with --image to `board`, a StandInBoard."""
    saved = (otaflash.Conn, otaflash.time, otaflash.identity_gate, sys.argv, dict(os.environ))
    otaflash.Conn, otaflash.time = lambda *_: board, board
    otaflash.identity_gate = lambda name: (name, None)
    os.environ.update(MQTT_HOST="stand-in", MQTT_USERNAME="stand-in", MQTT_PASSWORD="stand-in", **(environment or {}))
    try:
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "panel.bin"
            path.write_bytes(blob)
            sys.argv = ["otaflash.py", board.device, "--image", str(path), "--confirm-timeout", "5", *flags]
            with contextlib.redirect_stdout(io.StringIO()) as said:
                code = otaflash.main({})
    finally:
        otaflash.Conn, otaflash.time, otaflash.identity_gate, sys.argv = saved[:4]
        os.environ.clear()
        os.environ.update(saved[4])
    return code, said.getvalue()


def test_main_never_takes_a_rollback_to_the_same_version_for_success():
    new = image(version=VERSION, digest=SENT_DIGEST, reports_build=True)
    older = image(version=VERSION, digest=SENT_DIGEST)
    running = health(RUNNING_DIGEST, 900000)
    for what, blob, before, after, wanted, words in (
            ("a rollback to the same version fails the push", new, running, health(RUNNING_DIGEST), 2, "came back on"),
            ("the sent build confirms it", new, running, health(SENT_DIGEST), 0, "(build 2b2b2b2b2)"),
            ("a board from before `build` that rolls back fails too", new, health(up_ms=900000), health(), 2, "came back on"),
            ("an image that reports no build is confirmed, saying on what", older, health(up_ms=900000), health(), 0,
             "only version and uptime"),
            ("the old image's last tick before the restart is waited out", new, running, health(RUNNING_DIGEST, 900000), 3,
             "never came back")):
        code, said = push(blob, StandInBoard(before, after))
        check(what, code == wanted and words in said, "exit %s: %s" % (code, said[-300:]))


def test_main_sends_a_lost_push_once_more():
    """@req OTA-23"""
    new = image(version=VERSION, digest=SENT_DIGEST, reports_build=True)
    before, after = health(RUNNING_DIGEST, 900000), health(SENT_DIGEST)
    for what, lost, stale, wanted, begins in (("a lost push is sent again and installs", 1, False, 0, 2),
                                              ("it is sent again once, not for ever", 9, False, 2, 2),
                                              ("a line from before the push changes nothing", 0, True, 0, 1)):
        board = LosingBoard(before, after, lost, stale)
        code, said = push(new, board)
        check(what, (code, board.begins) == (wanted, begins), "exit %s, %d begins: %s" % (code, board.begins, said[-300:]))


# ----------------------------------------------------- the promise about output

def test_no_print_can_reach_a_credential():
    """otaflash's --help promises no credential is printed. This is what
    makes that a fact rather than a sentence: every print() in the file is
    walked for the names the broker password and username are held in.

    It caught a real one - `connected %s:%d as %s` printed MQTT_USERNAME into
    every terminal and CI log that ran a push.
    """
    src = (ROOT / "tools" / "otaflash.py").read_text()
    tree = ast.parse(src)
    secret = {"user", "pw", "password", "passwd"}
    leaks = []
    for node in ast.walk(tree):
        if not (isinstance(node, ast.Call)
                and isinstance(node.func, ast.Name)
                and node.func.id == "print"):
            continue
        for sub in ast.walk(node):
            if isinstance(sub, ast.Name) and sub.id in secret:
                leaks.append("line %d prints %s" % (node.lineno, sub.id))
    check("no print() in otaflash.py mentions a credential variable",
          not leaks, "; ".join(leaks))

    # And the words that promise it. "nothing is printed" was false the day
    # it was written: this program prints the host, the board's health, every
    # line the board publishes and the progress of the push.
    for where, text in (("the module docstring", otaflash.__doc__),
                        ("the --help epilog", src)):
        check("%s does not claim nothing is printed" % where,
              "nothing is printed" not in text.lower(), where)
    # Adjacent string literals joined, so the promise can be reflowed
    # without this going quiet about whether it is still there.
    flat = re.sub(r'"\s*\n\s*"', "", src).lower()
    check("the --help epilog promises the narrower true thing instead",
          "no credential is printed" in flat)


# ------------------------------------------------- what the board is running

# The board `disp/admin` was answering with on 2026-09-05, and the set a bare
# `otaflash.py admin` used to compose instead. Written out because the guard
# below is about exactly this pair. @req DEV-14
ADMIN = ["calculator", "clock-face", "launcher", "mqtt-link",
         "plugin-manager"]
ADMIN_SET = "d64fe5f7"
LAUNCHER_ONLY_SET = "b9d22c9f"


def pluglist_lines(ids, sid, count=None):
    """What panel/main/ctrl_channel.c's run_plug_list() puts on up/ctrl."""
    out = ['@@PLUGLIST {"id":"%s","version":"0.1.0","title":"t",'
           '"kind":"app","state":"running","origin":"image","home":false,'
           '"active":false,"stoppable":true}' % i for i in ids]
    out.append('@@PLUGLIST_END {"set":"%s","count":%d,"running":%d}'
               % (sid, len(ids) if count is None else count, len(ids)))
    return out


def test_set_of_version_finds_the_set_a_version_carries():
    check("the set id comes out of <base>+<set>.<build>",
          otaflash.set_of_version("0.1.2+d64fe5f7.55b01b7") == ADMIN_SET)
    check("a dev build's version reads the same way",
          otaflash.set_of_version("0.1.2+b9d22c9f.dev") == LAUNCHER_ONLY_SET)
    for other in ("", None, "0.1.2", "0.1.2+d64fe5f7", "d64fe5f7"):
        check("%r carries no set id, and none is invented" % other,
              otaflash.set_of_version(other) is None)


def test_parse_pluglist_needs_a_whole_answer():
    ids, sid = otaflash.parse_pluglist(pluglist_lines(ADMIN, ADMIN_SET))
    check("a complete PLUGLIST answer yields its plugins and its set",
          ids == ADMIN and sid == ADMIN_SET, "%s %s" % (ids, sid))

    pushed = ['@@PLUGLIST {"id":"flappy","version":"0.1.0","title":"","kind":"module","state":"installed",'
              '"origin":"pushed","home":false,"active":false,"stoppable":false,"length":15836}']
    lines = pluglist_lines(ADMIN, ADMIN_SET)
    check("a module PluginFS holds beyond the set is not counted, as the board does not count it",
          otaflash.parse_pluglist(lines[:-1] + pushed + lines[-1:]) == (ADMIN, ADMIN_SET))

    check("noise on the same topic is ignored, not parsed",
          otaflash.parse_pluglist(["@@OK PING", "@@MQTT {\"up\":true}"]
                                  + pluglist_lines(ADMIN, ADMIN_SET))[0]
          == ADMIN)

    # The three ways a half-read answer could become "the board runs less than
    # it does", which is the guard approving a removal it cannot see.
    check("an answer with no @@PLUGLIST_END is not an answer yet",
          otaflash.parse_pluglist(pluglist_lines(ADMIN, ADMIN_SET)[:-1])
          == (None, None))
    check("an answer whose count does not match what arrived is refused",
          otaflash.parse_pluglist(pluglist_lines(ADMIN, ADMIN_SET, count=9))
          == (None, None))
    check("an entry that is not JSON is refused rather than skipped",
          otaflash.parse_pluglist(['@@PLUGLIST {"id":']
                                  + pluglist_lines(ADMIN, ADMIN_SET))
          == (None, None))
    check("nothing at all is not an answer",
          otaflash.parse_pluglist([]) == (None, None))


def test_the_floor_is_declared_and_not_written_here():
    """The minimum flashable set is a product rule, so it lives in
    plugin/flashable.json and this reads it. A test asserting the same values
    a constant holds would only prove the constant equals itself; what is
    worth holding is that the declaration is readable, that it is stated as a
    role and capabilities rather than as plugin names, and that an
    unreadable one is a refusal rather than an absent check."""
    floor = otaflash.flashable_floor()
    check("the floor is readable from plugin/flashable.json", bool(floor))
    check("...and names a declared reachability role",
          floor and floor["declares"] == "remote-control-link",
          str(floor and floor["declares"]))
    check("...and names the capabilities the composer enforces",
          floor and floor["all_of"] == ["control"] and bool(floor["any_of"]),
          str(floor))
    check("...and carries its own reason, for a refusal to quote",
          floor and len(floor.get("why", "")) > 40)

    # The prose in that file names plugins as examples, and should - the
    # argument for the rule is what the examples are for. What must name none
    # is the part a tool reads, because that is the part that decides.
    import json as _json
    rule = _json.dumps(_json.loads(
        (ROOT / "plugin" / "flashable.json").read_text())["min_flashable_set"])
    for pid in ("mqtt-link", "launcher", "net-agent", "net-scan"):
        check("the machine-read floor names no plugin id (%s)" % pid,
              pid not in rule)


def test_bridges_needs_both_halves_of_the_floor():
    """Neither half alone is the floor: the declared role without the
    capabilities is a claim, and the capabilities without the role are what
    every verb-answering plugin on the network already has."""
    floor = otaflash.flashable_floor()
    check("mqtt-link satisfies the floor",
          otaflash.bridges(ADMIN, floor) == ["mqtt-link"],
          str(otaflash.bridges(ADMIN, floor)))
    check("nothing else the board runs does",
          otaflash.bridges(["calculator", "clock-face", "launcher",
                            "plugin-manager"], floor) == [])

    # Why the role is declared rather than inferred: these three require
    # exactly what mqtt-link requires, and none of them is a way back to a
    # board. Capabilities alone would pass an image that strands one.
    others = ["cap-contract", "net-agent", "net-scan"]
    check("a plugin with control and a transport but no declared role does "
          "not satisfy it", otaflash.bridges(others, floor) == [],
          str(otaflash.bridges(others, floor)))
    check("...though it does require both", all(
        {"control"} <= {r.get("cap") for r in
                        (otaflash.manifest(o) or {}).get("requires", [])}
        for o in others))
    check("a declared role with no transport this floor accepts does not "
          "satisfy it either",
          otaflash.bridges(["mqtt-link"],
                           {"declares": "remote-control-link",
                            "all_of": ["control"],
                            "any_of": ["websocket"], "why": ""}) == [])
    check("a plugin this tree has never heard of is skipped quietly",
          otaflash.bridges(["no-such-plugin"], floor) == [])
    check("every plugin in the tree that meets the floor is findable, so a "
          "refusal can name one", otaflash.known_bridges(floor)
          == ["mqtt-link"], str(otaflash.known_bridges(floor)))


def test_set_verdict_holds_the_floor_and_not_the_board():
    floor = otaflash.flashable_floor()

    ok, why = otaflash.set_verdict(ADMIN, ADMIN_SET, ADMIN, ADMIN_SET, floor)
    check("the set the board already runs is allowed", ok, " ".join(why))

    ok, why = otaflash.set_verdict(ADMIN, ADMIN_SET, ADMIN + ["grid-demo"],
                                   "51acb601", floor)
    check("adding a plugin is allowed", ok, " ".join(why))
    check("...and the addition is named", "grid-demo" in " ".join(why))

    # The case the first version of this guard got wrong: a shrink that stays
    # above the floor is a product decision, and passes.
    ok, why = otaflash.set_verdict(ADMIN, ADMIN_SET,
                                   ["launcher", "mqtt-link"], "aaaa1111",
                                   floor)
    said = " ".join(why)
    check("dropping plugins the floor does not need is allowed", ok, said)
    for gone in ("calculator", "clock-face", "plugin-manager"):
        check("...and %s is named as dropped, not passed over" % gone,
              gone in said)
    check("...and what held the floor is named", "mqtt-link" in said)

    # The 2026-09-05 push: launcher alone, at any board, on any day.
    ok, why = otaflash.set_verdict(ADMIN, ADMIN_SET, ["launcher"],
                                   LAUNCHER_ONLY_SET, floor)
    said = " ".join(why)
    check("an image below the floor is refused", not ok, said)
    check("...and says what is missing, not merely that something is",
          "minimum flashable set" in said and "control channel" in said)
    check("...and says what installing it would cost",
          "no remote way to see it" in said)
    check("...and names a plugin that would satisfy the floor",
          "mqtt-link" in said)
    check("...and names where the floor is declared",
          "plugin/flashable.json" in said)

    # The floor is a property of the image, so it does not soften for a board
    # that is already at its edge: the old rule had nothing to refuse here,
    # because there was no link in the running set to remove.
    ok, why = otaflash.set_verdict(["launcher", "calculator"], "1111aaaa",
                                   ["launcher"], LAUNCHER_ONLY_SET, floor)
    check("a below-floor push at a board already below the floor is still "
          "refused", not ok, " ".join(why))

    # An unknown side, either side, is a refusal and not a shrug.
    ok, why = otaflash.set_verdict(None, None, ADMIN, ADMIN_SET, floor)
    check("a board that did not say what it runs is refused", not ok)
    check("...and the refusal says so in those words",
          "did not say what it is running" in " ".join(why))

    ok, why = otaflash.set_verdict(ADMIN, ADMIN_SET, None, "c0ffee12", floor)
    check("an image whose contents cannot be read is refused", not ok,
          " ".join(why))
    ok, why = otaflash.set_verdict(ADMIN, ADMIN_SET, None, ADMIN_SET, floor)
    check("...unless it is the very set the board runs", ok, " ".join(why))

    ok, why = otaflash.set_verdict(ADMIN, ADMIN_SET, ["launcher"],
                                   LAUNCHER_ONLY_SET, None)
    check("a floor that could not be read is a refusal, not an absent check",
          not ok, " ".join(why))
    check("...and says so rather than blaming the image",
          "could not be read" in " ".join(why))


def test_the_override_cannot_be_typed_by_habit():
    src = (ROOT / "tools" / "otaflash.py").read_text()
    check("the override is a sentence about the person running it",
          otaflash.OVERRIDE == "--i-can-power-cycle-this-board",
          otaflash.OVERRIDE)
    # Both quoting styles: the guard is about the flag existing, not about how
    # the line that adds it happens to be written, and a single-quoted
    # add_argument('-f') is the same reflex reaching the same board.
    flat = src.replace(" ", "")
    for reflex in ("-f", "--force", "-y", "--yes"):
        for quoted in ('"%s"' % reflex, "'%s'" % reflex):
            check("%s is not an option here, so no habit reaches this"
                  % quoted, "add_argument(%s" % quoted not in flat)

    lost = otaflash.set_verdict(ADMIN, ADMIN_SET, ["launcher"],
                                LAUNCHER_ONLY_SET,
                                otaflash.flashable_floor())[1]
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        went_on = otaflash.report_verdict(False, lost, True)
    said = out.getvalue()
    check("the override lets the push go on", went_on)
    check("...and prints what is being given up before it does",
          "mqtt-link" in said and "given up" in said, said[:120])

    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        went_on = otaflash.report_verdict(False, lost, False)
    said = out.getvalue()
    check("without it the push stops", went_on is False)
    check("...and the refusal names the way through, so nobody has to guess",
          otaflash.OVERRIDE in said)


def test_a_chain_order_installs_the_loader_first_where_it_is_missing():
    """up/device's `loader` decides; a board that says nothing is left to its own CHAIN refusal. @req OTA-15"""
    check("no up/device: go on", otaflash.loader_verdict(None, False) == "")
    check("no loader field (no chain table): go on", otaflash.loader_verdict({"v": 1}, False) == "")
    check("the loader in place: go on, even with --loader-url",
          otaflash.loader_verdict({"loader": "chainload"}, True) == "")
    check("the probe and a loader url: LOADER first",
          otaflash.loader_verdict({"loader": "board-probe"}, True) == "install")
    check("an empty slot and a loader url: LOADER first",
          otaflash.loader_verdict({"loader": "empty"}, True) == "install")
    said = otaflash.loader_verdict({"loader": "board-probe"}, False)
    check("the probe and no loader url: refused, naming the probe and the flag",
          "board-probe" in said and "--loader-url" in said, said)


def test_a_board_gets_only_its_own_keys_image():
    """DEV-14/OTA-2: of an image and its -dev/release twin, the board's key's goes."""
    import tempfile
    from pathlib import Path
    sys.path.insert(0, str(ROOT / "tools"))
    from test_mksite import signed, app_image
    app = app_image("0.1.2+aaaaaaaa.dev")
    with tempfile.TemporaryDirectory() as directory:
        release_path, dev = Path(directory) / "p.bin", Path(directory) / "p-dev.bin"
        release_path.write_bytes(signed(app, 1))
        dev.write_bytes(signed(app, 2))
        release_digest = otaflash.mksite.image_key(release_path.read_bytes())
        dev_digest = otaflash.mksite.image_key(dev.read_bytes())
        check("a board that checks nothing takes what it is given",
              otaflash.pick_variant({}, release_path) == (release_path, None))
        check("a dev board handed the release image gets its dev twin",
              otaflash.pick_variant({"ota_key": dev_digest}, release_path)[0] == dev)
        check("a release board handed the dev image gets the release twin",
              otaflash.pick_variant({"ota_key": release_digest}, dev)[0] == release_path)
        path, why = otaflash.pick_variant({"ota_key": "0000000000000000"}, release_path)
        check("a board whose key signed neither is refused, naming its key",
              path is None and "0000000000000000" in (why or ""), why)
        dev.unlink()
        path, why = otaflash.pick_variant({"ota_key": dev_digest}, release_path)
        check("...and so is a dev board with no dev twin to hand",
              path is None and release_digest in (why or ""), why)
    old = os.environ.pop("PANEL_OTA_KEY", None)
    try:
        check("no key to sign a build with is refused before building",
              "PANEL_OTA_KEY" in (otaflash.signature_refusal({"ota_key": "ab"}) or ""))
        check("...an image from before ota_key counts as checking one",
              otaflash.signature_refusal({"ota_sig": "signed"}) is not None)
        os.environ["PANEL_OTA_KEY"] = "pem"
        check("...and a key lets the build go",
              otaflash.signature_refusal({"ota_key": "ab"}) is None)
    finally:
        os.environ.pop("PANEL_OTA_KEY", None)
        if old is not None:
            os.environ["PANEL_OTA_KEY"] = old


# ------------------------------------------------ the broker across a build

class FakeClock:
    now = 1000.0

    @classmethod
    def time(cls):
        return cls.now


class FakeConn:
    """A broker that drops a connection silent for 1.5 keepalives, as MQTT's does."""
    DROP_AFTER = 90.0
    made = []

    def __init__(self, host, port, user, password, client_id):
        self.last, self.closed, self.inbox, self.sent = FakeClock.now, False, [], []
        FakeConn.made.append(self)

    def _alive(self):
        if self.closed or FakeClock.now - self.last > self.DROP_AFTER:
            raise ConnectionResetError("dropped: silent past 1.5 keepalives")
        self.last = FakeClock.now

    def subscribe(self, *topics):
        self._alive()
        health = [t for t in topics if t.endswith("/up/health")][0]
        self.inbox.append((health, '{"target": "esp32c3", "version": "1.0.0+old.dev"}'))

    def pump(self, timeout=0.0):
        self._alive()
        FakeClock.now += max(timeout, 0.5)
        got, self.inbox = self.inbox, []
        return got

    def publish(self, topic, payload=b"", qos=1, wait=60.0, sink=None):
        self._alive()
        self.sent.append(topic)
        return not topic.endswith("/begin")

    def close(self):
        self.closed = True


def test_two_boards_behind_one_name_get_no_push():
    """A push or an approval is refused, before any connection, while two boards answer to the name. @req DEV-35"""
    with patched(Conn=FakeConn, identity_gate=lambda name: (None, "refused: 2 live boards answer to %s" % name)):
        for verb in (["launcher"], ["--approve"], ["--image", "x.bin"]):
            sys.argv = ["otaflash.py", "admin"] + verb
            FakeConn.made = []
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                try:
                    status = otaflash.main({})
                except SystemExit as refused:
                    status = refused.code
            check("%s to a shared name is refused and nothing connects" % " ".join(verb),
                  status == 2 and not FakeConn.made and "2 live boards" in out.getvalue(), out.getvalue())


@contextlib.contextmanager
def patched(**attributes):
    """otaflash with `attributes` replaced, a broker environment and its own argv, all put back after."""
    saved = {name: getattr(otaflash, name) for name in attributes}
    argv, environment = sys.argv, dict(os.environ)
    try:
        for name, value in attributes.items():
            setattr(otaflash, name, value)
        os.environ.update(MQTT_HOST="h", MQTT_USERNAME="u", MQTT_PASSWORD="p")
        yield
    finally:
        for name, value in saved.items():
            setattr(otaflash, name, value)
        sys.argv = argv
        os.environ.clear()
        os.environ.update(environment)


def test_a_build_longer_than_the_keepalive_keeps_the_broker():
    """The header goes out on a live connection after a five-minute build (#260)."""
    tmp = Path(os.environ.get("TMPDIR", "/tmp")) / ("otaflash-test-%d.bin" % os.getpid())
    tmp.write_bytes(image(version="1.2.3+abc.dev"))

    def slow_compose(target, ids, name=None, health=None, *_):
        FakeClock.now += 300
        return tmp, "1.2.3+abc.dev"

    saved = {k: getattr(otaflash, k) for k in
             ("Conn", "time", "compose", "resolve_set", "flashable_floor", "set_verdict", "identity_gate")}
    argv, envs = sys.argv, dict(os.environ)
    try:
        otaflash.Conn, otaflash.time, otaflash.compose = FakeConn, FakeClock, slow_compose
        otaflash.identity_gate = lambda name: (name, None)
        otaflash.resolve_set = lambda target, ids: (list(ids), "abcd")
        otaflash.flashable_floor = lambda: None
        otaflash.set_verdict = lambda *a: (True, [])
        os.environ.update(MQTT_HOST="h", MQTT_USERNAME="u", MQTT_PASSWORD="p")
        sys.argv = ["otaflash.py", "b1", "launcher", "--health-wait", "1", "--pluglist-wait", "1"]
        FakeConn.made = []
        with contextlib.redirect_stdout(io.StringIO()):
            try:
                rc, why = otaflash.main({}), ""
            except (SystemExit, OSError) as e:
                rc, why = None, str(e)
        begins = [c for c in FakeConn.made if "disp/b1/dn/ota/begin" in c.sent]
        check("a push survives a build longer than the broker's keepalive",
              rc == 2 and len(begins) == 1 and len(FakeConn.made) == 2, why)
    finally:
        for k, v in saved.items():
            setattr(otaflash, k, v)
        sys.argv = argv
        os.environ.clear()
        os.environ.update(envs)
        tmp.unlink()


class Wire:
    """The server's connection and a lab account's, joined: the account's publish reaches the server only when bound."""

    def __init__(self, bound):
        self.bound, self.inbox = bound, []

    def subscribe(self, *topics):
        pass

    def pump(self, timeout=0.0):
        got, self.inbox = self.inbox, []
        return got

    def publish(self, topic, payload, qos=1):
        if self.bound:
            self.inbox.append((topic, payload.decode()))

    def close(self):
        pass


IDENT = "ab" * 16
BIND = "bind ident %s to account lab-here on the broker" % IDENT
LAB_SHELL = {"PANEL_MQTT_USER": "lab-here", "PANEL_MQTT_PASS": "stand-in", "PANEL_MQTT_CA": "stand-in", "MQTT_LINK_BUILD_WINS": "1"}


class IdentBoard(StandInBoard):
    """StandInBoard on its ident namespace: logged in as `holder`; the broker takes lab-here's probe only when `bound`."""
    device = IDENT

    def __init__(self, holder, bound=False):
        super().__init__(health(RUNNING_DIGEST, 900000), health(SENT_DIGEST))
        self.holder, self.bound, self.published = holder, bound, []

    def subscribe(self, *topics):
        if any(topic.endswith("/up/announce") for topic in topics):
            self.queue.append(("up/announce", json.dumps({"id": IDENT, "account": self.holder, "ident": IDENT})))

    def publish(self, topic, payload=b"", **options):
        if topic.endswith("/up/bindcheck"):
            if self.bound:
                self.queue.append(("up/bindcheck", payload.decode()))
            return True
        self.published.append((topic, payload))
        accepted = super().publish(topic, payload, **options)
        if topic.endswith("/dn/ota/end"):   # the board restarts and says who it is again, claim and all
            self.queue.append(("up/announce", json.dumps({"id": IDENT, "claim": "stand-in-claim"})))
        return accepted


def lab_image(account=b"lab-here"):
    return image(version=VERSION, digest=SENT_DIGEST, reports_build=True) + b"\0" + account + b"\0"


def test_the_account_is_read_out_of_the_bytes():
    """DEV-55: the image says which account it dials as, whoever built it and wherever it is pushed from."""
    blob = b"\0lab-two\0xx\0lab-one\0lab-one\0notlab-no\0lab-no.json\0lab-%s\0lab-\0"
    check("each whole lab-<name> string, once, and nothing that only contains one",
          otaflash.image_accounts(blob) == ["lab-one", "lab-two"], otaflash.image_accounts(blob))


def test_no_push_moves_an_image_the_board_would_be_silent_on():
    """DEV-55, display-fleet#4670: --image and the chain orders ask too, and no flag skips the check."""
    saved = boardident.RETAINED_SECONDS
    boardident.RETAINED_SECONDS = 0.05
    try:
        for flags in ((), (otaflash.OVERRIDE,), ("--chain-topic",), ("--chain-url", "https://stand-in/panel.bin")):
            board = IdentBoard("admin")
            code, said = push(lab_image(), board, *flags, environment=LAB_SHELL)
            moved = [topic for topic, payload in board.published if not (topic.endswith("/dn/ctrl") and payload == b"PLUGLIST")]
            check("%s to an unbound ident is refused before any byte, naming the bind" % " ".join(("--image",) + flags),
                  code == 2 and BIND in said and not moved, "exit %s, sent %s: %s" % (code, moved[:3], said[-300:]))
        for what, board in (("a bound ident takes it", IdentBoard("admin", bound=True)),
                            ("a board already logged in as the image's account takes it", IdentBoard("lab-here"))):
            code, said = push(lab_image(), board, environment=LAB_SHELL)
            check(what, code == 0, "exit %s: %s" % (code, said[-300:]))
            check("...and the announce it read is never printed as the board's push answer", "stand-in-claim" not in said)
        code, said = push(lab_image(b"lab-else"), IdentBoard("admin", bound=True), environment=LAB_SHELL)
        check("another lab's image is refused: this lab cannot test that account",
              code == 2 and "bind ident %s to account lab-else" % IDENT in said and "push from lab else" in said, said[-300:])
        old = IdentBoard("lab-here")
        old.device = "b1"   # an image from before ident namespaces: its own name proves no binding of the ident
        code, said = push(lab_image(), old, environment=LAB_SHELL)
        check("on an account's own namespace the announced ident is the one probed", code == 2 and BIND in said, said[-300:])
    finally:
        boardident.RETAINED_SECONDS = saved


def build_push(board, environment, passwords, built=lambda account: lab_image(account.encode())):
    """(exit code, output, [(account, password)] the build was asked for) of main() building for `board`; `passwords` are the
    account files, name to content, and `built(account)` the bytes the build leaves."""
    asked = []
    saved = {name: getattr(otaflash, name) for name in
             ("Conn", "time", "compose", "resolve_set", "flashable_floor", "set_verdict", "identity_gate")}
    argv, kept = sys.argv, dict(os.environ)

    def compose(target, ids, name=None, health=None, account=None, password=None):
        asked.append((account, password))
        path = Path(folder) / "panel.bin"
        path.write_bytes(built(account or "lab-here"))
        return path, VERSION

    try:
        with tempfile.TemporaryDirectory() as folder:
            for account, password in passwords.items():
                (Path(folder) / account).write_text(password + "\n")
            otaflash.Conn, otaflash.time, otaflash.compose = lambda *_: board, board, compose
            otaflash.identity_gate = lambda name: (name, None)
            otaflash.resolve_set = lambda target, ids: (list(ids), "abcd")
            otaflash.flashable_floor = lambda: None
            otaflash.set_verdict = lambda *_: (True, [])
            os.environ.update(MQTT_HOST="stand-in", MQTT_USERNAME="stand-in", MQTT_PASSWORD="stand-in",
                              OTAFLASH_ACCOUNT_DIR=folder, **environment)
            sys.argv = ["otaflash.py", board.device, "launcher", "--confirm-timeout", "5"]
            with contextlib.redirect_stdout(io.StringIO()) as said:
                code = otaflash.main({})
    finally:
        for name, value in saved.items():
            setattr(otaflash, name, value)
        sys.argv = argv
        os.environ.clear()
        os.environ.update(kept)
    return code, said.getvalue(), asked


def test_a_lab_build_dials_as_the_boards_account():
    """DEV-55: no new binding and no refusal; the push builds as the holder, whose password is a file."""
    saved = boardident.RETAINED_SECONDS
    boardident.RETAINED_SECONDS = 0.05
    try:
        board = IdentBoard("lab-else")
        code, said, asked = build_push(board, LAB_SHELL, {"lab-else": "holder-secret"})
        check("a board logged in as another lab is pushed on that account", code == 0 and asked == [("lab-else", "holder-secret")],
              "exit %s, asked %s: %s" % (code, [request[0] for request in asked], said[-300:]))
        check("...with no refusal and no credential printed", "refused" not in said and "holder-secret" not in said and "ident bind" not in said)
        code, said, asked = build_push(IdentBoard("lab-here"), LAB_SHELL, {})
        check("a board on this lab's own account builds as it", code == 0 and asked == [(None, None)], said[-300:])
    finally:
        boardident.RETAINED_SECONDS = saved


def test_a_build_that_cannot_dial_as_the_boards_account_stops():
    saved = boardident.RETAINED_SECONDS
    boardident.RETAINED_SECONDS = 0.05
    try:
        board = IdentBoard("lab-else")
        code, said, asked = build_push(board, LAB_SHELL, {})
        check("no password for the holder stops before building, in one line saying where it goes",
              code == 2 and not asked and not [topic for topic, _ in board.published if "/dn/ota/" in topic] and "that account's credentials" in said and "OTAFLASH_ACCOUNT_DIR" in said
              and said.count("refused") == 1, "exit %s, asked %s: %s" % (code, asked, said[-300:]))
        code, said, asked = build_push(IdentBoard("lab-else"), LAB_SHELL, {"lab-else": "x"}, built=lambda account: lab_image(b"lab-here"))
        check("a build that kept the old account is refused, not pushed", code == 2 and "not lab-else as asked" in said, said[-300:])
        code, said, asked = build_push(IdentBoard("admin"), LAB_SHELL, {"admin": "x"})
        check("a board on admin is not dialed as: the bind is still named", code == 2 and asked == [(None, None)] and BIND in said, said[-300:])
        code, said = push(lab_image(), IdentBoard("lab-else"), environment=LAB_SHELL)
        check("--image bytes for the wrong account keep a refusal that says it would roll back",
              code == 2 and "roll back after about 10 min" in said and "lab-else" in said, said[-300:])
    finally:
        boardident.RETAINED_SECONDS = saved


def test_the_bind_refusal_says_what_would_work():
    def unasked():
        raise AssertionError("the probe was asked")
    check("a board with no ident id cannot be checked", "no ident id" in otaflash.bind_refusal("lab-here", None, None, "lab-here", unasked))
    check("the account the board is logged in as needs no probe", otaflash.bind_refusal("lab-else", IDENT, "lab-else", None, unasked) is None)
    why = otaflash.bind_refusal("lab-here", IDENT, "lab-else", "lab-here", lambda: False)
    check("an ident another account holds: bytes cannot change account, so the push would roll back",
          "roll back after about 10 min" in why and "ident bind" not in why and "lab-else" in why, why)
    saved = otaflash.BIND_PROBE_SECONDS
    otaflash.BIND_PROBE_SECONDS = 1
    try:
        for bound in (True, False):
            wire = Wire(bound)
            check("the probe sees a bound account's publish and only that (bound=%s)" % bound,
                  otaflash.namespace_writable(wire, lambda wire=wire: wire, IDENT) is bound)
    finally:
        otaflash.BIND_PROBE_SECONDS = saved
    ask = otaflash.board_bind_refusal
    check("an image naming no lab account is not asked about", ask(IDENT, None, image(), None, "lab-here", None) is None)
    why = ask(IDENT, None, image(), "1.2.3", "lab-here", None)
    check("bytes just built in a lab that name no lab account are refused", "name no lab account" in (why or ""), why)


def test_a_lab_image_without_the_manifest_signer_is_refused():
    """DEV-58: only an image holding the dev manifest signer's public key verifies the manifest and confirms."""
    from test_mksite import signed, app_image
    signer = b"\x30\x82\x01\x8a" + bytes(range(64))
    app = app_image("0.1.2+aaaaaaaa.dev")
    holding, lacking = signed(app + signer, 2), signed(app, 2)
    ask = lambda blob, health={}: otaflash.confirm_refusal(blob, "v", health, "lab-x", lambda: signer)
    why = ask(lacking)
    check("a signed lab image lacking the signer is refused, saying why", "dev manifest's signing key" in (why or ""), why)
    check("one holding the signer goes on", ask(holding) is None)
    check("an unsigned image embeds no key, so the manifest check does not apply", ask(app) is None)
    check("a board on another channel is not judged by the dev manifest", ask(lacking, {"ch": "stable"}) is None)
    unreadable = otaflash.lab_refusal("b1", None, "v", {})
    saved = otaflash.lab_account, otaflash.ota_signature.manifest_signer, otaflash.board_bind_refusal
    otaflash.lab_account, otaflash.board_bind_refusal = lambda: "lab-x", lambda *_: None
    otaflash.ota_signature.manifest_signer = lambda url: (_ for _ in ()).throw(OSError("no route"))
    try:
        why = unreadable(Path("panel.bin"), lacking)
    finally:
        otaflash.lab_account, otaflash.ota_signature.manifest_signer, otaflash.board_bind_refusal = saved
    check("a manifest that cannot be read refuses rather than pushes", (why or "").startswith("refused: could not check"), why)
    check("no flag pushes it anyway", "--push-anyway" not in Path(otaflash.__file__).read_text())
    origin = otaflash.ota_signature.FIRMWARE_ORIGIN   # PANEL_FIRMWARE_ORIGIN; unset, no site is assumed
    check("the signer is read from the site mksite publishes, where one is set", not origin or origin.endswith("/%s/" % otaflash.mksite.SLUG), origin)


def test_main_asks_before_pushing_and_refuses_a_window_that_cannot_move():
    """DEV-55: the refusal is on the path a push takes; a window under the report interval waits forever."""
    source = Path(otaflash.__file__).read_text()
    check("main hands lab_refusal to image_to_push before the dry-run return", 0 < source.index("image_to_push(before, path, built, lab_refusal(") < source.index("dry run: would push"))
    argv = sys.argv
    sys.argv = ["otaflash.py", "b1", "--window", "30000", "--chunk", "4096"]
    try:
        with contextlib.redirect_stderr(io.StringIO()) as said:
            refuses("a window under report interval plus chunk is refused", lambda: otaflash.main({}), "")
        check("...saying why", "report interval" in said.getvalue(), said.getvalue()[:100])
    finally:
        sys.argv = argv


def main():
    for name, test in sorted(globals().items()):
        if name.startswith("test_"):
            print("%s:" % name)
            test()
    print("\n" + "\n".join(["FAILED: %d" % len(failures)] + ["  " + line for line in failures]) if failures
          else "\nok - offsets cover the image, the header is read as written, and nothing prints a credential")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
