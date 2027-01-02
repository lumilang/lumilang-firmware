#!/usr/bin/env python3
"""A panel paired over wss:// meets a server certificate outside its dates, on the booted emulator.

Full lab (espsim boots the esp32c3 image, the test's server answers on the lab's loopback, 10.0.2.2 for SLIRP):

    python3 panel/test/qemu_cert_dates.py [--no-build] [--forget-offered|--forget-absent]

The server is a TLS WebSocket that answers an MQTT CONNECT, with a certificate of the test's own authority, which the
emulator build takes among the public ones (TESTCA). The clock is the real one from NTP, or set by CLOCKSET (which overrides it). It runs:
a good certificate: connects. An expired one: refused, said on the glass, no connect, and when the
certificate is renewed the panel connects again by itself. A good certificate and a clock answered far ahead (NTP is asked again at once and
corrects it), far behind (no second asking within five minutes) or before the floor (taken); and a wrong clock that outlives a restart is not judged. Then the way out: whether Settings offers
Forget server for this link, that a tap over the control channel does not take it and a finger does, and that the
panel then holds no server and joins as a new one. Prints the glass's words at each step.

@req SEC-65 @req SEC-40
"""
import argparse
import re
import base64
import datetime as dt
import hashlib
import json
import os
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "panel" / "tools"))
import espsim  # noqa: E402

from cryptography import x509  # noqa: E402
from cryptography.hazmat.primitives import hashes, serialization  # noqa: E402
from cryptography.hazmat.primitives.asymmetric import ec  # noqa: E402
from cryptography.x509.oid import NameOID  # noqa: E402

ESPSIM = [sys.executable, str(ROOT / "panel" / "tools" / "espsim.py")]
os.environ.setdefault("SIM_DISPLAY", "none")
PORT = int(os.environ.get("CERT_DATES_PORT", "8443"))
NAME = "panel.test"
fails = []
NOW = dt.datetime.now(dt.timezone.utc).replace(microsecond=0)


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


def note(what):
    print(f"        {what}", flush=True)


# ---------------------------------------------------------------- the server's certificates
def make_authority():
    key = ec.generate_private_key(ec.SECP256R1())
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "Test Authority")])
    cert = (x509.CertificateBuilder().subject_name(name).issuer_name(name).public_key(key.public_key())
            .serial_number(1).not_valid_before(NOW - dt.timedelta(days=3650)).not_valid_after(NOW + dt.timedelta(days=3650))
            .add_extension(x509.BasicConstraints(ca=True, path_length=None), critical=True)
            .sign(key, hashes.SHA256()))
    return key, cert


def make_leaf(authority, first, last, serial):
    key = ec.generate_private_key(ec.SECP256R1())
    cert = (x509.CertificateBuilder().subject_name(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, NAME)]))
            .issuer_name(authority[1].subject).public_key(key.public_key()).serial_number(serial)
            .not_valid_before(first).not_valid_after(last)
            .add_extension(x509.SubjectAlternativeName([x509.DNSName(NAME)]), critical=False)
            .sign(authority[0], hashes.SHA256()))
    return key, cert


def make_served(authority, address):
    """The authority's PEM, and a server's (certificate then key) for an IP address the panel dials by number: good from two
    days ago for a month."""
    import ipaddress
    key = ec.generate_private_key(ec.SECP256R1())
    names = x509.SubjectAlternativeName([x509.DNSName(address), x509.IPAddress(ipaddress.ip_address(address))])
    cert = (x509.CertificateBuilder().subject_name(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, address)]))
            .issuer_name(authority[1].subject).public_key(key.public_key()).serial_number(7)
            .not_valid_before(NOW - dt.timedelta(days=2)).not_valid_after(NOW + dt.timedelta(days=30))
            .add_extension(names, critical=False).sign(authority[0], hashes.SHA256()))
    pem = serialization.Encoding.PEM
    return authority[1].public_bytes(pem), cert.public_bytes(pem) + key.private_bytes(pem, serialization.PrivateFormat.PKCS8, serialization.NoEncryption())


def bundle_hex(authority):
    """esp_crt_bundle's layout for one authority: u32 offset, then u16 name length, u16 key length, name, key."""
    name = authority[1].subject.public_bytes()
    spki = authority[1].public_key().public_bytes(serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo)
    blob = struct.pack("<I", 4) + struct.pack("<HH", len(name), len(spki)) + name + spki
    return blob.hex()


