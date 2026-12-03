#!/usr/bin/env python3
"""
Mock Sonos system -- multiple stateful fake ZonePlayers for ESP32 development.

Every behaviour documented in README.md was reproduced here and is covered by
test_conformance.py, so you can develop the whole controller without touching
real speakers. Byte shapes come from captures of a real ZPS21 (fixtures/).

WHAT IS SIMULATED (README finding -> behaviour)

  (1) SSDP loss on a playing speaker
      A zone whose state is PLAYING drops a configurable fraction of its
      M-SEARCH replies (--ssdp-drop, default 0.25), reproducing the measured
      75%-vs-100% response rate. Idle zones always answer.

  (2) Coordinator routing / (8) members report nothing
      Grouped members return state and their own volume, but an EMPTY title,
      position/duration of NOT_IMPLEMENTED, and TrackURI "x-rincon:<coord>".

  (3) Buffer sizes
      GetZoneGroupState and device_description.xml are full-length documents.

  (5) Double-escaped DIDL
      TrackMetaData is escaped DIDL-Lite whose <res> contains further
      escaped entities, exactly like the real device.

  (6) Three album-art schemes, incl. the progressive-JPEG trap
      Per-source art behaviour:
        spotify : absolute https i.scdn.co URL; size encoded in the id prefix
                  (640/300/64 all served); /getaa returns 404 for this source.
        radio   : absolute https imgix URL with ?w= and auto=format.
        audible : RELATIVE /getaa?s=1&u=... served by the player over plain
                  HTTP -- and it returns a genuine PROGRESSIVE JPEG, so a
                  TJpgDec-based decoder will fail exactly as it does live.
      The mock serves the real captured images from fixtures/.

  (9) Grouping via SetAVTransportURI
      "x-rincon:<uuid>" joins; BecomeCoordinatorOfStandaloneGroup leaves.

  (11) Relative + group volume
      SetRelativeVolume returns NewVolume and clamps 0..100 without faulting.
      GroupRenderingControl scales the whole group, preserving balance.

  Faults: HTTP 500 + UPnP errorCode 402 (bad args), 401 (unknown action),
  and 402 for a stale x-sonos-vli: session URI (what a dead Spotify Connect
  token does on real hardware).

Vendored from the Sonos reference implementation for plugin/test/test_sonos_app.py (PLG-125): fixtures read from
plugin/host/fixtures/sonos-remote, the SSDP port selectable.

Usage:
  python mock_sonos.py
  python mock_sonos.py --zones Testzimmer:1400,Muster:1401 --ssdp-drop 0
  python mock_sonos.py --source audible        # progressive-JPEG art path
  python mock_sonos.py --zones Muster:1400 --ssdp-same-source   # an emulated phone's search through the emulator's NAT
"""

import argparse
import os
import re
import socket
import socketserver
import struct
import sys
import threading
import time
import urllib.parse
import xml.etree.ElementTree as ElementTree
from http.server import BaseHTTPRequestHandler, HTTPServer

SERVER_HEADER = "Linux UPnP/1.0 Sonos/86.2-70230 (ZPS21)"
SSDP_ADDRESS = "239.255.255.250"
SSDP_PORT = 1900
# The repository's redacted captures of the same device (plugin/host/fixtures/sonos-remote).
FIXTURES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "host", "fixtures", "sonos-remote")

SERVICE_URNS = {  # namecheck: ok URN is UPnP's own term
    "/MediaRenderer/AVTransport/Control":
        "urn:schemas-upnp-org:service:AVTransport:1",
    "/MediaRenderer/RenderingControl/Control":
        "urn:schemas-upnp-org:service:RenderingControl:1",
    "/MediaRenderer/GroupRenderingControl/Control":
        "urn:schemas-upnp-org:service:GroupRenderingControl:1",
    "/DeviceProperties/Control":
        "urn:schemas-upnp-org:service:DeviceProperties:1",
    "/ZoneGroupTopology/Control":
        "urn:schemas-upnp-org:service:ZoneGroupTopology:1",
    "/MediaServer/ContentDirectory/Control":
        "urn:schemas-upnp-org:service:ContentDirectory:1",
}

