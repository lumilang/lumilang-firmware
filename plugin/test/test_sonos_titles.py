#!/usr/bin/env python3
"""test_sonos_titles - what plugin/plugins/sonos-app puts on its screen from real-shaped answers of a speaker (PLG-125).

The script runs under a stand-in `lumilang`. Its xml.stream is expat behind the path rules xml_stream documents (local
names, an element's own text, entities resolved, a value over the scratch cut and flagged); its http answers SOAP
replies built as a Sonos builds them (the recorded GetPositionInfo envelope of plugin/host/fixtures/sonos-remote, with its
TrackMetaData replaced by DIDL-Lite escaped once more), and its picture calls take what the app feeds them. The shapes:
escaped metadata, a relative and an absolute cover address, no cover, no title, unicode, an apostrophe, an ampersand and
angle brackets in a title, a radio's stream line, line-in, a grouped member, a cut DIDL. DIDL shapes follow SoCo's
get_current_track_info (soco/core.py) and the recording. The room tiles come from searches that each hear some of the
speakers, a stereo pair, and a pull on the list (PLG-125, UI-207). Then each rule is broken in a copy of the script and
the suite must go red.

    python3 plugin/test/test_sonos_titles.py               run, then break
    python3 plugin/test/test_sonos_titles.py --no-mutate   run only
    SONOS_APP=path python3 plugin/test/test_sonos_titles.py --no-mutate   another copy of the script

@req PLG-125
"""
import contextlib
import io
import os
import sys
import tempfile
import types
import re
import xml.parsers.expat
from pathlib import Path
from xml.sax.saxutils import escape

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
APP = Path(os.environ.get("SONOS_APP") or ROOT / "plugin" / "plugins" / "sonos-app" / "sonos_app.py")
FIXTURES = ROOT / "plugin" / "host" / "fixtures" / "sonos-remote"
RECORDED_REPLY = (FIXTURES / "AVTransport.GetPositionInfo.xml").read_text()
JPEG = (FIXTURES / "art_square.jpg").read_bytes()
HOST, COORDINATOR_HOST = "192.0.2.7:1400", "192.0.2.8:1400"
METADATA_OPEN = ('<DIDL-Lite xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:upnp="urn:schemas-upnp-org:metadata-1-0/upnp/" '
             'xmlns:r="urn:schemas-rinconnetworks-com:metadata-1-0/" xmlns="urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/">')
failures = []


quiet = [False]   # a broken copy's run says nothing but its verdict


def check(what, held, detail=""):
    if not quiet[0]:
        print(f"  {'ok  ' if held else 'FAIL'}  {what}{'' if held else f' ({detail})'}", file=sys.__stdout__)
    if not held:
        failures.append(what)


def track_metadata(title=None, artist=None, album=None, art=None, stream="", station=None):
    """DIDL-Lite as a speaker writes it: its element order, every text escaped as XML text, empty elements kept."""
    fields = ['<res protocolInfo="sonos.com-http:*:audio/mpeg:*" duration="0:03:12">x-sonos-http:track%3a1.mp3?sid=11&amp;flags=8224&amp;sn=1</res>',
              f'<r:streamContent>{escape(stream)}</r:streamContent><r:radioShowMd></r:radioShowMd>']
    if art is not None:
        fields.append(f"<upnp:albumArtURI>{escape(art)}</upnp:albumArtURI>")
    if title is not None:
        fields.append(f"<dc:title>{escape(title if station is None else station)}</dc:title>")
    fields.append("<upnp:class>object.item.audioItem.musicTrack</upnp:class>")
    if artist is not None:
        fields.append(f"<dc:creator>{escape(artist)}</dc:creator>")
    if album is not None:
        fields.append(f"<upnp:album>{escape(album)}</upnp:album>")
    return f'{METADATA_OPEN}<item id="-1" parentID="-1" restricted="true">{"".join(fields)}</item></DIDL-Lite>'


