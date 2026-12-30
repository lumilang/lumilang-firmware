import lumilang

ZONE_PLAYER = 'urn:schemas-upnp-org:device:ZonePlayer:1'
AV_TRANSPORT = ('/MediaRenderer/AVTransport/Control', 'urn:schemas-upnp-org:service:AVTransport:1')   # namecheck: ok UPnP's service name, AVTransport
RENDERING = ('/MediaRenderer/RenderingControl/Control', 'urn:schemas-upnp-org:service:RenderingControl:1')


def xpath(names):
    """'a/b' as the XPath that finds it whatever namespace the device puts its elements in."""
    return ''.join(f"/*[local-name()='{name}']" for name in names.split('/'))


BODY = xpath('Envelope/Body')
ITEM = xpath('DIDL-Lite/item')
SLOTS = 6            # the document's room tiles
FIND_EVERY = 10      # refreshes between searches while no speaker answers
SEARCHES = 3         # spaced searches per find: one search's burst can lose every answer of a speaker (PLG-45)
SEARCH_MS = 1000     # each search's window; a speaker answers within MX, 1 s
ART_LINK = 'https://art.invalid/sonos'   # the picture node's src, a link that names no host: the phone's picture calls fill it
ART_BYTES_MAX = 512 * 1024      # a larger cover is not pulled: the phone decodes it down to the node's size anyway
ART_RETRY_EVERY = 30            # refreshes before a cover that failed is asked for again
PICTURES = hasattr(lumilang, 'picture_show')   # the Android app only; a board keeps the drawn sleeve


def pick(source, paths, scratch=1024, lenient=False):
    """Each path's last value in an XML reply or string, parsed as it streams in; `lenient` keeps what a cut or damaged one gave."""
    stream = lumilang.xml.stream(paths, scratch=scratch)
    values = [''] * len(paths)
    try:
        chunk = source if isinstance(source, str) else source.read(1024)
        while chunk:
            for index, value, _ in stream.feed(chunk):
                values[index] = value
            chunk = '' if isinstance(source, str) else source.read(1024)
        stream.end()
    except ValueError:
        if not lenient:
            raise
    finally:
        stream.close()
        if not isinstance(source, str):
            source.close()
    return values


def soap(host, service, action, arguments='', names=(), scratch=1024):
    path, service_type = service
    envelope = (f'<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
                f's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body><u:{action} xmlns:u="{service_type}">'
                f'<InstanceID>0</InstanceID>{arguments}</u:{action}></s:Body></s:Envelope>')
    headers = {'Content-Type': 'text/xml; charset="utf-8"', 'SOAPACTION': f'"{service_type}#{action}"'}
    response = lumilang.http.request('POST', f'http://{host}{path}', headers=headers, body=envelope, timeout_ms=4000)
    if response.status != 200:
        status = response.status
        code = pick(response, [BODY + xpath('Fault/detail/UPnPError/errorCode')])[0]
        raise OSError(f'{action}: {status} {code}')
    if not names:
        response.close()
        return []
    return pick(response, [BODY + xpath(f'{action}Response/{name}') for name in names], scratch)


def seconds(text):
    """H:MM:SS as seconds; 0 for NOT_IMPLEMENTED or nothing."""
    total = 0
    for part in text.split(':'):
        if not part.isdigit():
            return 0
        total = total * 60 + int(part)
    return total


def clock(total):
    return f'{total // 60}:{total % 60:02d}'


def cover(text):
    """One of the document's six sleeves, the same for the same album."""
    return sum(ord(character) for character in text) % 6


def room_of(location):
    name, unique_name = pick(lumilang.http.request('GET', location, timeout_ms=3000), [xpath('root/device/roomName'), xpath('root/device/UDN')])
    return [name, location[7:location.find('/', 7)], unique_name[5:]]   # http://<host:port>/..., uuid:RINCON_...


def art_address(host, uri):
    """The cover's URL: a service gives its own, the speaker serves its /getaa paths; '' for anything else."""
    if uri[:7] == 'http://' or uri[:8] == 'https://':
        return uri
    return f'http://{host}{uri}' if uri[:1] == '/' else ''


def radio_line(stream):
    """(title, artist, album) of a stream's now-playing line: 'Artist - Title', or Apple Music's TYPE=SNG|TITLE t|ARTIST a|ALBUM b."""
    if 'TYPE=SNG|' in stream:
        tags = {}
        for part in stream.split('|'):
            key, _, value = part.partition(' ')
            tags[key] = value
        return tags.get('TITLE', ''), tags.get('ARTIST', ''), tags.get('ALBUM', '')
    artist, found, title = stream.partition(' - ')
    return (title, artist, '') if found else (stream, '', '')


