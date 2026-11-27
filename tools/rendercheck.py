#!/usr/bin/env python3
"""rendercheck - what a lab board drew, band by band, against the same document drawn on the host.

    rendercheck.py watch BOARD --size WxH --dpi N [--render PATH] [--out DIR] [--settle S] [--seconds S] [--doc F [--state F]] [--theme F]

A lab image with display-fleet-private's render-check module (PANEL_FRAMEBENCH=.../rendercheck.c) says one `@@BAND` line a flushed band
(frame, rectangle, FNV-1a of its pixels) on the channel that sent `BAND ON`. `watch` sends `BAND ON`, reads the bands on up/ctrl, takes the
document, state and patches sent on dn/lumilang/ (or `--doc`/`--state` files when its login cannot read them) and the theme: a dn/lumilang/theme
message, else `--theme`; the board's report on up/lumilang/theme gives its direction and mode (it names neither its seed nor the colours it took). It draws
them on the host renderer at the board's size in rgb565, and once the stream has been quiet for --settle seconds compares every band that no
later band overlaps; a band wholly inside the panel's own sys_* layers (their boxes from `TREE`, or, in an image without the tree dump, the
console strip and the FPS graph as the host lays them out) is counted apart, not compared.
A band that differs is pulled (`BAND PULL`, run-length coded, over `dn/ctrl`) and written as expected.png, actual.png and diff.png under
reports/render-check/BOARD/<time>/band-<n>/. The broker login is MQTT_BROKER, MQTT_USER, MQTT_PASS, MQTT_CA (mcp/mqtt.py's); the tool publishes
only `BAND ON`, `TREE` and `BAND PULL` lines and writes nothing to a board. It compares what both draw at rest: a band that changed between the
stream and the pull is said so, an animation in motion is not a case.
`--render` is the host harness binary (`plugin/host/harness.py render <plugin> --size WxH --no-tree` builds it); the default is the newest one built.
@req MEA-18
"""
import argparse
import base64
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from array import array
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "mcp"))
sys.path.insert(0, str(ROOT / "panel" / "tools"))
from espsim import encode_png  # noqa: E402

FNV_START = 2166136261
FNV_PRIME = 16777619
PIXEL_BYTES = 2   # rgb565, the format of every LCD board (fb_format.h)
SETTLE_SECONDS = 1.0
PULL_SECONDS = 30
SPLIT_REFUSALS = ("over 524288 B raw", "over 32768 B")   # the module's size cap: pull the halves


class Refused(Exception):
    """A run that cannot compare: said by name, never skipped."""


# ------------------------------------------------------------------------------------------------ pixels

def fnv1a(data, start=FNV_START):
    """The module's checksum (pixel_band.h): FNV-1a over bytes."""
    hash_value = start
    for byte in data:
        hash_value = ((hash_value ^ byte) * FNV_PRIME) & 0xFFFFFFFF
    return hash_value


def rgb565_of(rgb):
    """The host renderer's RGB888 dump back to the bytes the board's buffer holds: fb_row() widens by replicating high bits, so the low bits are exact."""
    packed = array("H", ((red >> 3) << 11 | (green >> 2) << 5 | blue >> 3 for red, green, blue in zip(rgb[0::3], rgb[1::3], rgb[2::3])))
    if sys.byteorder == "big":
        packed.byteswap()
    return packed.tobytes()


def rgb_of(pixels):
    """rgb565 bytes widened to RGB888, as a panel shows them."""
    values = array("H")
    values.frombytes(pixels)
    if sys.byteorder == "big":
        values.byteswap()
    out = bytearray()
    for value in values:
        red, green, blue = value >> 11, value >> 5 & 63, value & 31
        out += bytes((red << 3 | red >> 2, green << 2 | green >> 4, blue << 3 | blue >> 2))
    return bytes(out)


def rectangle_bytes(frame, width, rectangle):
    """The rows of rectangle (x1, y1, x2, y2) of a tight frame, one after the other."""
    x1, y1, x2, y2 = rectangle
    return b"".join(frame[(row * width + x1) * PIXEL_BYTES:(row * width + x2 + 1) * PIXEL_BYTES] for row in range(y1, y2 + 1))


def decode_pixels(coded, pixel_bytes):
    """The module's PackBits over whole pixels: 0..127 repeats the next pixel that many plus one times, 128..255 copies header-127 pixels."""
    out = bytearray()
    at = 0
    while at < len(coded):
        header = coded[at]
        at += 1
        if header < 128:
            out += coded[at:at + pixel_bytes] * (header + 1)
            at += pixel_bytes
        else:
            out += coded[at:at + (header - 127) * pixel_bytes]
            at += (header - 127) * pixel_bytes
    return bytes(out)