def position_reply(metadata, duration="0:03:12", uri="x-sonos-http:track%3a1.mp3", elapsed="0:01:02"):
    """The recorded envelope with this metadata, escaped once more as it travels inside the SOAP body."""
    reply = RECORDED_REPLY
    start, end = reply.index("<TrackMetaData>") + 15, reply.index("</TrackMetaData>")
    reply = reply[:start] + escape(metadata, {'"': "&quot;"}) + reply[end:]
    for name, value in (("TrackDuration", duration), ("TrackURI", uri), ("RelTime", elapsed)):
        first = reply.index(f"<{name}>") + len(name) + 2
        reply = reply[:first] + escape(value) + reply[reply.index(f"</{name}>"):]
    return reply


def simple_reply(action, name, value):
    return (f'<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"><s:Body><u:{action}Response xmlns:u="x">'
            f"<{name}>{value}</{name}></u:{action}Response></s:Body></s:Envelope>")


class Stream:
    """lumilang.xml.stream: expat, for the paths the app asks for, `*[local-name()='n']` steps (test_xml_xpath.py holds the panel's reader)."""

    def __init__(self, paths, scratch=1024, resolve_entities=True):
        self.paths = [re.findall(r"/\*\[local-name\(\)='([^']+)'\]", path) for path in paths]
        assert paths == ["".join(f"/*[local-name()='{name}']" for name in path) for path in self.paths], paths
        self.scratch, self.resolve = scratch, resolve_entities
        self.found, self.stack, self.text = [], [], []
        self.parser = xml.parsers.expat.ParserCreate()
        self.parser.StartElementHandler = lambda name, _: (self.stack.append(name.split(":")[-1].split(" ")[-1]), self.text.append([]))
        self.parser.EndElementHandler = self.close_element
        self.parser.CharacterDataHandler = lambda data: self.text[-1].append(data)

    def close_element(self, _):
        value = "".join(self.text.pop())
        for index, path in enumerate(self.paths):
            if path == self.stack:
                raw = value.encode()
                self.found.append((index, raw[:self.scratch].decode(errors="ignore"), len(raw) > self.scratch))
        self.stack.pop()

    def feed(self, chunk):
        data = chunk.encode() if isinstance(chunk, str) else chunk
        if not self.resolve:   # a parser that leaves entities as they came
            data = data.replace(b"&amp;", b"&amp;amp;").replace(b"&lt;", b"&amp;lt;").replace(b"&gt;", b"&amp;gt;").replace(b"&quot;", b"&amp;quot;")
        self.found = []
        try:
            self.parser.Parse(data, False)
        except xml.parsers.expat.ExpatError as error:
            raise ValueError(f"xml: the document is malformed ({error})") from error
        return self.found

    def end(self):
        try:
            self.parser.Parse(b"", True)
        except xml.parsers.expat.ExpatError as error:
            raise ValueError(f"xml: the document ends unfinished ({error})") from error

    def close(self):
        pass


class Response:
    def __init__(self, status, body, length=None):
        self.status, self.body, self.length = status, body, len(body) if length is None else length

    def read(self, count=1024):
        chunk, self.body = self.body[:min(count, 1024)], self.body[min(count, 1024):]
        return chunk

    def close(self):
        pass


class Speakers:
    """The network the script sees: speakers by address, each answering SOAP actions and serving its description and cover."""

    def __init__(self, resolve_entities=True):
        self.rooms, self.answers, self.requests, self.covers = {}, {}, [], {}
        self.resolve = resolve_entities

    def add(self, host, room, uuid, **answers):
        self.rooms[host] = (room, uuid)
        self.answers[host] = {"GetTransportInfo": simple_reply("GetTransportInfo", "CurrentTransportState", "PLAYING"),
                              "GetVolume": simple_reply("GetVolume", "CurrentVolume", "23"), **answers}

    def request(self, method, url, headers=None, body=None, auth=None, timeout_ms=15000):  # namecheck: ok the plugin http API names this parameter auth
        self.requests.append((method, url))
        host, _, path = url[7:].partition("/") if url.startswith("http://") else (url[8:].partition("/"))
        if method == "POST":
            action = headers["SOAPACTION"].strip('"').split("#")[1]
            return Response(200, self.answers[host][action].encode())
        if path.startswith("xml/device_description"):
            room, uuid = self.rooms[host]
            return Response(200, f"<root><device><roomName>{room}</roomName><UDN>uuid:{uuid}</UDN></device></root>".encode())
        cover = self.covers.get(url)
        return Response(404, b"") if cover is None else Response(*cover)


