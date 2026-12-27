"""A recording MQTT 3.1.1 broker for tests: it accepts every client and keeps what each one dials, subscribes and publishes.

    rec = Recorder(); rec.start(); ...dial rec.port...; rec.clients, rec.topics(); rec.stop()
    python3 panel/test/mqtt_recorder.py selftest      # a minimal client of its own, host only

No authentication, no retained store, no forwarding between clients: it is the far end of a panel that must be watched,
never a broker (mqtt_router.py's Router is one, through the published/subscribed/closed hooks).
`messages` keeps every publish's payload; `deliver()` sends the test's own lines to a subscriber.
@req DEV-40
"""
import socket
import struct
import sys
import threading
import time
from pathlib import Path


def read_exact(connection, count):
    data = b""
    while len(data) < count:
        chunk = connection.recv(count - len(data))
        if not chunk:
            raise ConnectionError("closed")
        data += chunk
    return data


def read_packet(connection):
    """(type, flags, body) of the next packet; ConnectionError when the client is gone."""
    first = read_exact(connection, 1)[0]
    length, shift = 0, 0
    while True:
        byte = read_exact(connection, 1)[0]
        length |= (byte & 127) << shift
        shift += 7
        if not byte & 128:
            break
    return first >> 4, first & 15, read_exact(connection, length) if length else b""


def take_string(body, at):
    (size,) = struct.unpack_from("!H", body, at)
    return body[at + 2:at + 2 + size].decode("utf8", "replace"), at + 2 + size


def topic_matches(wanted, topic):
    """MQTT filter `wanted` (with + and #) against a concrete `topic`."""
    levels, filters = topic.split("/"), wanted.split("/")
    for index, level in enumerate(filters):
        if level == "#":
            return True
        if index >= len(levels) or level not in ("+", levels[index]):
            return False
    return len(filters) == len(levels)


def packet(kind, body):
    out, length = bytearray([kind]), len(body)
    while True:
        out.append(length & 127 | (128 if length > 127 else 0))
        length >>= 7
        if not length:
            return bytes(out) + body


class Recorder:
    def __init__(self, port=0):
        self.server = socket.socket()
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.server.bind(("127.0.0.1", port))
        self.server.listen(8)
        self.port = self.server.getsockname()[1]
        self.clients = []   # {client, user, will, at}, in the order they dialled
        self.events = []    # (kind, client, topic): kind is subscribe or publish
        self.messages = []  # (topic, payload bytes) of every publish, in arrival order
        self.redelivered = 0   # publishes carrying the DUP flag: a QoS 1 resend
        self.subscribers = []   # (connection, filter): where deliver() sends
        self.lock = threading.Lock()
        self.send_lock = threading.Lock()   # deliver() and the serving thread write one socket: never interleaved
        self.running = True

    def start(self):
        threading.Thread(target=self.accept, daemon=True).start()

    def stop(self):
        self.running = False
        self.server.close()

    def accept(self):
        while self.running:
            try:
                connection, _ = self.server.accept()
            except OSError:
                return
            threading.Thread(target=self.serve, args=(connection,), daemon=True).start()

    def serve(self, connection):
        client, clean = None, False
        try:
            while True:
                kind, flags, body = read_packet(connection)
                if kind == 1:
                    client = self.connected(body)
                    self.send(connection, packet(0x20, b"\x00\x00"))
                elif kind == 3:
                    topic, at = take_string(body, 0)
                    if flags >> 1 & 3:
                        self.send(connection, packet(0x40, body[at:at + 2]))
                        at += 2
                    with self.lock:
                        self.events.append(("publish", client, topic))
                        self.messages.append((topic, body[at:]))
                        self.redelivered += bool(flags & 8)
                    self.published(topic, body[at:], bool(flags & 1))
                elif kind == 8:
                    at, granted, filters = 2, b"", []
                    while at < len(body):
                        topic, at = take_string(body, at)
                        at += 1
                        granted += b"\x00"
                        filters.append(topic)
                        with self.lock:
                            self.events.append(("subscribe", client, topic))
                            self.subscribers.append((connection, topic))
                    self.send(connection, packet(0x90, body[:2] + granted))
                    self.subscribed(connection, filters)
                elif kind == 10:
                    self.send(connection, packet(0xB0, body[:2]))
                elif kind == 12:
                    self.send(connection, packet(0xD0, b""))
                elif kind == 14:
                    clean = True
                    return
        except (ConnectionError, OSError, struct.error):
            return
        finally:
            with self.lock:
                self.subscribers = [entry for entry in self.subscribers if entry[0] is not connection]
            connection.close()
            self.closed(client, clean)

    def published(self, topic, payload, retain):
        """A publish arrived; a subclass routes it."""

    def subscribed(self, connection, filters):
        """A SUBSCRIBE was acknowledged; a subclass replays what it holds."""

    def closed(self, client, clean):
        """A connection ended, with a DISCONNECT when `clean`; a subclass publishes the will."""

    def send(self, connection, data):
        with self.send_lock:
            connection.sendall(data)

    def deliver(self, topic, payload):
        """`payload` at QoS 0 to every connection subscribed to a filter matching `topic`; how many took it."""
        body = struct.pack("!H", len(topic.encode())) + topic.encode() + payload
        with self.lock:
            targets = {id(connection): connection for connection, wanted in self.subscribers if topic_matches(wanted, topic)}
        taken = 0
        for connection in targets.values():
            try:
                self.send(connection, packet(0x30, body))
                taken += 1
            except OSError:   # the client left between the lookup and the write
                pass
        return taken

    def connected(self, body):
        _, at = take_string(body, 0)
        flags = body[at + 1]
        at += 4   # level, flags, keepalive
        client, at = take_string(body, at)
        will, will_payload = None, b""
        if flags & 4:
            will, at = take_string(body, at)
            (size,) = struct.unpack_from("!H", body, at)
            will_payload = body[at + 2:at + 2 + size]
            at += 2 + size
        user = take_string(body, at)[0] if flags & 128 else ""
        with self.lock:
            self.clients.append({"client": client, "user": user, "will": will, "will_payload": will_payload, "will_retain": bool(flags & 32), "at": time.monotonic()})
        return client

    def topics(self):
        with self.lock:
            return sorted({topic for _, _, topic in self.events} | {client["will"] for client in self.clients if client["will"]})