# --------------------------------------------------------------------------------------------- the stream

def parse_json_line(line, word):
    """The JSON after `@@WORD ` of a console or up/ctrl line, or None."""
    match = re.search(rf"@@{word} (\{{.*\}})\s*$", line)
    if not match:
        return None
    try:
        return json.loads(match.group(1))
    except ValueError:
        return None


def overlaps(first, second):
    return first[0] <= second[2] and second[0] <= first[2] and first[1] <= second[3] and second[1] <= first[3]


def final_bands(bands):
    """The bands whose pixels are what the screen holds: those no later band overlaps. Each is (frame, rectangle, crc)."""
    rectangles = [(band["f"], (band["x1"], band["y1"], band["x2"], band["y2"]), band["crc"]) for band in bands]
    return [band for position, band in enumerate(rectangles) if not any(overlaps(band[1], later[1]) for later in rectangles[position + 1:])]


def uncovered(rectangle, areas):
    """The parts of `rectangle` no rectangle of `areas` covers, as rectangles (inclusive corners)."""
    parts = [rectangle]
    for area_left, area_top, area_right, area_bottom in areas:
        left = []
        for x1, y1, x2, y2 in parts:
            if not overlaps((x1, y1, x2, y2), (area_left, area_top, area_right, area_bottom)):
                left.append((x1, y1, x2, y2))
                continue
            if y1 < area_top:
                left.append((x1, y1, x2, area_top - 1))
            if y2 > area_bottom:
                left.append((x1, area_bottom + 1, x2, y2))
            top, bottom = max(y1, area_top), min(y2, area_bottom)
            if x1 < area_left:
                left.append((x1, top, area_left - 1, bottom))
            if x2 > area_right:
                left.append((area_right + 1, top, x2, bottom))
        parts = left
    return parts


def compare_bands(bands, frame, width, panel_areas=()):
    """(matching, differing, panel) over the bands that count: each differing one with the crc the host's picture gives it; a band wholly inside
    the panel's own layers is neither (the host does not draw them)."""
    matching, differing, panel = [], [], []
    for found in final_bands(bands):
        if panel_areas and not uncovered(found[1], panel_areas):
            panel.append(found)
            continue
        expected = fnv1a(rectangle_bytes(frame, width, found[1]))
        (matching if expected == found[2] else differing).append((*found, expected))
    return matching, differing, panel


# ------------------------------------------------------------------------------------------- the host side

def host_frame(binary, document, state, width, height, dpi, theme=None, environment=None):
    """The document in `state` (a dict or None) drawn by the host renderer: rgb565 bytes, tight. `environment` names the theme (LUMILANG_THEME...)."""
    with tempfile.TemporaryDirectory() as work:
        document_path = Path(work) / "document.lumi.json"
        document_path.write_text(document if isinstance(document, str) else json.dumps(document))
        command = [str(binary), "--size", f"{width}x{height}", "--dpi", str(dpi), "--doc", str(document_path), "--raw", f"{work}/frame", "--no-tree"]
        command += ["--state", json.dumps(state)] if state else []
        command += ["--theme-msg", theme] if theme else []
        ran = subprocess.run(command, capture_output=True, text=True, timeout=300, env={**os.environ, **(environment or {})})
        raw = Path(f"{work}/frame-{width}x{height}.rgb")
        if ran.returncode or not raw.exists():
            raise Refused(f"the host renderer failed ({ran.returncode}): {(ran.stdout + ran.stderr)[-400:]}")
        return rgb565_of(raw.read_bytes())


PANEL_LAYERS = ("sys_console", "sys_fps")   # the panel's layers that draw over a document unasked: a control line, the FPS setting


