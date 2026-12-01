import lumilang

ZONE_PLAYER = 'urn:schemas-upnp-org:device:ZonePlayer:1'
AV_TRANSPORT = ('/MediaRenderer/AVTransport/Control', 'urn:schemas-upnp-org:service:AVTransport:1')   # namecheck: ok UPnP's service name, AVTransport
RENDERING = ('/MediaRenderer/RenderingControl/Control', 'urn:schemas-upnp-org:service:RenderingControl:1')
BODY = '/Envelope/Body/'
ITEM = '/DIDL-Lite/item/'
SLOTS = 6            # the document's room tiles
FIND_EVERY = 10      # refreshes between searches while no speaker answers


def pick(source, paths, scratch=1024):
    """Each path's last value in an XML reply or string, parsed as it streams in."""
    stream = lumilang.xml.stream(paths, scratch=scratch)
    values = [''] * len(paths)
    try:
        chunk = source if isinstance(source, str) else source.read(1024)
        while chunk:
            for index, value, _ in stream.feed(chunk):
                values[index] = value
            chunk = '' if isinstance(source, str) else source.read(1024)
        stream.end()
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
        code = pick(response, [BODY + 'Fault/detail/UPnPError/errorCode'])[0]
        raise OSError(f'{action}: {status} {code}')
    if not names:
        response.close()
        return []
    return pick(response, [f'{BODY}{action}Response/{name}' for name in names], scratch)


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
    name = pick(lumilang.http.request('GET', location, timeout_ms=3000), ['/root/device/roomName'])[0]
    return [name, location[7:location.find('/', 7)]]   # http://<host:port>/...


rooms = []
here = [0]           # the shown room's index in rooms
seen = {'printed': '', 'misses': 0}


def find():
    found = []
    for hit in lumilang.ssdp.search(ZONE_PLAYER, 2000):
        try:
            found.append(room_of(hit[0]))
        except (OSError, ValueError):
            pass
    found = sorted(found)[:SLOTS]
    if not found:
        return False
    rooms[:] = found
    named = {'n': len(rooms), 'sel': 1}
    for slot in range(SLOTS):
        named[f'r{slot + 1}'] = rooms[slot][0] if slot < len(rooms) else ''
    lumilang.set(**named)
    return True


def offline(note):
    lumilang.set(ok=0, status='Offline', play=0, switching=0, note=note)


def playing_now(name, host):
    """The room's player as the document's keys, and a line for the log."""
    metadata, elapsed, length = soap(host, AV_TRANSPORT, 'GetPositionInfo', names=['TrackMetaData', 'RelTime', 'TrackDuration'],
                                     scratch=4096)
    state = soap(host, AV_TRANSPORT, 'GetTransportInfo', names=['CurrentTransportState'])[0]
    volume = int(soap(host, RENDERING, 'GetVolume', '<Channel>Master</Channel>', names=['CurrentVolume'])[0] or 0)
    title, artist, album = pick(metadata, [ITEM + 'title', ITEM + 'creator', ITEM + 'album']) if metadata.startswith('<') else ('', '', '')
    playing = state == 'PLAYING'
    idle = not title and not playing
    at, whole = seconds(elapsed), seconds(length)
    shown = {'ok': 1, 'switching': 0, 'note': '', 'idle': 1 if idle else 0, 'play': 1 if playing else 0, 'vol': volume,
             'status': 'Spielt' if playing else 'Bereit' if idle else 'Pausiert', 'cov': cover(album or title),
             'pos': at * 1000 // whole if whole else 0, 'elapsed': clock(at), 'length': clock(whole)}
    if idle:
        shown.update(track='Nichts läuft', artist=f'{name} ist still', album='Play setzt die Warteschlange fort')
    else:
        shown.update(track=title or 'Ohne Titel', artist=artist, album=album)
    return shown, f'{here[0] + 1} {len(name)} {state} {volume} {len(title) > 0}'


def refresh():
    if not rooms:
        seen['misses'] += 1
        if seen['misses'] % FIND_EVERY == 1 and not find():
            offline('Keine Lautsprecher gefunden')
        return
    name, host = rooms[here[0]]
    try:
        shown, printed = playing_now(name, host)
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


def tapped(what, work):
    """A tap's call to the room shown, then a refresh; a refusal is the note, never the end of the app."""
    if not rooms:
        return
    name, host = rooms[here[0]]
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
          artist='', album='', note='', vol=0, pos=0, cov=0, has_art=0, art='')
if not find():
    offline('Keine Lautsprecher gefunden')
lumilang.on('play', play)
lumilang.on('next', next_track)
lumilang.on('prev', previous_track)
lumilang.on('vol.set', volume)
lumilang.on('room', room)
refresh()
lumilang.every(1000, refresh)
print(f'sonos app up: {len(rooms)} rooms')