def strays(recorder, panel_id):
    """Everything a panel with this id dialled or said outside its own name: [(what, value)]."""
    found = []
    for entry in list(recorder.clients):
        if entry["client"] not in (panel_id, panel_id + "-log"):
            found.append(("client id", entry["client"]))
        if entry["will"] and not entry["will"].startswith(f"disp/{panel_id}/"):
            found.append(("will", entry["will"]))
    for kind, _, topic in list(recorder.events):
        if not topic.startswith(f"disp/{panel_id}/"):
            found.append((kind, topic))
    return found


class _Client:
    """The least MQTT 3.1.1 client the selftest needs: connect, one subscription, publishes at QoS 0 and 1."""

    def __init__(self, port, user, password, client_id):
        import socket
        self.sock = socket.create_connection(("127.0.0.1", port), 5)
        text = lambda value: len(value.encode()).to_bytes(2, "big") + value.encode()
        self.send(0x10, text("MQTT") + bytes([4, 0xC2]) + (60).to_bytes(2, "big") + text(client_id) + text(user) + text(password))
        self.sock.recv(4)   # CONNACK
        self.text, self.packet_id = text, 0

    def send(self, kind, body):
        length, encoded = len(body), b""
        while True:
            byte, length = length % 128, length // 128
            encoded += bytes([byte | (0x80 if length else 0)])
            if not length:
                break
        self.sock.sendall(bytes([kind]) + encoded + body)

    def subscribe(self, topic):
        self.packet_id += 1
        self.send(0x82, self.packet_id.to_bytes(2, "big") + self.text(topic) + b"\x00")

    def publish(self, topic, payload, qos=0):
        self.packet_id += 1
        self.send(0x30 | (qos << 1), self.text(topic) + (self.packet_id.to_bytes(2, "big") if qos else b"") + payload)

    def close(self):
        self.send(0xE0, b"")
        self.sock.close()


def selftest():
    recorder = Recorder()
    recorder.start()
    connection = _Client(recorder.port, "admin", "x", "abc")
    connection.subscribe("disp/abc/dn/ctrl")
    connection.publish("disp/abc/up/log", b"hello", qos=1)
    connection.publish("disp/admin/up/log", b"stray", qos=0)
    time.sleep(0.5)
    connection.close()
    recorder.stop()
    ok = (recorder.clients and recorder.clients[0]["client"] == "abc" and recorder.clients[0]["user"] == "admin"
          and recorder.topics() == ["disp/abc/dn/ctrl", "disp/abc/up/log", "disp/admin/up/log"]
          and strays(recorder, "abc") == [("publish", "disp/admin/up/log")]
          and strays(recorder, "abd") != [])
    print("mqtt_recorder selftest:", "ok: a client, its subscription and both publishes are seen, and the stray is named"
          if ok else f"FAILED {recorder.clients} {recorder.events}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(selftest() if sys.argv[1:] == ["selftest"] else sys.exit(__doc__))