def panel_layer_areas(renderer, width, height, dpi, environment=None):
    """Where each of PANEL_LAYERS draws at this size: the box of the pixels its document changes on an empty screen, laid out by the host."""
    blank = {"lumilang": 1, "id": "blank", "root": {"type": "col", "width": "fill", "height": "fill"}}
    empty = host_frame(renderer, blank, None, width, height, dpi, environment=environment)
    areas = []
    for name in PANEL_LAYERS:
        drawn = host_frame(renderer, (ROOT / "panel/main/screens" / f"{name}.lumi.json").read_text(), None, width, height, dpi, environment=environment)
        changed = [at // PIXEL_BYTES for at in range(0, len(drawn), PIXEL_BYTES) if drawn[at:at + PIXEL_BYTES] != empty[at:at + PIXEL_BYTES]]
        if changed:
            rows, columns = [at // width for at in changed], [at % width for at in changed]
            areas.append((min(columns), min(rows), max(columns), max(rows)))
    return areas


def newest_renderer():
    found = sorted((ROOT / "plugin/host/build/t2").glob("*/render"), key=lambda path: path.stat().st_mtime)
    if not found:
        raise Refused("no host renderer built: python3 plugin/host/harness.py render <plugin> --size WxH --no-tree, or --render PATH")
    return found[-1]


# ------------------------------------------------------------------------------------------ the pictures

def diff_picture(expected, actual):
    """RGB888 of the pixels where the two differ, red; the rest the expected picture dimmed to a quarter."""
    out = bytearray()
    for at in range(0, len(expected), 3):
        if expected[at:at + 3] == actual[at:at + 3]:
            out += bytes(value >> 2 for value in expected[at:at + 3])
        else:
            out += b"\xff\x00\x00"
    return bytes(out)


def write_band(directory, rectangle, expected, actual, note):
    """expected.png, actual.png, diff.png and said.json of one band (rgb565 bytes, tight rows of the rectangle)."""
    x1, y1, x2, y2 = rectangle
    width, height = x2 - x1 + 1, y2 - y1 + 1
    directory.mkdir(parents=True, exist_ok=True)
    wanted, got = rgb_of(expected), rgb_of(actual) if actual else None
    pictures = {"expected.png": wanted, "actual.png": got, "diff.png": diff_picture(wanted, got) if got else None}
    for name, rgb in pictures.items():
        if rgb:
            (directory / name).write_bytes(encode_png(width, height, rgb))
    differing = sum(1 for at in range(0, len(wanted), 3) if got and wanted[at:at + 3] != got[at:at + 3])
    (directory / "said.json").write_text(json.dumps({**note, "rectangle": list(rectangle), "differing_pixels": differing}, indent=1))
    return differing


# ------------------------------------------------------------------------------------------ the session

class Session:
    """One board: the document and state it was sent, the bands it said, and what to do with a band that differs."""

    def __init__(self, board, renderer, width, height, dpi, out, draw=host_frame):
        self.board, self.renderer, self.width, self.height, self.dpi, self.draw = board, renderer, width, height, dpi, draw
        self.document, self.state, self.theme = None, {}, None
        self.reported, self.environment, self.given_theme = None, {}, None   # the board's own theme report, and a --theme file
        self.panel_areas, self.tree = [], None   # boxes of the panel's own sys_* layers, from the last TREE
        self.bands = []
        self.out = Path(out) / board / time.strftime("%Y%m%dT%H%M%S")
        self.counts = {"compared": 0, "matched": 0, "differed": 0, "superseded": 0, "panel_layer": 0}
        self.written = 0

    def sent(self, kind, payload):
        """What `dn/lumilang/<kind>` carried: the document and the state replace, a patch merges into the state at its top level."""
        if kind == "doc":
            self.document = payload
        elif kind == "state":
            self.state = json.loads(payload) if payload else {}
        elif kind == "patch":
            self.state = {**self.state, **json.loads(payload)}
        elif kind == "theme":
            self.theme = payload or None

    def reported_theme(self, payload):
        """The board's `up/lumilang/theme` report: its theme id (direction-mode[-display]) and each token colour it was given, as a theme message."""
        try:
            report = json.loads(payload)
        except ValueError:
            return
        parts = str(report.get("theme", "")).split("-")
        if len(parts) < 2:
            return
        self.environment = {"LUMILANG_THEME": f"{parts[0]}-{parts[1]}", **({"LUMILANG_THEME_DISPLAY": parts[2]} if len(parts) > 2 else {})}
        colours = {name: pair[0] for name, pair in (report.get("walked") or {}).items() if isinstance(pair, list) and pair}
        self.reported = json.dumps({"mode": parts[1], **({"colors": colours} if colours else {})}, separators=(",", ":"))

    def heard(self, line):
        """One line of up/ctrl: a band is kept; a TREE answer's records in the panel's own layers become the areas not compared."""
        band = parse_json_line(line, "BAND")
        if band and "crc" in band:
            self.bands.append(band)
            return
        if line.startswith("@@TREE_BEGIN"):
            self.tree = []
        elif line.startswith("@@TREE_END") and self.tree is not None:
            self.panel_areas, self.tree = self.tree, None
        elif line.startswith("@@ERR TREE"):   # an image without the tree dump: the layers' boxes as the host lays them out
            self.panel_areas = panel_layer_areas(self.renderer, self.width, self.height, self.dpi, self.environment)
        elif self.tree is not None:
            row = parse_json_line(line, "W")
            if row and str(row.get("layer", "")).startswith("sys_") and row.get("depth", 0) > 0 and not row.get("hidden") and row.get("w", 0) > 0:
                self.tree.append((row["x"], row["y"], row["x"] + row["w"] - 1, row["y"] + row["h"] - 1))

    def settled(self, pull):
        """Compare the bands heard since the last settle; `pull(rectangle)` is a callable returning (rgb565 bytes or None, why)."""
        if not self.bands:
            return None
        bands, self.bands = self.bands, []
        if self.document is None:
            raise Refused("bands were heard before any document was seen on dn/lumilang/doc: start the watch before the board is sent one")
        theme = self.given_theme or self.theme or self.reported
        frame = self.draw(self.renderer, self.document, self.state, self.width, self.height, self.dpi, theme, self.environment)
        matching, differing, panel = compare_bands(bands, frame, self.width, self.panel_areas)
        self.counts["compared"] += len(matching) + len(differing)
        self.counts["matched"] += len(matching)
        self.counts["differed"] += len(differing)
        self.counts["panel_layer"] += len(panel)
        self.counts["superseded"] += len(bands) - len(matching) - len(differing) - len(panel)
        for found in differing:
            self.save(found, frame, pull)
        return matching, differing

    def save(self, found, frame, pull):
        frame_number, rectangle, board_crc, host_crc = found
        actual, why = pull(rectangle)
        if actual is not None and len(actual) != (rectangle[2] - rectangle[0] + 1) * (rectangle[3] - rectangle[1] + 1) * PIXEL_BYTES:
            actual, why = None, "the answer is not the rectangle asked for"
        self.written += 1
        note = {"board": self.board, "frame": frame_number, "streamed_crc": board_crc, "expected_crc": host_crc, "pulled": actual is not None, "why": why}
        if actual is not None:
            note["pulled_crc"] = fnv1a(actual)
            note["buffer_changed_since_stream"] = note["pulled_crc"] != board_crc
        write_band(self.out / f"band-{self.written:03d}", rectangle, rectangle_bytes(frame, self.width, rectangle), actual, note)


def halves(rectangle):
    """The rectangle cut in two, across its rows when it has more than one and across its columns otherwise."""
    x1, y1, x2, y2 = rectangle
    if y2 > y1:
        return [(x1, y1, x2, (y1 + y2) // 2), (x1, (y1 + y2) // 2 + 1, x2, y2)]
    return [(x1, y1, (x1 + x2) // 2, y2), ((x1 + x2) // 2 + 1, y1, x2, y2)]


def decoded_answer(lines, end):
    """The pixels a pull's chunks carry, held to the answer's own length and crc."""
    chunks = {}
    for line in lines:
        data = parse_json_line(line, "BANDDATA")
        if data:
            chunks[data["i"]] = data["d"]
    if sorted(chunks) != list(range(end["chunks"])):
        return None, f"chunks {sorted(chunks)} of {end['chunks']}"
    pixels = decode_pixels(b"".join(base64.b64decode(chunks[index]) for index in range(end["chunks"])), end["pixel_bytes"])
    if len(pixels) != end["raw"] or fnv1a(pixels) != end["crc"]:
        return None, "the answer does not decode to its own length and crc"
    return pixels, "ok"


def pulled_rectangle(channel, rectangle):
    """The pixels of one rectangle through `channel` (a callable taking a `BAND PULL` line and returning the answer's lines), halved while the module's cap refuses it."""
    x1, y1, x2, y2 = rectangle
    lines = channel(f"BAND PULL {x1} {y1} {x2} {y2}")
    ends = [found for found in (parse_json_line(line, "BANDEND") for line in lines) if found]
    if not ends:
        return None, "no @@BANDEND"
    if "err" not in ends[-1]:
        return decoded_answer(lines, ends[-1])
    if not any(text in ends[-1]["err"] for text in SPLIT_REFUSALS) or rectangle[:2] == rectangle[2:]:
        return None, ends[-1]["err"]
    parts = [pulled_rectangle(channel, half) for half in halves(rectangle)]
    failed = [part for part in parts if part[0] is None]
    return (failed[0] if failed else (b"".join(part[0] for part in parts), "in halves"))


# ------------------------------------------------------------------------------------------------ watch

def route(session, topic, text):
    """One message of the board's topics into the session; True for up/ctrl, where bands come."""
    if topic.endswith("/up/ctrl"):
        for line in text.splitlines():
            session.heard(line)
        return True
    if topic.endswith("/up/lumilang/theme"):
        session.reported_theme(text)
    elif "/dn/lumilang/" in topic:
        session.sent(topic.rsplit("/", 1)[1], text)
    return False


def settle(session, channel):
    """Compare the bands heard since the last settle, pulling and saving each that differs, and say what came of it."""
    try:
        result = session.settled(lambda rectangle: pulled_rectangle(channel, rectangle))
    except Refused as why:
        print(f"rendercheck: not compared: {why}", file=sys.stderr, flush=True)
        return
    if result:
        print(f"rendercheck: {len(result[0])} bands match, {len(result[1])} differ ({session.counts})", flush=True)
        for found in result[1]:
            print(f"  differs: frame {found[0]} {found[1]} board crc {found[2]}, host crc {found[3]} -> {session.out}", flush=True)


def follow(session, client, arguments):
    """Read the board's topics from `client` until --seconds, comparing each settled frame; the counts."""
    prefix = f"disp/{session.board}"
    for topic in (f"{prefix}/dn/lumilang/#", f"{prefix}/up/ctrl", f"{prefix}/up/lumilang/theme"):
        client.subscribe(topic)

    def channel(line, until="@@BANDEND"):
        client.publish(f"{prefix}/dn/ctrl", line)
        collected = []
        for topic, payload in client.poll(time.monotonic() + PULL_SECONDS):
            text = payload.decode("utf8", "replace")
            if route(session, topic, text):   # a band drawn while the answer comes is still a band
                collected += text.splitlines()
                if any(word in text for word in ((until,) if isinstance(until, str) else until)):
                    break
        return collected

    channel("BAND ON", until="@@BANDCFG")   # the module streams to the channel that asked
    tree_wanted = True   # the panel's own layers, asked again with each document
    last_heard, finish = None, time.monotonic() + arguments.seconds if arguments.seconds else None
    while finish is None or time.monotonic() < finish:
        for topic, payload in client.poll(time.monotonic() + 0.25):
            if route(session, topic, payload.decode("utf8", "replace")):
                last_heard = time.monotonic()
            tree_wanted = tree_wanted or topic.endswith("/dn/lumilang/doc")
        if last_heard and time.monotonic() - last_heard > arguments.settle:
            last_heard = None
            if tree_wanted:
                channel("TREE", until=("@@TREE_END", "@@ERR TREE"))
                tree_wanted = False
            settle(session, channel)
    return session.counts


def watch(arguments):
    import mqtt
    width, height = (int(part) for part in arguments.size.split("x"))
    session = Session(arguments.board, Path(arguments.render) if arguments.render else newest_renderer(), width, height, arguments.dpi, arguments.out)
    for kind, path in (("doc", arguments.doc), ("state", arguments.state)):
        if path:
            session.sent(kind, Path(path).read_text())
    session.given_theme = Path(arguments.theme).read_text() if arguments.theme else None
    client = mqtt.from_env()
    client.connect()
    print(json.dumps(follow(session, client, arguments)))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    follow = commands.add_parser("watch", help="read a board's stream from the broker and compare it")
    follow.add_argument("board", help="the board's id on the broker (disp/<id>/...)")
    follow.add_argument("--size", required=True, help="the board's logical screen, WIDTHxHEIGHT")
    follow.add_argument("--dpi", type=int, required=True, help="the density the board draws at (its diagonal and size decide it)")
    follow.add_argument("--render", help="the host harness binary (default: the newest built)")
    follow.add_argument("--out", default=str(ROOT / "reports" / "render-check"))
    follow.add_argument("--settle", type=float, default=SETTLE_SECONDS, help="seconds without a band before a frame counts as settled")
    follow.add_argument("--seconds", type=float, default=0, help="stop after this long (0: until ^C)")
    follow.add_argument("--doc", help="the document the board shows, for a login that cannot read dn/lumilang/ (a later dn/lumilang/doc replaces it)")
    follow.add_argument("--state", help="its state as a JSON file, with --doc")
    follow.add_argument("--theme", help="a theme message file (seed, mode, colors), over what the board reports on up/lumilang/theme")
    arguments = parser.parse_args(argv)
    try:
        return watch(arguments)
    except Refused as why:
        print(f"rendercheck: {why}", file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    sys.exit(main())