class Server:
    """TLS, WebSocket (subprotocol mqtt) and just enough MQTT to answer CONNECT, SUBSCRIBE and PINGREQ."""

    def __init__(self, work):
        self.work, self.events, self.leaf, self.live, self.stop = Path(work), [], None, [], False
        self.sock = None

    def use(self, leaf):
        key, cert = leaf
        pem = self.work / "leaf.pem"
        pem.write_bytes(cert.public_bytes(serialization.Encoding.PEM) +
                        key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        context.maximum_version = ssl.TLSVersion.TLSv1_2
        context.load_cert_chain(pem)
        self.leaf = context

    def start(self):
        self.stop = False
        self.sock = socket.socket()
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("0.0.0.0", PORT))
        self.sock.listen(4)
        threading.Thread(target=self.accept, daemon=True).start()

    def close(self):
        """The server is gone: the listener and every connection."""
        self.stop = True
        if self.sock:
            self.sock.close()
        self.drop()

    def drop(self):
        for conn in list(self.live):
            try:
                conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            conn.close()
        self.live.clear()

    def accept(self):
        while not self.stop:
            try:
                raw, _ = self.sock.accept()
            except OSError:
                return
            threading.Thread(target=self.serve, args=(raw,), daemon=True).start()

    def serve(self, raw):
        try:
            conn = self.leaf.wrap_socket(raw, server_side=True)
        except (ssl.SSLError, OSError) as why:
            self.events.append((time.time(), "tls-refused", str(why)[:60]))
            raw.close()
            return
        self.live.append(conn)
        try:
            head = b""
            while b"\r\n\r\n" not in head:
                head += conn.recv(1024)
            key = next(l.split(b":", 1)[1].strip() for l in head.split(b"\r\n") if l.lower().startswith(b"sec-websocket-key"))
            accept = base64.b64encode(hashlib.sha1(key + b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest())
            conn.sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                         accept + b"\r\nSec-WebSocket-Protocol: mqtt\r\n\r\n")
            self.events.append((time.time(), "tls-ok", ""))
            while True:
                payload = self.frame(conn)
                if payload is None:
                    break
                kind = payload[0] >> 4
                if kind == 1:
                    self.events.append((time.time(), "connect", ""))
                    self.send(conn, b"\x20\x02\x00\x00")
                elif kind == 8:
                    pid, rest, topics = payload[2:4], payload[4:], 0
                    while rest:
                        size = struct.unpack(">H", rest[:2])[0]
                        rest, topics = rest[2 + size + 1:], topics + 1
                    self.send(conn, bytes([0x90, 2 + topics]) + pid + b"\x00" * topics)
                elif kind == 12:
                    self.send(conn, b"\xd0\x00")
        except (OSError, ssl.SSLError, StopIteration, IndexError):
            pass
        finally:
            if conn in self.live:
                self.live.remove(conn)
            conn.close()

    @staticmethod
    def frame(conn):
        def take(n):
            data = b""
            while len(data) < n:
                part = conn.recv(n - len(data))
                if not part:
                    raise OSError("closed")
                data += part
            return data
        try:
            head = take(2)
            size = head[1] & 0x7F
            size = struct.unpack(">H", take(2))[0] if size == 126 else struct.unpack(">Q", take(8))[0] if size == 127 else size
            mask = take(4) if head[1] & 0x80 else b"\0\0\0\0"
            data = bytes(b ^ mask[i % 4] for i, b in enumerate(take(size)))
        except OSError:
            return None
        return None if head[0] & 0x0F == 8 else (data if head[0] & 0x0F in (1, 2) and data else b"\xff")

    @staticmethod
    def send(conn, payload):
        conn.sendall(bytes([0x82, len(payload)]) + payload)

    def count(self, kind, since):
        return sum(1 for when, what, _ in self.events if what == kind and when >= since)


# ---------------------------------------------------------------- the panel
def sim(*args):
    """An espsim command's output; a command that fails stops the test, so an empty answer never means 'could not look'."""
    done = subprocess.run([*ESPSIM, *args], capture_output=True, text=True)
    if done.returncode and args[0] != "stop":   # stop of an emulator that is not running is the one failure that is fine
        raise SystemExit(f"espsim {' '.join(args)} failed ({done.returncode}): {done.stderr[-300:]}")
    return done.stdout


def door(line, pattern, timeout=8.0):
    off = espsim.log_size()
    espsim.send(line)
    return espsim.wait_for(pattern, off, timeout) or ""


def glass():
    """What the Settings sheet's control row says, then the sheet shut."""
    sim("drag", "160", "1", "160", "200")
    time.sleep(1)
    tree = json.loads(sim("tree", "--json") or "[]")
    text = next((w["text"] for w in tree if w.get("name") == "set_link"), None)
    forget = any(w.get("name") == "set_forget" and not w.get("hidden") for w in tree)
    sim("click", "set_close")
    return text, forget


def until(server, kind, since, seconds):
    end = time.time() + seconds
    while time.time() < end:
        if server.count(kind, since):
            return time.time() - since
        time.sleep(0.5)
    return None


