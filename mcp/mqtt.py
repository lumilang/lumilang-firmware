"""
Enough MQTT 3.1.1 to carry a line protocol, and no more.

This is here rather than `import paho` because mcp/ has no dependencies and
that is a property worth keeping: the server is a single file an agent can be
pointed at, and the moment it needs a package installed it stops being that.
The same reasoning already applies in the other direction - a serial device
wants pyserial, and the emulator does not - so a transport that needs nothing
is the one that fits.

What it does: CONNECT with a username and password over TLS, SUBSCRIBE, PUBLISH
at QoS 0 (retained on request), and read PUBLISHes back. What it does not do:
QoS 1 or 2, will, session resumption, or a keepalive. Those are absences with
consequences, and the ones that matter are:

  - **QoS 0 means a lost message is a hung tool.** Nothing retries and nothing
    notices; the command simply never arrives and the caller waits out its
    deadline. On a LAN through a broker that is up, TCP does the work and this
    is fine. Over a home connection that drops, it is not, and QoS 1 with the
    PUBACK bookkeeping is the fix - perhaps forty lines.
  - **Keepalive is 0, so the broker never times this connection out.** That
    suits a client that speaks in bursts with an operator thinking in between,
    and it means a half-open socket is discovered by a read that never answers
    rather than by the protocol. The device end sets a real keepalive, because
    a panel that has silently lost the broker is the failure that matters.

Single-threaded on purpose. Concurrent read and write on one TLS socket is not
something to assume, and this needs no reader thread: the caller is polling for
a reply it asked for, so reading on the caller's thread is what it wanted
anyway.
"""
# @req DEV-11

from __future__ import annotations

import os
import socket
import ssl
import struct
import time

CONNECT, CONNACK = 0x10, 0x20
PUBLISH = 0x30
SUBSCRIBE, SUBACK = 0x82, 0x90
DISCONNECT = 0xE0

# What the broker said when it refused. Worth naming, because these are the
# three failures a person will actually hit and "connection refused" for all of
# them sends them to the wrong place.
CONNACK_REASON = {
    0: "accepted",
    1: "the broker refused this protocol version",
    2: "the broker rejected the client id",
    3: "the broker is unavailable",
    4: "bad username or password",
    5: "not authorised",
}


class MqttError(RuntimeError):
    pass


def _rlen(n: int) -> bytes:
    """MQTT's variable-length integer: seven bits a byte, high bit continues."""
    out = bytearray()
    while True:
        b, n = n % 128, n // 128
        out.append(b | (0x80 if n else 0))
        if not n:
            return bytes(out)


def _str(s: str) -> bytes:
    b = s.encode("utf8")
    return struct.pack("!H", len(b)) + b


