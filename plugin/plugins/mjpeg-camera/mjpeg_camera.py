import lumilang

CAMERA_LINK = ''   # the stream: http://[user:password@]host[:port]/path (lumilang.get reads no state text over 22 bytes, so a link is written here)
READ = 1024            # the most Response.read() gives at a time
HEADER_MAX = 2048      # a part's headers, or the stream is not multipart
FRAME_MAX = 4 << 20    # the phone's own cap (picture_feed raises past it)
RETRY_FIRST = 1000     # ms before the second attempt; it doubles up to RETRY_LAST
RETRY_LAST = 10000
RATE_MS = 2000         # how often the frame rate is said
END_OF_IMAGE = b'\xff\xd9'

camera = {'response': None, 'pending': b'', 'retry_at': 0, 'wait': RETRY_FIRST, 'frames': 0, 'since': 0}


def credentials(link):
    """The link without user:password@, and the basic auth it carried (None for none)."""
    start = link.find('://') + 3
    slash = link.find('/', start)
    at = link.rfind('@', start, len(link) if slash < 0 else slash)
    if start < 3 or at < 0:
        return link, None
    user, _, password = link[start:at].partition(':')
    return link[:start] + link[at + 1:], ('basic', user, password)


def take(wanted):
    """Up to `wanted` bytes: what an earlier read went past first, then the stream's."""
    if camera['pending']:
        chunk = camera['pending'][:wanted]
        camera['pending'] = camera['pending'][wanted:]
        return chunk
    return camera['response'].read(min(wanted, READ))


def give_back(rest):
    camera['pending'] = rest + camera['pending']


def headers():
    """The next part's headers as lower-case bytes; a separator with none of them is skipped."""
    head = b''
    for _ in range(4):
        while b'\r\n\r\n' not in head:
            chunk = take(READ)
            if not chunk:
                raise OSError('stream ended')
            head += chunk
            if len(head) > HEADER_MAX:
                raise OSError('no part headers')
        end = head.index(b'\r\n\r\n')
        text, head = head[:end].lower(), head[end + 4:]
        if b'content-' in text:
            give_back(head)
            return text
    raise OSError('no part headers')


def length_of(text):
    at = text.find(b'content-length:')
    return int(text[at + 15:].split(b'\r\n')[0].strip()) if at >= 0 else -1


def copy_exact(length):
    while length:
        chunk = take(min(length, READ))
        if not chunk:
            raise OSError('stream ended inside a frame')
        lumilang.picture_feed(chunk)
        length -= len(chunk)


def copy_to_end():
    """No Content-Length: up to the first end-of-image marker (a thumbnail in an EXIF part would end it early)."""
    last = b''
    while True:
        chunk = take(READ)
        if not chunk:
            raise OSError('stream ended inside a frame')
        at = (last + chunk).find(END_OF_IMAGE)
        if at < 0:
            lumilang.picture_feed(chunk)
            last = chunk[-1:]
            continue
        end = at + 2 - len(last)
        lumilang.picture_feed(chunk[:end])
        give_back(chunk[end:])
        return


def read_frame():
    lumilang.picture_reset()
    length = length_of(headers())
    if length > FRAME_MAX:
        raise OSError('a frame over 4 MiB')
    if length >= 0:
        copy_exact(length)
    else:
        copy_to_end()


def say(status):
    lumilang.set(status=status)


def close():
    if camera['response'] is not None:
        camera['response'].close()
    camera['response'] = None
    camera['pending'] = b''


def lost(why, now):
    close()
    say(f'Stream lost ({why}), retrying in {camera["wait"] // 1000} s')
    camera['retry_at'] = now + camera['wait']
    camera['wait'] = min(camera['wait'] * 2, RETRY_LAST)


def open_stream(link, now):
    say('Connecting …')
    try:
        response = lumilang.http.request('GET', link, auth=camera['login'], timeout_ms=5000)
    except (OSError, ValueError) as error:
        lost(error, now)
        return False
    kind = response.content_type
    if response.status != 200 or 'multipart/x-mixed-replace' not in kind:
        response.close()
        say(f'Camera answered HTTP {response.status}, not a stream' if response.status != 200 else f'Not an MJPEG stream ({kind})')
        camera['retry_at'] = now + RETRY_LAST
        return False
    camera['response'] = response
    camera['frames'], camera['since'] = 0, now
    return True


def rate(now):
    """Frames a second over the last RATE_MS or more, said once."""
    if now - camera['since'] >= RATE_MS:
        say(f'Live, {camera["frames"] * 1000 // (now - camera["since"])} frames a second')
        camera['frames'], camera['since'] = 0, now


def pull():
    now = lumilang.uptime()
    link = camera['link']
    if not link:
        return
    if not lumilang.picture_wanted(link):   # no surface shows it: the stream is not pulled
        if camera['response'] is not None:
            close()
            say('Paused: nothing shows the picture')
        return
    if camera['response'] is None and (now < camera['retry_at'] or not open_stream(link, now)):
        return
    try:
        read_frame()
        lumilang.picture_show(link)
        camera['frames'] += 1
        camera['wait'] = RETRY_FIRST
        rate(now)
    except ValueError as reason:   # a frame the phone cannot decode: the node keeps its last picture
        say(f'A frame was refused: {reason}')
    except OSError as error:
        lost(error, now)


# The node, the state and every call know the link without its credentials; only the request carries them.
camera['link'], camera['login'] = credentials(CAMERA_LINK)
lumilang.set(link=camera['link'], status='Connecting …' if CAMERA_LINK else 'Write the camera link into CAMERA_LINK in the script')
lumilang.every(33, pull)