def unix(moment):
    return int(moment.timestamp())


HOSTS = Path("/etc/hosts")
NO_NTP = "127.0.0.1 pool.ntp.org   # qemu_cert_dates: the panel's NTP goes nowhere"


def ntp_blocked(blocked):
    """The panel asks pool.ntp.org through the emulator's resolver, which reads this machine's hosts file: pointed at the panel's
    own loopback the question is never answered."""
    kept = "".join(l for l in HOSTS.read_text().splitlines(True) if NO_NTP not in l)
    HOSTS.write_text(kept + (NO_NTP + "\n" if blocked else ""))


def main():
    try:
        return run()
    finally:
        ntp_blocked(False)


def asked_again():
    return len(re.findall(r"asking NTP again", Path(espsim.SER_LOG).read_text(errors="replace")))


def wrong_clocks(server):
    note("4. a good certificate, the clock answered wrongly (NTP was asked again once, in step 1b: not again within five minutes)")
    behind = dt.datetime(2026, 1, 2, tzinfo=dt.timezone.utc)
    door("CLOCKSET %d" % unix(behind), r"@@OK CLOCKSET|@@ERR")
    mark = time.time()
    server.drop()
    time.sleep(30)
    words, _ = glass()
    check(server.count("connect", mark) == 0 and words and "not valid y" in words, f"a year behind: refused, and the glass says 'not valid yet' ({words!r})")
    check(asked_again() == 1, "a second refusal within five minutes does not ask NTP again (no flood)")
    door("CLOCKSET %d" % unix(NOW), r"@@OK CLOCKSET|@@ERR")
    check(until(server, "connect", mark, 60) is not None, "the right time comes and the panel connects by itself")
    door("CLOCKSET %d" % unix(dt.datetime(2024, 6, 1, tzinfo=dt.timezone.utc)), r"@@OK CLOCKSET|@@ERR")
    mark = time.time()
    server.drop()
    check(until(server, "connect", mark, 40) is not None, "before the floor: dates are not judged, the panel connects")
    door("CLOCKSET %d" % unix(NOW), r"@@OK CLOCKSET|@@ERR")


def ntp_corrects(server):
    note("1b. a clock answered a century ahead: refused, NTP is asked again at once, and the panel then judges again")
    ahead = dt.datetime(2099, 1, 1, tzinfo=dt.timezone.utc)
    off = espsim.log_size()
    door("CLOCKSET %d" % unix(ahead), r"@@OK CLOCKSET|@@ERR")
    mark = time.time()
    server.drop()
    espsim.wait_for(r"asking NTP again", off, 60)   # the panel's next handshake is the refusal
    words, _ = glass()
    check(server.count("connect", mark) == 0 and words and "expired" in words, f"a century ahead: refused, and the glass says 'expired' ({words!r})")
    check(asked_again() == 1, "the refusal asked NTP again, once")
    got = until(server, "connect", mark, 90)
    check(got is not None, "NTP's answer sets the clock and the panel connects by itself" + (f" after {got:.0f} s" if got else ""))


def after_restart(server, authority):
    note("6. a wrong clock does not outlive a restart: the time is unknown until it is answered in this boot")
    ntp_blocked(True)
    door("CLOCKSET %d" % unix(NOW + dt.timedelta(days=3650)), r"@@OK CLOCKSET|@@ERR")
    bare = door("RESTART", r"@@ERR RESTART.*", 10)
    board = re.search(r"RESTART (\S+)\n?$", bare.strip().splitlines()[-1] if bare.strip() else "")
    check(board is not None, "the bare RESTART names the board")
    mark = time.time()
    off = espsim.log_size()
    espsim.send("RESTART " + (board.group(1) if board else ""))
    check("@@READY" in (espsim.wait_for(r"@@READY", off, 120) or ""), "the panel restarts")
    door(f"TESTCA {bundle_hex(authority)}", r"@@OK TESTCA|@@ERR TESTCA")
    server.drop()
    got = until(server, "connect", mark, 90)
    check(got is not None, "after the restart the panel connects: no answered clock, no dates judged" + (f" ({got:.0f} s)" if got else ""))
    log = Path(espsim.SER_LOG).read_text(errors="replace")
    check("outside its dates" not in log[log.rfind("@@READY"):], "and the restart's boot judged no date by the wrong clock")
    ntp_blocked(False)