# ---------------------------------------------------------------------------
# Sources. Each reproduces one real-world art scheme.
# ---------------------------------------------------------------------------

SPOTIFY_ART = "https://i.scdn.co/image/0000000000000000000000000000000000000000"  # namecheck: ok Spotify is the source's name

SOURCES = {
    # Spotify Connect: x-sonos-vli URIs, absolute HTTPS art, /getaa 404s.
    "spotify": {
        "uri_tmpl": ("x-sonos-vli:{uuid}:2,"
                     "spotify:00000000000000000000000000000000"),
        "art": SPOTIFY_ART,
        "art_relative": False,
        "getaa": False,            # returns 404, as measured
        "encoding": "baseline",    # measured: Spotify CDN serves baseline
        "tracks": [
            ("A Made-Up Test Track", "Test Artist",
             "A Made-Up Test Album With A Rather Long Title", 240, "getaa"),   # the player's own /getaa path, a JPEG
            ("Rock 'n' Roll & Rüben – Größe", "Mötley Test & Friends",
             "Another Made-Up Test Album", 270, "png"),   # an absolute address, a PNG
            ("Third Test Track", "Test Artist",
             "A Made-Up Test Album With A Rather Long Title", 300, "none"),   # no cover at all
        ],
    },
    # Sonos Radio: imgix art with ?w= and auto=format.
    "radio": {
        "uri_tmpl": "x-sonosapi-radio:sonos%3A100000?sid=303&flags=8296&sn=1",
        "art": ("https://sonosradio.imgix.net/station-images/"
                "00000000-0000-0000-0000-000000000000.jpeg"
                "?w=200&auto=format,compress"),
        "art_relative": False,
        "getaa": False,
        "encoding": "progressive",  # measured: imgix is progressive at ALL widths
        "tracks": [("Radio Test Song", "Test Artist", "", 200),
                   ("Radio Test Jingle", "Test Station", "", 180)],
    },
    # Audible: RELATIVE art served by the player, and it is progressive JPEG.
    "audible": {
        "uri_tmpl": ("x-sonosapi-hls-static:refchapter%3aB000000000_00000000"
                     "_en_000000_0000000?sid=239&flags=24616&sn=1"),
        "art": None,               # relative, generated per track
        "art_relative": True,
        "getaa": True,             # serves fixtures/art_progressive.jpg
        "encoding": "progressive",  # measured on the real device
        "tracks": [("Chapter 1", "Test Author", "", 600),
                   ("Chapter 2", "Test Author", "", 660)],
    },
}

FAVORITES = [
    ("Test Audiobooks", ""),
    ("Test Stations", ""),
    ("Test Line-In", "x-rincon-mp3radio://http://example.invalid/test.mp3.m3u"),
    ("Radio Test Jingle", "x-sonosapi-radio:sonos%3A100000?sid=303&flags=8296&sn=1"),
]


def escape_xml(value):
    return (str(value).replace("&", "&amp;").replace("<", "&lt;")
            .replace(">", "&gt;").replace('"', "&quot;"))