class Heard:
    """What each search hears, in turn: a list of speaker addresses per search, none once they run out."""

    def __init__(self, rounds):
        self.rounds = rounds

    def search(self, *_):
        return [(f"http://{host}/xml/device_description.xml",) for host in (self.rounds.pop(0) if self.rounds else [])]


def start(speakers, pictures=True, heard=None):
    """The script run to its first refresh against `speakers`, every search hearing all of them unless `heard` says what
    each one hears: (its namespace, the document's keys, the pictures shown)."""
    keys, shown = {}, []
    lumilang = types.ModuleType("lumilang")
    lumilang.get, lumilang.set = keys.get, lambda **values: keys.update(values)
    lumilang.on = lumilang.every = lambda *_: None
    everyone = lambda *_: [(f"http://{host}/xml/device_description.xml",) for host in sorted(speakers.rooms)]
    lumilang.ssdp = types.SimpleNamespace(search=heard.search if heard else everyone)
    lumilang.xml = types.SimpleNamespace(stream=lambda paths, scratch=1024: Stream(paths, scratch, speakers.resolve))
    lumilang.http = types.SimpleNamespace(request=speakers.request)
    if pictures:
        fed = []
        lumilang.picture_reset = fed.clear
        lumilang.picture_feed = fed.append
        lumilang.picture_wanted = lambda link: True
        lumilang.picture_show = lambda link: shown.append(b"".join(fed)) or 1
    sys.modules["lumilang"] = lumilang
    namespace = {}
    try:
        exec(compile(APP.read_text(), str(APP), "exec"), namespace)
    finally:
        del sys.modules["lumilang"]
    return namespace, keys, shown


def one_room(metadata, covers=None, state="PLAYING", **position):
    speakers = Speakers()
    speakers.add(HOST, "Muster", "RINCON_MUSTER", GetPositionInfo=position_reply(metadata, **position),
                 GetTransportInfo=simple_reply("GetTransportInfo", "CurrentTransportState", state))
    speakers.covers.update(covers or {})
    return speakers


def shows(what, metadata, expected, **options):
    """The keys the document gets for one reply."""
    speakers = one_room(metadata, options.pop("covers", None), options.pop("state", "PLAYING"), **options)
    _, keys, _ = start(speakers)
    seen = {name: keys.get(name) for name in expected}
    check(what, seen == expected, f"{seen} != {expected}")
    return speakers


def suite():
    recorded = RECORDED_REPLY[RECORDED_REPLY.index("<TrackMetaData>") + 15:RECORDED_REPLY.index("</TrackMetaData>")]
    recorded = recorded.replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", '"').replace("&amp;", "&")
    cover_url = "https://i.scdn.co/image/0000000000000000000000000000000000000000"
    shows("the recorded Spotify reply: title, artist and album", recorded,
          {"track": "A Test Track", "artist": "Test Artist", "album": "Test Album (Deluxe Version)", "ok": 1, "status": "Spielt"},
          duration="0:04:25")
    shows("an apostrophe, an ampersand and angle brackets in a title reach the screen as written",
          track_metadata("Rock 'n' Roll & Co <Live>", "Simon & Garfunkel", 'The "Best" Of'),
          {"track": "Rock 'n' Roll & Co <Live>", "artist": "Simon & Garfunkel", "album": 'The "Best" Of'})
    shows("an apostrophe a speaker writes as &apos; reads as an apostrophe", track_metadata("Don't").replace("'", "&apos;"), {"track": "Don't"})
    shows("unicode survives both escapes and the stream", track_metadata("Größe – 日本語 ☃", "Mötley Crüe"), {"track": "Größe – 日本語 ☃", "artist": "Mötley Crüe"})
    shows("a metadata with no title says so and still plays", track_metadata(None, "Test Artist"), {"track": "Ohne Titel", "artist": "Test Artist", "ok": 1})
    shows("nothing playing and no title is the idle sleeve", track_metadata(None), {"track": "Nichts läuft", "idle": 1}, state="STOPPED")
    shows("line-in has no metadata and does not break the screen", "NOT_IMPLEMENTED", {"track": "Ohne Titel", "ok": 1},
          duration="NOT_IMPLEMENTED")
    shows("a radio's stream line is the title and artist, the station the album",
          track_metadata("Sonos Radio: Hits", stream="Avicii - Wake Me Up", station="Sonos Radio: Hits"),
          {"track": "Wake Me Up", "artist": "Avicii", "album": "Sonos Radio: Hits"}, duration="0:00:00")
    shows("Apple Music radio's tagged line gives its title, artist and album", track_metadata("Apple Music Station", stream="TYPE=SNG|TITLE Couleurs|ARTIST M83|ALBUM Saturdays = Youth"),
          {"track": "Couleurs", "artist": "M83", "album": "Saturdays = Youth"}, duration="0:00:00")
    shows("a radio with no stream line shows its station as the title", track_metadata("Sonos Radio: Hits", station="Sonos Radio: Hits"),
          {"track": "Sonos Radio: Hits"}, duration="0:00:00")
    shows("a track longer than the scratch is cut without taking the screen down",
          track_metadata("Title", "Artist").replace("sn=1</res>", "sn=1" + "x" * 5000 + "</res>"), {"track": "Ohne Titel", "ok": 1})
    # a grouped member answers with no metadata and its coordinator's address
    group = Speakers()
    group.add(HOST, "Anbau", "RINCON_ANBAU", GetPositionInfo=position_reply("", duration="NOT_IMPLEMENTED", uri="x-rincon:RINCON_BUERO"))
    group.add(COORDINATOR_HOST, "Büro", "RINCON_BUERO", GetPositionInfo=position_reply(track_metadata("The Group's Song", "Group Artist", "Group Album")))
    _, keys, _ = start(group)
    check("a grouped member shows what its coordinator plays", (keys.get("track"), keys.get("artist")) == ("The Group's Song", "Group Artist"),
          f"{keys.get('track')}, {keys.get('artist')}")
    covers(cover_url)
    cover_retries(cover_url)
    room_tiles()