rooms = []
here = [0]           # the shown room's index in rooms
seen = {'printed': '', 'misses': 0, 'art': '', 'bad': '', 'wait': 0}


def find():
    """Every room that answered any of SEARCHES searches, one tile a room name, the shown room kept; False: none answered, the rooms kept."""
    locations = []
    for _ in range(SEARCHES):
        locations += [hit[0] for hit in lumilang.ssdp.search(ZONE_PLAYER, SEARCH_MS) if hit[0] not in locations]
    found = []
    for location in locations:
        try:
            device = room_of(location)
        except (OSError, ValueError):
            continue
        if device[0] not in [known[0] for known in found]:   # a stereo pair or a sub answers under its room's name
            found.append(device)
    found = sorted(found)[:SLOTS]
    print('found', len(locations), len(found))
    if not found:
        return False
    shown = rooms[here[0]][2] if rooms else ''
    here[0] = 0
    for slot, device in enumerate(found):
        if device[2] == shown:
            here[0] = slot
    rooms[:] = found
    named = {'n': len(rooms), 'sel': here[0] + 1}
    for slot in range(SLOTS):
        named[f'r{slot + 1}'] = rooms[slot][0] if slot < len(rooms) else ''
    lumilang.set(**named)
    return True


def rescan():
    """A pull on the room list: the search again, while `scan` shows the spinner and holds the next pull."""
    if not find() and not rooms:
        offline('Keine Lautsprecher gefunden')
    lumilang.set(scan=0)


def offline(note):
    lumilang.set(ok=0, status='Offline', play=0, switching=0, note=note)


def position_of(host):
    """What the room at `host` plays: (metadata, elapsed, length, uri); a grouped member's own reply is empty, so its coordinator's is read."""
    names = ['TrackMetaData', 'RelTime', 'TrackDuration', 'TrackURI']
    reply = soap(host, AV_TRANSPORT, 'GetPositionInfo', names=names, scratch=4096)
    lead = reply[3][9:] if reply[3][:9] == 'x-rincon:' else ''
    for _, coordinator, unique_name in rooms:
        if lead and unique_name == lead:
            return soap(coordinator, AV_TRANSPORT, 'GetPositionInfo', names=names, scratch=4096)
    return reply