def clock_text(seconds):
    seconds = max(0, int(seconds))
    return "{0}:{1:02d}:{2:02d}".format(
        seconds // 3600, (seconds % 3600) // 60, seconds % 60)


def parse_clock(text):
    parts = [int(part) for part in text.split(":")]
    while len(parts) < 3:
        parts.insert(0, 0)
    return parts[0] * 3600 + parts[1] * 60 + parts[2]


def read_fixture(name):
    path = os.path.join(FIXTURES, name)
    if not os.path.exists(path):
        return None
    with open(path, "rb") as fixture_file:
        return fixture_file.read()


# ---------------------------------------------------------------------------
# State
# ---------------------------------------------------------------------------

class Zone(object):
    """One virtual speaker."""

    def __init__(self, name, uuid, ip, port, volume, source,
                 offline_art=False):
        self.name = name
        self.uuid = uuid
        self.ip = ip
        self.port = port
        self.volume = volume
        self.mute = False
        self.state = "PLAYING"
        self.index = 0
        self.source = source
        self.offline_art = offline_art
        self.coordinator = uuid      # own uuid == standalone
        self._base = 0.0
        self._since = time.time()

    # -- source helpers --------------------------------------------------
    @property
    def profile(self):
        return SOURCES[self.source]

    def track(self):
        track = self.profile["tracks"][self.index % len(self.profile["tracks"])]
        return {"title": track[0], "artist": track[1], "album": track[2], "duration": track[3], "art": track[4] if len(track) > 4 else ""}

    def track_uri(self):
        return self.profile["uri_tmpl"].format(uuid=self.uuid)

    def art_uri(self):
        kind = self.track()["art"]
        if kind == "none":
            return ""
        if kind in ("jpeg", "png"):
            return "http://{0}:{1}/mockart?kind={2}".format(self.ip, self.port, kind)
        if self.profile["art_relative"] or kind == "getaa":
            return "/getaa?s=1&u=" + urllib.parse.quote(
                self.track_uri(), safe="")
        if self.offline_art:
            # Serve the CDN stand-in locally so tests need no internet.
            # kind matches what the real CDN returns for this source.
            return "http://{0}:{1}/mockart?kind={2}".format(
                self.ip, self.port, self.profile["encoding"])
        return self.profile["art"]

    # -- position --------------------------------------------------------
    def position(self):
        if self.state == "PLAYING":
            position = self._base + (time.time() - self._since)
        else:
            position = self._base
        duration = self.track()["duration"]
        if position >= duration:
            self.advance(1)
            return 0.0
        return max(0.0, position)

    def freeze(self):
        self._base = self.position()
        self._since = time.time()

    def advance(self, delta):
        self.index = (self.index + delta) % len(self.profile["tracks"])
        self._base = 0.0
        self._since = time.time()

    # -- transport -------------------------------------------------------
    def play(self):
        if self.state != "PLAYING":
            self._since = time.time()
            self.state = "PLAYING"

    def pause(self):
        if self.state == "PLAYING":
            self.freeze()
        self.state = "PAUSED_PLAYBACK"

    def stop(self):
        if self.state == "PLAYING":
            self.freeze()
        self._base = 0.0
        self._since = time.time()
        self.state = "STOPPED"

    def seek(self, seconds):
        self._base = max(0, min(self.track()["duration"], seconds))
        self._since = time.time()

    @property
    def is_member(self):
        return self.coordinator != self.uuid


class System(object):
    """All zones, plus grouping. One lock guards everything."""

    def __init__(self):
        self.lock = threading.Lock()
        self.zones = {}          # uuid -> Zone

    def add(self, zone):
        self.zones[zone.uuid] = zone

    def by_uuid(self, uuid):
        return self.zones.get(uuid)

    def group_members(self, coordinator_uuid):
        return [z for z in self.zones.values() if z.coordinator == coordinator_uuid]

    def groups(self):
        coordinators = {}
        for z in self.zones.values():
            coordinators.setdefault(z.coordinator, []).append(z)
        return coordinators


# ---------------------------------------------------------------------------
# XML builders
# ---------------------------------------------------------------------------

def didl(zone):  # namecheck: ok DIDL-Lite is UPnP's metadata format
    """Escaped DIDL-Lite, with further-escaped entities inside <res>."""
    track = zone.track()
    resource_uri = zone.track_uri().replace("&", "&amp;")   # the double escape
    art = zone.art_uri() or ""
    inner = (
        '<DIDL-Lite xmlns:dc="http://purl.org/dc/elements/1.1/" '
        'xmlns:upnp="urn:schemas-upnp-org:metadata-1-0/upnp/" '
        'xmlns:r="urn:schemas-rinconnetworks-com:metadata-1-0/" '
        'xmlns="urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/">'
        '<item id="-1" parentID="-1" restricted="true">'
        '<res protocolInfo="sonos.com-http:*:audio/mpeg:*" duration="{duration}">{resource}</res>'
        '<r:streamContent></r:streamContent><r:radioShowMd></r:radioShowMd>'
        '<upnp:albumArtURI>{art}</upnp:albumArtURI>'
        '<dc:title>{title}</dc:title>'
        '<upnp:class>object.item.audioItem.musicTrack</upnp:class>'
        '<dc:creator>{artist}</dc:creator>'
        '<upnp:album>{album}</upnp:album>'
        '<upnp:originalTrackNumber>1</upnp:originalTrackNumber>'
        '</item></DIDL-Lite>'
    ).format(duration=clock_text(track["duration"]), resource=escape_xml(resource_uri), art=escape_xml(art),
             title=escape_xml(track["title"]), artist=escape_xml(track["artist"]),
             album=escape_xml(track["album"]))
    return escape_xml(inner)


def envelope(action, urn, fields):  # namecheck: ok URN is UPnP's own term
    body = "".join("<{0}>{1}</{0}>".format(key, value) for key, value in fields)
    return (
        '<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
        's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/">'
        "<s:Body>"
        '<u:{0}Response xmlns:u="{1}">{2}</u:{0}Response>'.format(
            action, urn, body) +
        "</s:Body></s:Envelope>"
    )


def fault(code=402):
    return (
        '<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
        's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/">'
        "<s:Body><s:Fault><faultcode>s:Client</faultcode>"
        "<faultstring>UPnPError</faultstring><detail>"
        '<UPnPError xmlns="urn:schemas-upnp-org:control-1-0">'
        "<errorCode>{0}</errorCode></UPnPError>"
        "</detail></s:Fault></s:Body></s:Envelope>".format(code)
    )


DEVICE_DESCRIPTION = """<?xml version="1.0" encoding="utf-8"?>
<root xmlns="urn:schemas-upnp-org:device-1-0">
<specVersion><major>1</major><minor>0</minor></specVersion>
<device>
<deviceType>urn:schemas-upnp-org:device:ZonePlayer:1</deviceType>
<friendlyName>{ip} - Sonos Mock</friendlyName>
<manufacturer>Sonos, Inc.</manufacturer>
<modelNumber>ZPS21</modelNumber>
<modelDescription>Mock Sonos ZonePlayer</modelDescription>
<modelName>Mock Bookshelf</modelName>
<softwareVersion>86.2-70230</softwareVersion>
<hardwareVersion>1.20.1.6-2.1</hardwareVersion>
<UDN>uuid:{uuid}</UDN>
<roomName>{name}</roomName>
<displayName>Mock</displayName>
</device>
</root>
"""


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    system = None
    zone = None
    verbose = True

    def log_message(self, format, *args):
        if self.verbose:
            sys.stderr.write("  [{0}] {1}\n".format(self.zone.name, format % args))

    def _send(self, body, status=200, content_type='text/xml; charset="utf-8"'):
        data = body.encode("utf-8") if isinstance(body, str) else body
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Server", SERVER_HEADER)
        self.send_header("EXT", "")
        self.end_headers()
        self.wfile.write(data)

    # -- GET -------------------------------------------------------------
    def do_GET(self):
        z = self.zone
        if self.path.startswith("/xml/device_description.xml"):
            self._send(DEVICE_DESCRIPTION.format(
                ip=z.ip, uuid=z.uuid, name=escape_xml(z.name)))
            return

        if self.path.startswith("/getaa"):
            # README finding 6c: only queue/service sources are proxied.
            if not (z.profile["getaa"] or z.track()["art"] == "getaa"):
                self._send(b"", status=404, content_type="text/html")
                return
            image = read_fixture("art_square.jpg" if z.track()["art"] == "getaa" else "art_progressive.jpg")
            if image is None:
                self._send(b"", status=404, content_type="text/html")
                return
            self._send(image, content_type="image/jpeg")
            return

        if self.path.startswith("/mockart"):
            # Stand-in for the external CDN, so tests need no internet.
            query = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
            kind = (query.get("kind") or ["baseline"])[0]
            image = read_fixture({"baseline": "art_baseline.jpg", "jpeg": "art_square.jpg", "png": "art_square.png"}
                                 .get(kind, "art_progressive.jpg"))
            self._send(image or b"", status=200 if image else 404,
                       content_type="image/png" if kind == "png" else "image/jpeg")
            return

        self._send("<html>Not Found</html>", status=404, content_type="text/html")

    # -- POST ------------------------------------------------------------
    def do_POST(self):
        urn = SERVICE_URNS.get(self.path)  # namecheck: ok URN is UPnP's own term
        if urn is None:
            self._send("<html>Not Found</html>", status=404, content_type="text/html")
            return
        length = int(self.headers.get("Content-Length", 0))
        raw = self.rfile.read(length).decode("utf-8", "replace")
        soap_action = self.headers.get("SOAPACTION", "").strip('"')
        action = soap_action.split("#")[-1] if "#" in soap_action else ""
        args = self._parse_args(raw, action)

        if self.verbose:
            sys.stderr.write("  [{0}] {1} {2}\n".format(
                self.zone.name, action, args or ""))

        try:
            fields = self._dispatch(action, args)
        except ValueError as error:
            self._send(fault(int(str(error)) if str(error).isdigit() else 402),
                       status=500)
            return
        if fields is None:
            self._send(fault(401), status=500)
            return
        self._send(envelope(action, urn, fields))

    @staticmethod
    def _parse_args(raw, action):
        args = {}
        try:
            root = ElementTree.fromstring(raw)
        except ElementTree.ParseError:
            return args
        for element in root.iter():
            if element.tag.endswith("}" + action) or element.tag.endswith(action):
                for child in element:
                    args[child.tag.split("}")[-1]] = child.text or ""
        return args

    # -- action dispatch -------------------------------------------------
    def _dispatch(self, action, args):
        system, z = self.system, self.zone
        with system.lock:
            coordinator = system.by_uuid(z.coordinator) or z

            # ---------------- AVTransport ----------------
            if action == "GetTransportInfo":
                return [("CurrentTransportState", coordinator.state),
                        ("CurrentTransportStatus", "OK"),
                        ("CurrentSpeed", "1")]

            if action == "GetPositionInfo":
                # README finding 8: a MEMBER exposes no track metadata.
                if z.is_member:
                    return [("Track", "0"),
                            ("TrackDuration", "NOT_IMPLEMENTED"),
                            ("TrackMetaData", ""),
                            ("TrackURI", "x-rincon:{0}".format(z.coordinator)),
                            ("RelTime", "NOT_IMPLEMENTED"),
                            ("AbsTime", "NOT_IMPLEMENTED"),
                            ("RelCount", "2147483647"),
                            ("AbsCount", "2147483647")]
                position = z.position()
                track = z.track()
                return [("Track", str(z.index + 1)),
                        ("TrackDuration", clock_text(track["duration"])),
                        ("TrackMetaData", didl(z)),
                        ("TrackURI", escape_xml(z.track_uri())),
                        ("RelTime", clock_text(position)),
                        ("AbsTime", "NOT_IMPLEMENTED"),
                        ("RelCount", "2147483647"),
                        ("AbsCount", "2147483647")]

            if action == "GetMediaInfo":
                return [("NrTracks", str(len(z.profile["tracks"]))),
                        ("MediaDuration", "NOT_IMPLEMENTED"),
                        ("CurrentURI", "x-rincon-queue:{0}#0".format(z.uuid)),
                        ("CurrentURIMetaData", ""),
                        ("NextURI", ""), ("NextURIMetaData", ""),
                        ("PlayMedium", "NETWORK"),
                        ("RecordMedium", "NOT_IMPLEMENTED"),
                        ("WriteStatus", "NOT_IMPLEMENTED")]

            if action in ("Play", "Pause", "Stop", "Next", "Previous"):
                # Transport commands act on the group coordinator.
                target = coordinator
                if action == "Play":
                    target.play()
                elif action == "Pause":
                    target.pause()
                elif action == "Stop":
                    target.stop()
                elif action == "Next":
                    target.position()
                    target.advance(1)
                else:
                    target.position()
                    target.advance(-1)
                return []

            if action == "Seek":
                target = args.get("Target", "")
                if not re.match(r"^\d+:\d{2}:\d{2}$", target):
                    raise ValueError("402")
                coordinator.seek(parse_clock(target))
                return []

            if action == "SetAVTransportURI":
                uri = args.get("CurrentURI", "")
                # README finding 9: grouping rides on SetAVTransportURI.
                if uri.startswith("x-rincon:"):
                    target_uuid = uri.split(":", 1)[1]
                    if target_uuid not in system.zones or target_uuid == z.uuid:
                        raise ValueError("402")
                    z.coordinator = target_uuid
                    return []
                # A stale Spotify Connect session token faults with 402,
                # exactly as observed on real hardware.
                if uri.startswith("x-sonos-vli:"):
                    raise ValueError("402")
                if uri.startswith("x-sonos-spotify:"):
                    raise ValueError("402")
                return []

            if action == "BecomeCoordinatorOfStandaloneGroup":
                z.coordinator = z.uuid
                z.stop()
                return []

            # ---------------- RenderingControl ----------------
            if action == "GetVolume":
                return [("CurrentVolume", str(z.volume))]

            if action == "SetVolume":
                volume = args.get("DesiredVolume", "")
                if not volume.lstrip("-").isdigit() or not 0 <= int(volume) <= 100:
                    raise ValueError("402")
                z.volume = int(volume)
                return []

            if action == "SetRelativeVolume":
                # README finding 11: clamps on device, returns NewVolume.
                adjustment = args.get("Adjustment", "0")
                try:
                    adjustment = int(adjustment)
                except ValueError:
                    raise ValueError("402") from None
                z.volume = max(0, min(100, z.volume + adjustment))
                return [("NewVolume", str(z.volume))]

            if action == "GetMute":
                return [("CurrentMute", "1" if z.mute else "0")]

            if action == "SetMute":
                z.mute = args.get("DesiredMute", "0") == "1"
                return []

            # ---------------- GroupRenderingControl ----------------
            members = system.group_members(z.coordinator)

            if action == "GetGroupVolume":
                average = sum(member.volume for member in members) // max(1, len(members))
                return [("CurrentVolume", str(average))]

            if action == "SetGroupVolume":
                want = args.get("DesiredVolume", "")
                if not want.lstrip("-").isdigit() or not 0 <= int(want) <= 100:
                    raise ValueError("402")
                want = int(want)
                current = sum(member.volume for member in members) // max(1, len(members))
                delta = want - current
                for member in members:                 # preserve relative balance
                    member.volume = max(0, min(100, member.volume + delta))
                return []

            if action == "SetRelativeGroupVolume":
                try:
                    adjustment = int(args.get("Adjustment", "0"))
                except ValueError:
                    raise ValueError("402") from None
                for member in members:
                    member.volume = max(0, min(100, member.volume + adjustment))
                average = sum(member.volume for member in members) // max(1, len(members))
                return [("NewVolume", str(average))]

            # ---------------- DeviceProperties ----------------
            if action == "GetZoneAttributes":
                return [("CurrentZoneName", escape_xml(z.name)),
                        ("CurrentIcon", ""),
                        ("CurrentConfiguration", "1"),
                        ("CurrentTargetRoomName", "")]

            # ---------------- ZoneGroupTopology ----------------
            if action == "GetZoneGroupState":
                out = ["<ZoneGroupState><ZoneGroups>"]
                for coordinator_uuid, zones in system.groups().items():
                    out.append('<ZoneGroup Coordinator="{0}" ID="{0}:1">'
                               .format(coordinator_uuid))
                    for member in zones:
                        out.append(
                            '<ZoneGroupMember UUID="{uuid}" '
                            'Location="http://{ip}:{port}/xml/'
                            'device_description.xml" ZoneName="{name}" '
                            'SoftwareVersion="86.2-70230" Configuration="1" '
                            'Invisible="0" IsZoneBridge="0"/>'.format(
                                uuid=member.uuid, ip=member.ip, port=member.port,
                                name=escape_xml(member.name)))
                    out.append("</ZoneGroup>")
                out.append("</ZoneGroups></ZoneGroupState>")
                return [("ZoneGroupState", escape_xml("".join(out)))]

            # ---------------- ContentDirectory ----------------
            if action == "Browse":
                object_id = args.get("ObjectID", "")
                items = FAVORITES if object_id == "FV:2" else []
                didl_out = ['<DIDL-Lite '  # namecheck: ok DIDL-Lite is UPnP's metadata format
                            'xmlns:dc="http://purl.org/dc/elements/1.1/" '
                            'xmlns:upnp="urn:schemas-upnp-org:'
                            'metadata-1-0/upnp/" '
                            'xmlns="urn:schemas-upnp-org:'
                            'metadata-1-0/DIDL-Lite/">']
                for index, (title, resource) in enumerate(items):
                    didl_out.append(
                        '<item id="FV:2/{0}" parentID="FV:2" restricted="true">'
                        "<dc:title>{1}</dc:title>"
                        "<res>{2}</res></item>".format(index, escape_xml(title), escape_xml(resource)))
                didl_out.append("</DIDL-Lite>")
                return [("Result", escape_xml("".join(didl_out))),
                        ("NumberReturned", str(len(items))),
                        ("TotalMatches", str(len(items))),
                        ("UpdateID", "1")]

        return None


class ThreadedHTTPServer(socketserver.ThreadingMixIn, HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def make_handler(system, zone, verbose):
    return type("ZoneHandler", (Handler,),
                {"system": system, "zone": zone, "verbose": verbose})


# ---------------------------------------------------------------------------
# SSDP, with the measured loss behaviour
# ---------------------------------------------------------------------------

def ssdp_responder(system, stop_event, drop_rate, verbose, port=SSDP_PORT, same_source=False):
    udp_socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp_socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        udp_socket.bind(("", port))
    except OSError as error:
        sys.stderr.write(
            "  [ssdp] cannot bind :1900 ({0}) -- discovery disabled.\n"
            "         On Windows the 'SSDP Discovery' service owns this port.\n"
            "         Address the mock directly by IP, or use --no-ssdp.\n"
            .format(error))
        return
    membership_request = struct.pack("4sl", socket.inet_aton(SSDP_ADDRESS), socket.INADDR_ANY)
    udp_socket.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, membership_request)
    udp_socket.settimeout(1.0)
    sys.stderr.write("  [ssdp] listening on :1900 (drop rate for PLAYING "
                     "zones: {0:.0%})\n".format(drop_rate))

    counter = 0
    senders = {}
    while not stop_event.is_set():
        try:
            data, address = udp_socket.recvfrom(2048)
        except socket.timeout:
            continue
        except OSError:
            break
        text = data.decode("utf-8", "replace")
        if not text.startswith("M-SEARCH"):
            continue
        if "ZonePlayer:1" not in text and "ssdp:all" not in text:
            continue
        for z in list(system.zones.values()):
            # README finding 1: a PLAYING zone drops a fraction of replies.
            if z.state == "PLAYING" and drop_rate > 0:
                counter += 1
                if (counter * 0.9999) % (1.0 / drop_rate) < 1.0:
                    if verbose:
                        sys.stderr.write(
                            "  [ssdp] dropping reply for {0} (PLAYING)\n"
                            .format(z.name))
                    continue
            reply = (
                "HTTP/1.1 200 OK\r\n"
                "CACHE-CONTROL: max-age = 1800\r\n"
                "EXT:\r\n"
                "LOCATION: http://{ip}:{port}/xml/device_description.xml\r\n"
                "SERVER: {server}\r\n"
                "ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\n"
                "USN: uuid:{uuid}::urn:schemas-upnp-org:device:ZonePlayer:1\r\n"
                "\r\n"
            ).format(ip=z.ip, port=z.port, server=SERVER_HEADER, uuid=z.uuid)
            # Each speaker answers from a socket of its own, as each real one has its own address.
            if same_source:
                udp_socket.sendto(reply.encode(), address)
                continue
            if z.uuid not in senders:
                senders[z.uuid] = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            senders[z.uuid].sendto(reply.encode(), address)
    udp_socket.close()


def local_ip():
    udp_socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        udp_socket.connect(("8.8.8.8", 80))
        return udp_socket.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        udp_socket.close()


def main():
    parser = argparse.ArgumentParser(description="Mock Sonos system")
    parser.add_argument("--zones", default="Testzimmer:1400",
                    help="comma list of Name:port")
    parser.add_argument("--source", default="spotify",
                    choices=sorted(SOURCES), help="art/URI scheme to emulate")
    parser.add_argument("--volume", type=int, default=23)
    parser.add_argument("--ip", default=None)
    parser.add_argument("--ssdp-drop", type=float, default=0.25,
                    help="reply-drop rate for PLAYING zones (0 disables)")
    parser.add_argument("--offline-art", action="store_true",
                    help="serve CDN art locally so tests need no internet")
    parser.add_argument("--no-ssdp", action="store_true")
    parser.add_argument("--ssdp-port", type=int, default=SSDP_PORT, help="the M-SEARCH port (a test's own, not 1900)")
    parser.add_argument("--ssdp-same-source", action="store_true",
                    help="answer every search from the responder's own socket: an emulator's NAT passes a reply only from the address and port the search went to, and an app then hears one speaker")
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()

    try:
        sys.stdout.reconfigure(encoding="utf-8")
        sys.stderr.reconfigure(encoding="utf-8")
    except Exception:
        pass

    ip = args.ip or local_ip()
    system = System()
    servers = []

    for index, zone_description in enumerate(args.zones.split(",")):
        name, _, port = zone_description.partition(":")
        port = int(port or 1400 + index)
        uuid = "RINCON_MOCK{0:012d}01400".format(index + 1)
        z = Zone(name.strip(), uuid, ip, port, args.volume, args.source,
                 offline_art=args.offline_art)
        system.add(z)
        httpd = ThreadedHTTPServer(
            ("0.0.0.0", port), make_handler(system, z, not args.quiet))
        servers.append(httpd)
        print("zone {0!r}  http://{1}:{2}  uuid={3}".format(
            z.name, ip, port, uuid))

    print("source profile: {0}   (art: {1})".format(
        args.source,
        "relative /getaa, PROGRESSIVE jpeg" if SOURCES[args.source]["getaa"]
        else "absolute https, /getaa 404s"))
    print("try: python sonos.py status 127.0.0.1")

    stop_event = threading.Event()
    for httpd in servers:
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
    if not args.no_ssdp:
        threading.Thread(
            target=ssdp_responder,
            args=(system, stop_event, args.ssdp_drop, not args.quiet, args.ssdp_port, args.ssdp_same_source),
            daemon=True).start()

    try:
        while True:
            time.sleep(0.5)
    except KeyboardInterrupt:
        print("\nshutting down")
    finally:
        stop_event.set()
        for httpd in servers:
            httpd.shutdown()


if __name__ == "__main__":
    main()