def tiles(keys):
    return [keys.get(f"r{slot}") for slot in range(1, (keys.get("n") or 0) + 1)]


def room_tiles():
    """The tiles name every room any search heard, once a room, and a pull searches again keeping the room shown."""
    house = Speakers()
    basement, bathroom, left, right = "192.0.2.10:1400", "192.0.2.11:1400", "192.0.2.12:1400", "192.0.2.13:1400"
    for host, room, uuid in ((basement, "Keller", "RINCON_KELLER"), (bathroom, "Bad", "RINCON_BAD"), (left, "Wohnzimmer", "RINCON_LEFT"),
                             (right, "Wohnzimmer", "RINCON_RIGHT")):
        house.add(host, room, uuid, GetPositionInfo=position_reply(track_metadata("T", "A", "B")))
    _, keys, _ = start(house, heard=Heard([[basement], [basement, bathroom], [basement]]))
    check("a speaker the first search did not hear is found by a later one", tiles(keys) == ["Bad", "Keller"], str(tiles(keys)))
    _, keys, _ = start(house, heard=Heard([[basement, left, right]] * 3))
    check("a stereo pair's two speakers are one tile", tiles(keys) == ["Keller", "Wohnzimmer"], str(tiles(keys)))
    heard = Heard([[basement]] * 3)
    script, keys, _ = start(house, heard=heard)
    shown = (tiles(keys), keys.get("sel"), keys.get("scan"))
    heard.rounds += [[basement, bathroom]] * 3
    keys["scan"] = 1   # the pull's own `set`
    script["rescan"]()
    check("a pull adds the room that answers now, keeps the room shown and ends the spinner",
          shown == (["Keller"], 1, 0) and (tiles(keys), keys.get("sel"), keys.get("scan")) == (["Bad", "Keller"], 2, 0),
          f"{shown} -> {tiles(keys)}, sel {keys.get('sel')}, scan {keys.get('scan')}")
    keys["scan"] = 1
    script["rescan"]()
    check("a pull that hears nobody keeps the rooms and ends the spinner",
          (tiles(keys), keys.get("ok"), keys.get("scan")) == (["Bad", "Keller"], 1, 0), f"{tiles(keys)}, ok {keys.get('ok')}, scan {keys.get('scan')}")