def playing_now(name, host):
    """The room's player as the document's keys, the cover's address, and a line for the log."""
    metadata, elapsed, length, _ = position_of(host)
    state = soap(host, AV_TRANSPORT, 'GetTransportInfo', names=['CurrentTransportState'])[0]
    volume = int(soap(host, RENDERING, 'GetVolume', '<Channel>Master</Channel>', names=['CurrentVolume'])[0] or 0)
    title, artist, album, cover_uri, stream = pick(metadata, [ITEM + xpath(name) for name in ('title', 'creator', 'album', 'albumArtURI',
                                                              'streamContent')], lenient=True) if metadata.startswith('<') else [''] * 5
    at, whole = seconds(elapsed), seconds(length)
    if stream and not whole:   # a radio's title is in its stream line, the station is the DIDL's title
        station, (title, artist, album) = title, radio_line(stream)
        album = album or station
    playing = state == 'PLAYING'
    idle = not title and not playing
    shown = {'ok': 1, 'switching': 0, 'note': '', 'idle': 1 if idle else 0, 'play': 1 if playing else 0, 'vol': volume,
             'status': 'Spielt' if playing else 'Bereit' if idle else 'Pausiert', 'cov': cover(album or title),
             'pos': at * 1000 // whole if whole else 0, 'elapsed': clock(at), 'length': clock(whole)}
    if idle:
        shown.update(track='Nichts läuft', artist=f'{name} ist still', album='Play setzt die Warteschlange fort')
    else:
        shown.update(track=title or 'Ohne Titel', artist=artist, album=album)
    return shown, art_address(host, cover_uri), f'{here[0] + 1} {len(name)} {state} {volume} {len(title) > 0}'


def fetch_cover(uri):
    """The cover at `uri` fed to the phone's picture decoder and shown in the node: how many nodes took it."""
    response = lumilang.http.request('GET', uri, timeout_ms=4000)
    try:
        if response.status != 200 or response.length > ART_BYTES_MAX:
            raise ValueError('cover')
        lumilang.picture_reset()
        total, chunk = 0, response.read(1024)
        while chunk:
            total += len(chunk)
            if total > ART_BYTES_MAX:
                raise ValueError('cover')
            lumilang.picture_feed(chunk)
            chunk = response.read(1024)
    finally:
        response.close()
    return lumilang.picture_show(ART_LINK)


def update_cover(uri):
    """The shown track's cover, pulled when its address changes and not at every refresh; a failure waits ART_RETRY_EVERY refreshes."""
    if not PICTURES or uri == seen['art'] or not lumilang.picture_wanted(ART_LINK):
        return
    if uri == seen['bad'] and seen['wait'] > 0:
        seen['wait'] -= 1
        return
    lumilang.set(has_art=0)   # the drawn sleeve stands in until the new cover is in
    shown = 0
    if uri:
        try:
            shown = fetch_cover(uri)
        except (OSError, ValueError) as error:
            print('cover refused', error if isinstance(error, OSError) else 'ValueError')
    seen['art'] = uri if shown else ''
    seen['bad'], seen['wait'] = ('', 0) if shown or not uri else (uri, ART_RETRY_EVERY)
    lumilang.set(has_art=1 if shown else 0)


def refresh():
    if not rooms:
        seen['misses'] += 1
        if seen['misses'] % FIND_EVERY == 1 and not find():
            offline('Keine Lautsprecher gefunden')
        return
    name, host, _ = rooms[here[0]]
    try:
        shown, cover_uri, printed = playing_now(name, host)
    except (OSError, ValueError) as error:
        print('unreachable', len(name), error if isinstance(error, OSError) else 'ValueError')
        offline(f'{name} antwortet nicht')
        return
    heard = (here[0], shown['vol'])
    if lumilang.get('vdrag') == 1 or heard == seen.get('vol'):
        del shown['vol']   # an unchanged answer would undo a fader lift whose verb is still queued
    seen['vol'] = heard
    lumilang.set(**shown)
    if printed != seen['printed']:   # one line per change, for whoever watches the log
        print('shown', printed)
        seen['printed'] = printed
    update_cover(cover_uri)


def tapped(what, work):
    """A tap's call to the room shown, then a refresh; a refusal is the note, never the end of the app."""
    if not rooms:
        return
    name, host, _ = rooms[here[0]]
    print('tap', what, len(name))
    try:
        work(host)
    except (OSError, ValueError) as error:
        print('refused', what, error if isinstance(error, OSError) else 'ValueError')
        seen.pop('vol', None)   # the speaker kept its volume: the next refresh shows it again
        lumilang.set(note=f'{error}')
    refresh()


def toggle(host):
    # The speaker's state decides: a poll older than the tap may have put the document's `play` back.
    playing = soap(host, AV_TRANSPORT, 'GetTransportInfo', names=['CurrentTransportState'])[0] == 'PLAYING'
    soap(host, AV_TRANSPORT, 'Pause' if playing else 'Play', '' if playing else '<Speed>1</Speed>')


def play():
    tapped('play', toggle)


def next_track():
    tapped('next', lambda host: soap(host, AV_TRANSPORT, 'Next'))


def previous_track():
    tapped('prev', lambda host: soap(host, AV_TRANSPORT, 'Previous'))


def volume():
    level = max(0, min(100, lumilang.get('vol') or 0))
    tapped('volume', lambda host: soap(host, RENDERING, 'SetVolume', f'<Channel>Master</Channel><DesiredVolume>{level}</DesiredVolume>'))


def room():
    slot = (lumilang.get('sel') or 1) - 1
    if 0 <= slot < len(rooms):
        here[0] = slot
        print('tap room', slot + 1, len(rooms[slot][0]))
        lumilang.set(switching=1)
        refresh()


lumilang.set(ok=1, n=0, sel=1, picker=0, vdrag=0, play=0, idle=1, switching=1, status='Suche …', track='Suche Lautsprecher',
          artist='', album='', note='', vol=0, pos=0, cov=0, has_art=0, picture=1 if PICTURES else 0, art=ART_LINK, scan=1)
if not find():
    offline('Keine Lautsprecher gefunden')
lumilang.set(scan=0)
lumilang.on('play', play)
lumilang.on('next', next_track)
lumilang.on('prev', previous_track)
lumilang.on('vol.set', volume)
lumilang.on('room', room)
lumilang.on('rooms.scan', rescan)
refresh()
lumilang.every(1000, refresh)
print(f'sonos app up: {len(rooms)} rooms')