class Client:
    """One connection to one broker."""

    def __init__(self, host: str, port: int = 8883, *, client_id: str,
                 username: str | None = None, password: str | None = None,
                 ca_file: str | None = None, server_name: str | None = None,
                 insecure: bool = False, timeout: float = 10.0) -> None:
        self.host, self.port = host, port
        self.client_id = client_id
        self.username, self.password = username, password
        self.ca_file = ca_file
        # Which name the certificate is checked against, when that is not the
        # name in the address. It exists for exactly one situation and it is
        # the emulator's: the panel reaches the broker through a socat hop at
        # a fixed SLIRP address, so the address it dials is a NAT artefact and
        # the certificate quite correctly does not mention it.
        self.server_name = server_name or host
        self.insecure = insecure
        self.timeout = timeout
        self._sock: ssl.SSLSocket | socket.socket | None = None
        self._buf = b""
        self._pid = 0

    # ------------------------------------------------------------- session

    def connect(self) -> None:
        raw = socket.create_connection((self.host, self.port), self.timeout)
        if self.port == 1883 and not self.ca_file:
            # Reachable and unencrypted. Permitted so a failure can be isolated
            # to TLS, and loud so it is never what a demo quietly ran on.
            print("mqtt: plaintext on 1883 - the credential is on the wire",
                  file=__import__("sys").stderr)
            self._sock = raw
        else:
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
            if self.insecure:
                ctx.check_hostname = False
                ctx.verify_mode = ssl.CERT_NONE
            elif self.ca_file:
                # The fleet's own CA, pinned. Not "the CA bundle plus this
                # one": a private broker vouched for by a public root is a
                # broker anyone who can buy a certificate can impersonate.
                ctx.load_verify_locations(self.ca_file)
            else:
                ctx.load_default_certs()
            self._sock = ctx.wrap_socket(raw, server_hostname=self.server_name)
        self._sock.settimeout(self.timeout)

        flags = 0x02                                  # clean session
        payload = _str(self.client_id)
        if self.username is not None:
            flags |= 0x80
            payload += _str(self.username)
        if self.password is not None:
            flags |= 0x40
            payload += _str(self.password)
        var = _str("MQTT") + bytes([4, flags]) + struct.pack("!H", 0)
        self._send(CONNECT, var + payload)

        kind, body = self._packet(deadline=time.monotonic() + self.timeout)
        if kind is None or kind & 0xF0 != CONNACK:
            raise MqttError("no CONNACK from the broker")
        code = body[1] if len(body) > 1 else 255
        if code:
            raise MqttError(
                f"the broker refused the connection: "
                f"{CONNACK_REASON.get(code, code)}")

    def close(self) -> None:
        if self._sock:
            try:
                self._send(DISCONNECT, b"")
                self._sock.close()
            except OSError:
                pass
            self._sock = None

    # ---------------------------------------------------------------- verbs

    def subscribe(self, topic: str) -> None:
        self._pid += 1
        self._send(SUBSCRIBE, struct.pack("!H", self._pid) + _str(topic)
                   + b"\x00")
        deadline = time.monotonic() + self.timeout
        while True:
            kind, body = self._packet(deadline)
            if kind is None:
                raise MqttError(f"no SUBACK for {topic}")
            if kind & 0xF0 == SUBACK:
                if body[2:3] == b"\x80":
                    raise MqttError(
                        f"the broker refused a subscription to {topic}. Its "
                        f"ACL decides which topics this account may read.")
                return

    def publish(self, topic: str, payload: str | bytes, retain: bool = False) -> None:
        if isinstance(payload, str):
            payload = payload.encode("utf8")
        self._send(PUBLISH | int(retain), _str(topic) + payload)

    def poll(self, deadline: float):
        """Yield (topic, payload) until the deadline, then stop."""
        while True:
            kind, body = self._packet(deadline)
            if kind is None:
                return
            if kind & 0xF0 != PUBLISH:
                continue
            (tlen,) = struct.unpack("!H", body[:2])
            topic = body[2:2 + tlen].decode("utf8", "replace")
            at = 2 + tlen
            if (kind >> 1) & 0x03:                    # QoS > 0 carries an id
                at += 2
            yield topic, body[at:]

    # ----------------------------------------------------------------- wire

    def _send(self, kind: int, body: bytes) -> None:
        if not self._sock:
            raise MqttError("not connected")
        self._sock.sendall(bytes([kind]) + _rlen(len(body)) + body)

    def _packet(self, deadline: float):
        """One packet, or (None, None) at the deadline.

        Framing is done over a buffer rather than by reading exactly as many
        bytes as the header promises, because TLS records and MQTT packets
        have nothing to do with each other: one read can land two replies, and
        a stream of pushed frames arrives as whatever the network felt like.
        """
        while True:
            done = self._parse()
            if done:
                return done
            left = deadline - time.monotonic()
            if left <= 0:
                return None, None
            try:
                self._sock.settimeout(min(left, 0.5))
                chunk = self._sock.recv(8192)
            except (socket.timeout, ssl.SSLWantReadError):
                continue
            except OSError as e:
                raise MqttError(f"the broker connection failed: {e}") from e
            if not chunk:
                raise MqttError("the broker closed the connection")
            self._buf += chunk

    def _parse(self):
        if len(self._buf) < 2:
            return None
        n, mult, at = 0, 1, 1
        while True:
            if at >= len(self._buf):
                return None
            b = self._buf[at]
            n += (b & 0x7F) * mult
            mult *= 128
            at += 1
            if not b & 0x80:
                break
            if mult > 128 ** 3:
                raise MqttError("malformed length from the broker")
        if len(self._buf) < at + n:
            return None
        kind = self._buf[0]
        body = self._buf[at:at + n]
        self._buf = self._buf[at + n:]
        return kind, body


def from_env(prefix: str = "MQTT") -> "Client":
    """A client from the environment, so nothing here holds a credential.

    MQTT_BROKER is host[:port]; MQTT_DEVICE names the panel and therefore its
    topics; MQTT_USER / MQTT_PASS are this server's own account, which is not
    the panel's - the ACL gives a panel its own two topics and the server the
    fleet's, and one credential doing both jobs would give any extracted panel
    the fleet.
    """
    addr = os.environ.get(f"{prefix}_BROKER", "")
    host, _, port = addr.partition(":")
    return Client(host, int(port or 8883),
                  client_id=os.environ.get(f"{prefix}_CLIENT",
                                           f"mcp-{os.getpid()}"),
                  username=os.environ.get(f"{prefix}_USER"),
                  password=os.environ.get(f"{prefix}_PASS"),
                  ca_file=os.environ.get(f"{prefix}_CA"),
                  server_name=os.environ.get(f"{prefix}_SERVER_NAME"),
                  insecure=os.environ.get(f"{prefix}_INSECURE") == "1")