def way_out(server, expired):
    note("5. the way out: the certificate lapsed and nobody renews it")
    server.use(expired)
    server.drop()
    time.sleep(30)
    words, forget = glass()
    note(f"the glass says {words!r}; Forget server offered: {forget}")
    if forget:
        door("HANDGATE 1", r"@@OK HANDGATE")
        sim("drag", "160", "1", "160", "200")
        time.sleep(1)
        off = espsim.log_size()
        sim("click", "set_forget")
        check("@@VERBHAND" in (espsim.wait_for(r"@@VERBHAND|@@VERB \{", off, 8) or ""), "a tap over the control channel does not open the question")
        sim("click", "--finger", "set_forget")
        time.sleep(1)
        off = espsim.log_size()
        sim("click", "set_forget_go")
        refused = espsim.wait_for(r"@@VERBHAND|@@READY", off, 8) or ""
        check("@@VERBHAND" in refused, "nor take it")
        off = espsim.log_size()
        sim("click", "--finger", "set_forget_go")
        came = espsim.wait_for(r"@@READY", off, 90) or ""
        check("@@READY" in came, "a finger opens the question and takes it, and the panel restarts")
        gone = door("keep get mqtt-link uri", r'"t":"keep"')
        check("ESP_ERR" in gone, "afterwards it keeps no server")
        wifi = door("id", r'"t":"panel".*\}')
        check('"wifi":true' in wifi, "and keeps its Wi-Fi")
        time.sleep(15)
        words, _ = glass()
        note(f"the glass then says: {words!r}")


def run():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--forget-offered", action="store_true", help="the build must offer Forget server for this link")
    ap.add_argument("--forget-absent", action="store_true", help="the build must not (the base's behaviour)")
    a = ap.parse_args()
    if not a.no_build:
        subprocess.run([*ESPSIM, "build", "launcher", "mqtt-link", "lumilang-remote"], check=True, env=dict(os.environ, PLUG_LINK="openeth"))
    work = tempfile.mkdtemp(prefix="certdates")
    authority = make_authority()
    good = make_leaf(authority, NOW - dt.timedelta(days=30), NOW + dt.timedelta(days=60), 2)
    expired = make_leaf(authority, NOW - dt.timedelta(days=90), NOW - dt.timedelta(days=1), 3)
    server = Server(work)
    server.use(good)
    server.start()

    sim("stop")
    espsim.blank_nvs()
    sim("start")
    sim("wait-boot", "--timeout", "120")
    for how, key, value in (("set", "id", "panel_a"), ("secret", "pass", "pw"), ("set", "cn", f"name:{NAME}"),
                            ("set", "uri", f"wss://10.0.2.2:{PORT}/api/lumilang/mqtt")):
        door(f"keep {how} mqtt-link {key} {value}", r'"t":"keep"')
    off = espsim.log_size()
    espsim.send("wifi Bench%20Net pw")
    espsim.wait_for(r"@@READY", off, 120)
    ca = door(f"TESTCA {bundle_hex(authority)}", r"@@OK TESTCA|@@ERR TESTCA")
    check("@@OK TESTCA" in ca, "the emulator takes the test's authority among the public ones")
    note("1. a certificate inside its dates, the clock as NTP gave it")
    mark = time.time()
    check(until(server, "connect", mark, 90) is not None, "the panel connects")
    ntp_corrects(server)
    door("CLOCKSET %d" % unix(NOW), r"@@OK CLOCKSET|@@ERR")

    note("2. the clock is answered and right; the server's certificate has expired")
    server.use(expired)
    mark = time.time()
    server.drop()
    time.sleep(35)
    check(server.count("connect", mark) == 0, "no connect while the certificate is outside its dates")
    check(asked_again() == 1, "and a refusal within five minutes of the last asking does not ask NTP again")
    words, forget = glass()
    check(words is not None and "expired" in words, f"the glass says so ({words!r})")
    note(f"Forget server offered in Settings: {forget}")
    if a.forget_offered:
        check(forget, "and Settings offers Forget server for this link")
    if a.forget_absent:
        check(not forget, "Settings offers no Forget server for this link (the base)")

    note("2b. a certificate no authority of the panel vouches for, also expired: not reported as expired, no NTP asking")
    foreign = make_leaf(make_authority(), NOW - dt.timedelta(days=90), NOW - dt.timedelta(days=1), 4)
    server.use(foreign)
    mark = time.time()
    server.drop()
    time.sleep(35)
    words, _ = glass()
    check(server.count("connect", mark) == 0 and words and "expired" not in words and "not valid" in words,
          f"a foreign certificate that is also expired is refused, and not called expired ({words!r})")
    check(asked_again() == 1, "and it asks NTP nothing")

    note("3. the certificate is renewed: no restart, no touch")
    server.use(good)
    mark = time.time()
    seconds = until(server, "connect", mark, 60)
    check(seconds is not None, "the panel connects again by itself" + (f" after {seconds:.0f} s" if seconds else ""))
    words, _ = glass()
    note(f"the glass then says: {words!r}")

    wrong_clocks(server)
    after_restart(server, authority)
    way_out(server, expired)
    server.close()
    print(f"qemu_cert_dates: {len(fails)} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