def covers(cover_url):
    absolute = {cover_url: (200, JPEG)}
    speakers = one_room(track_metadata("T", "A", "B", art=cover_url), absolute)
    _, keys, shown = start(speakers)
    check("an absolute cover address is fetched as it stands and shown", ("GET", cover_url) in speakers.requests and shown == [JPEG] and keys.get("has_art") == 1,
          f"{speakers.requests[-1]} {len(shown)} {keys.get('has_art')}")
    relative = "/getaa?s=1&u=x-sonos-http%3atrack%253a1.mp3%3fsid%3d11%26flags%3d8224%26sn%3d1"
    speakers = one_room(track_metadata("T", "A", "B", art=relative), {f"http://{HOST}{relative}": (200, JPEG)})
    _, keys, shown = start(speakers)
    check("a relative cover address is joined to the speaker's own address, its ampersands intact", shown == [JPEG] and keys.get("has_art") == 1,
          str([url for _, url in speakers.requests][-1]))
    speakers = one_room(track_metadata("T", "A", "B"))
    _, keys, shown = start(speakers)
    check("a track with no cover fetches none and shows the drawn sleeve", not shown and keys.get("has_art") == 0 and not any(url.endswith(".jpg") for _, url in speakers.requests))
    speakers = one_room(track_metadata("T", art="ftp://example.invalid/a.jpg"))
    _, keys, shown = start(speakers)
    check("an address that is neither http nor a path is not fetched", not shown and keys.get("has_art") == 0)


def cover_retries(cover_url):
    absolute = {cover_url: (200, JPEG)}
    # fetched only when the address changes, and a failure waits before the next try
    speakers = one_room(track_metadata("T", art=cover_url), absolute)
    script, keys, shown = start(speakers)
    for _ in range(5):
        script["refresh"]()
    fetches = [request for request in speakers.requests if request == ("GET", cover_url)]
    check("the same cover is fetched once, however many refreshes follow", len(fetches) == 1, str(len(fetches)))
    speakers = one_room(track_metadata("T", art=cover_url))
    script, keys, shown = start(speakers)
    for _ in range(10):
        script["refresh"]()
    tries = [request for request in speakers.requests if request == ("GET", cover_url)]
    check("a cover that fails is asked for again only after a wait, and the sleeve stays drawn", len(tries) == 1 and keys.get("has_art") == 0, str(len(tries)))
    speakers.covers[cover_url] = (200, JPEG)
    for _ in range(script["ART_RETRY_EVERY"] + 2):
        script["refresh"]()
    check("and it shows once the speaker serves it", shown == [JPEG] and keys.get("has_art") == 1)
    speakers = one_room(track_metadata("T", art=cover_url), {cover_url: (200, JPEG, 600 * 1024)})
    _, keys, shown = start(speakers)
    check("a cover that declares itself over 512 KB is not pulled", not shown and keys.get("has_art") == 0)
    speakers = one_room(track_metadata("T", art=cover_url), {cover_url: (200, b"\xff" * (513 * 1024), -1)})
    _, keys, shown = start(speakers)
    check("one that grows past 512 KB without saying so is dropped", not shown and keys.get("has_art") == 0)
    speakers = one_room(track_metadata("T", art=cover_url), absolute)
    script, keys, shown = start(speakers)
    speakers.answers[HOST]["GetPositionInfo"] = position_reply(track_metadata("T2", art=None))
    script["refresh"]()
    check("a track without a cover after one with a cover shows the drawn sleeve again", keys.get("has_art") == 0 and keys.get("track") == "T2")
    speakers = one_room(track_metadata("T", art=cover_url), absolute)
    _, keys, shown = start(speakers, pictures=False)
    check("with no picture calls (a board) nothing is fetched and the document keeps its picture node out", not shown and keys.get("picture") == 0 and ("GET", cover_url) not in speakers.requests)
    printed_no_address(cover_url)


def printed_no_address(cover_url):
    """No line the script prints, whatever happens to a cover, holds its address or a title."""
    lines = io.StringIO()
    with contextlib.redirect_stdout(lines):
        start(one_room(track_metadata("A Secret Title", art=cover_url)))   # no cover is served: the app says it was refused
    leaked = [line for line in lines.getvalue().splitlines() if "i.scdn.co" in line or "Secret" in line or HOST in line]
    check("a refused cover prints no address and no title", "cover refused" in lines.getvalue() and not leaked, str(leaked))


# (what is broken, the text that carries it, what replaces it)
MUTATIONS = [
    ("a cover's path is joined to the speaker without its slash", "return f'http://{host}{uri}' if uri[:1] == '/' else ''", "return f'http://{host}/{uri}' if uri[:1] == '/' else ''"),
    ("an https cover is not taken as it stands", "if uri[:7] == 'http://' or uri[:8] == 'https://':", "if uri[:7] == 'http://':"),
    ("a path is fetched from nowhere", "return f'http://{host}{uri}' if uri[:1] == '/' else ''", "return uri"),
    ("a grouped member is read for itself", "lead = reply[3][9:] if reply[3][:9] == 'x-rincon:' else ''", "lead = ''"),
    ("a stream line is read title first", "artist, found, title = stream.partition(' - ')", "title, found, artist = stream.partition(' - ')"),
    ("a cut DIDL takes the screen down", "if not lenient:\n            raise", "raise"),
    ("a cover is fetched at every refresh", "if not PICTURES or uri == seen['art'] or not", "if not PICTURES or not"),
    ("a failed cover is asked for at every refresh", "if uri == seen['bad'] and seen['wait'] > 0:", "if False:"),
    ("a cover of any size is pulled", "if response.status != 200 or response.length > ART_BYTES_MAX:", "if response.status != 200:"),
    ("a cover that grows is not stopped", "if total > ART_BYTES_MAX:", "if False:"),
    ("a cover that failed leaves the cover up", "lumilang.set(has_art=1 if shown else 0)", "lumilang.set(has_art=1)"),
    ("a board with no picture calls fetches", "PICTURES = hasattr(lumilang, 'picture_show')", "PICTURES = True"),
    ("rooms are searched for once", "for _ in range(SEARCHES):", "for _ in range(1):"),
    ("a pair's two speakers are two tiles", "if device[0] not in [known[0] for known in found]:", "if True:"),
    ("a pull loses the room shown", "        if device[2] == shown:", "        if False:"),
    ("a pull's spinner never stops", "        offline('Keine Lautsprecher gefunden')\n    lumilang.set(scan=0)", "        offline('Keine Lautsprecher gefunden')"),
    ("a pull that hears nobody empties the list", "    if not found:\n        return False", "    if False:\n        return False"),
]


def run_suite():
    """The suite's failures; what the script prints on its way goes nowhere."""
    failures.clear()
    with contextlib.redirect_stdout(io.StringIO()):
        suite()
    return list(failures)


def main():
    global APP
    if {"-h", "--help"} & set(sys.argv):
        print(__doc__)
        return 0
    print(f"test_sonos_titles: {APP}")
    red = run_suite()
    if red:
        print(f"test_sonos_titles: {len(red)} failed")
        return 1
    entity_check_red = False
    speakers = one_room(track_metadata("Rock & Roll"))
    speakers.resolve = False
    with contextlib.redirect_stdout(io.StringIO()):
        _, keys, _ = start(speakers)
    entity_check_red = keys.get("track") != "Rock & Roll"
    print(f"{'red    ' if entity_check_red else 'NOT RED'}  a parser that leaves entities escaped shows '&amp;' in a title")
    if "--no-mutate" in sys.argv:
        return 0 if entity_check_red else 1
    original, unseen = APP.read_text(), int(not entity_check_red)
    with tempfile.TemporaryDirectory() as scratch:
        for number, (label, old, new) in enumerate(MUTATIONS):
            if original.count(old) != 1:
                print(f"NOT RED  {label}: its text is in the script {original.count(old)} times")
                unseen += 1
                continue
            broken = Path(scratch) / f"broken{number}.py"
            broken.write_text(original.replace(old, new))
            real, APP = APP, broken
            try:
                quiet[0] = True
                try:
                    went_red = bool(run_suite())
                except Exception:   # a break may crash the script before a check: that is red too
                    went_red = True
            finally:
                APP, quiet[0] = real, False
            print(f"{'red    ' if went_red else 'NOT RED'}  {label}")
            unseen += not went_red
    print(f"{len(MUTATIONS) + 1} breaks, {unseen} unseen")
    return 1 if unseen else 0


if __name__ == "__main__":
    sys.exit(main())
