#!/usr/bin/env python3
"""The TLS receive buffer follows the size of the message (SEC-65), on the host.

Builds ESP-IDF's mbedTLS with its dynamic buffer and panel/main/tls_receive.c, linked as the image links them, and connects to a server whose
handshake messages arrive in records of several sizes: `openssl s_server` behind a relay that divides them anew, which TLS allows. Every
connection must end as it does with a buffer of the full size, and the address sanitizer watches the memory.

    python3 panel/test/test_tls_receive.py            the panel as it is built
    python3 panel/test/test_tls_receive.py --before   ESP-IDF alone, which fails

test_tls_dates.py runs it in CI. @req SEC-65
"""
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path[:0] = [str(ROOT / "plugin" / "host"), str(HERE), str(ROOT / "tools")]
import live_panel  # noqa: E402  - tls_library()
import test_plug_verify  # noqa: E402  - crypto_library() and the host compiler

HANDSHAKE, HELLO_DONE, LARGEST_RECORD = 22, 14, 16384


def openssl(folder, *arguments):
    subprocess.run(["openssl", *arguments], cwd=folder, check=True, capture_output=True)


def read(connection, count):
    data = b""
    while len(data) < count:
        more = connection.recv(count - len(data))
        if not more:
            raise EOFError
        data += more
    return data


class Relay:
    """A server's handshake messages in records of `size` bytes, the rest as it is."""

    def __init__(self, server, size):
        self.server, self.size = server, size
        self.listener = socket.create_server(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        while True:
            try:
                panel, _ = self.listener.accept()
            except OSError:
                return
            server = socket.create_connection(("127.0.0.1", self.server))
            threading.Thread(target=self.up, args=(panel, server), daemon=True).start()
            threading.Thread(target=self.down, args=(panel, server), daemon=True).start()

    @staticmethod
    def over(*ends):   # the server takes the next connection only when this one has ended
        for end in ends:
            try:
                end.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    @staticmethod
    def up(panel, server):
        try:
            while data := panel.recv(65536):
                server.sendall(data)
        except OSError:
            pass
        Relay.over(panel, server)

    def divided(self, panel, head, messages):
        for at in range(0, len(messages), self.size):
            piece = messages[at:at + self.size]
            panel.sendall(head[:3] + len(piece).to_bytes(2, "big") + piece)

    def down(self, panel, server):
        plain, held, whole = True, b"", 0   # whole: the bytes of `held` that are whole messages
        try:
            while True:
                head = read(server, 5)
                body = read(server, int.from_bytes(head[3:], "big"))
                if plain and head[0] != HANDSHAKE:
                    plain = False
                    self.divided(panel, bytes([HANDSHAKE]) + head[1:], held)
                if not plain:
                    panel.sendall(head + body)
                    continue
                held += body
                last = 0
                while len(held) >= whole + 4 and len(held) >= whole + 4 + int.from_bytes(held[whole + 1:whole + 4], "big"):
                    last = held[whole]
                    whole += 4 + int.from_bytes(held[whole + 1:whole + 4], "big")
                if last == HELLO_DONE:   # the panel answers now
                    self.divided(panel, head, held)
                    held, whole = b"", 0
        except (EOFError, OSError):
            self.over(panel, server)


def certificates(folder):
    openssl(folder, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "ca.key", "-out", "ca.pem", "-days", "3650", "-subj", "/CN=Test authority",
            "-addext", "basicConstraints=critical,CA:TRUE")
    openssl(folder, "genrsa", "-out", "server.key", "2048")   # its signatures all have one length, so a case ends the same way each time
    openssl(folder, "req", "-new", "-key", "server.key", "-out", "server.csr", "-subj", "/CN=localhost")


def certificate(folder, message):
    """A certificate whose TLS message, its header included, has `message` bytes."""
    name, padding = f"server-{message}", max(1, message - 800)
    for _ in range(4):
        (folder / "more.cnf").write_text(f"subjectAltName=DNS:localhost\nnsComment={'x' * padding}\n")
        openssl(folder, "x509", "-req", "-in", "server.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-set_serial", "77", "-days", "3650", "-extfile", "more.cnf",
                "-out", f"{name}.pem")
        openssl(folder, "x509", "-in", f"{name}.pem", "-outform", "DER", "-out", "server.der")
        size = (folder / "server.der").stat().st_size + 10   # the message's header, the list's length and the certificate's
        if size == message:
            return name
        padding += message - size
    raise SystemExit(f"test_tls_receive: no certificate of {message} bytes")


def build(folder, kind):
    """`now`; `before`: without tls_receive.c; `full`: mbedTLS alone, whose buffer always has the full size."""
    library, crypto_includes = test_plug_verify.crypto_library()
    tls, includes = live_panel.tls_library(crypto_includes)
    port = test_plug_verify.mbedtls_tree().parent / "port"
    shim = folder / "shim"
    shim.mkdir(exist_ok=True)
    (shim / "sdkconfig.h").write_text("#pragma once\n#define CONFIG_MBEDTLS_DYNAMIC_BUFFER 1\n#define CONFIG_MBEDTLS_DYNAMIC_FREE_CONFIG_DATA 1\n")
    wrapped = re.search(r"set\(WRAP_FUNCTIONS(.*?)\)", (port.parent / "CMakeLists.txt").read_text(), re.S).group(1).split()
    wrapped = {"now": [*wrapped, "mbedtls_ssl_set_bio"], "before": wrapped, "full": []}[kind]
    cc = [test_plug_verify.harness.CC, "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
          "-D__containerof(at,type,member)=((type *) (void *) ((char *) (at) - __builtin_offsetof(type, member)))", f"-I{shim}", f"-I{port / 'dynamic'}", f"-I{port / 'include'}",
          f"-I{ROOT / 'plugin' / 'host' / 'real'}", f"-I{ROOT / 'plugin' / 'host' / 'shim'}", *includes]
    own = ["-Wall", "-Wextra", "-Werror", "-Dcalloc=test_calloc"]
    test = [*own[:3], *([] if kind == "now" else ["-DBEFORE"])]
    sources = [(source, ["-w", "-DMBEDTLS_ALLOW_PRIVATE_ACCESS", "-DMBEDTLS_DEPRECATED_REMOVED"]) for source in sorted((port / "dynamic").glob("*.c")) if kind != "full"]
    sources += [(HERE / "test_tls_receive.c", test), (ROOT / "plugin" / "host" / "real" / "real_tls.c", ["-w"])]
    sources += [] if kind != "now" else [(ROOT / "panel" / "main" / "tls_receive.c", own)]
    objects = []
    for source, flags in sources:
        objects.append(str(folder / f"{source.stem}.o"))
        subprocess.run([*cc, *flags, "-c", str(source), "-o", objects[-1]], check=True)
    binary = folder / f"test_tls_receive_{kind}"
    subprocess.run([*cc, "-o", str(binary), *objects, *(f"-Wl,--wrap={name}" for name in wrapped), str(tls), str(library)], check=True)
    return binary


def cases():
    """(the certificate message's bytes, the records' bytes, times, no memory for a larger buffer)"""
    largest = 13 + 16384 + 320 - 13 - 5   # what mbedTLS joins: its buffer (ssl_misc.h) without the header before the message and that of the last record
    for size in (64, 300, 1000, 4096, LARGEST_RECORD):
        yield from ((message, size, 1, 0) for message in (900, 4600, 9000))
    yield 900, 1, 1, 0
    yield 4600, 4096, 40, 0
    for size in (1, 1000, 4096, LARGEST_RECORD):
        yield from ((message, size, 1, 0) for message in (largest - 300, largest, largest + 1))
    yield from ((message, 4096, 1, 0) for message in range(largest - 250, largest, 30))   # where joining ends depends on what shares the last record
    yield largest + 1, 4096, 20, 0
    yield 40000, 4096, 1, 0
    yield 4600, 4096, 20, 1
    yield 900, LARGEST_RECORD, 1, 1   # nothing to grow for


def connects(binary, folder, server, size, times, short):
    """What the panel's side says of `times` connections: taken or the error, and how often its buffer grew in one."""
    relay = Relay(server, size)
    try:
        done = subprocess.run([str(binary), str(relay.port), str(times), str(short)], capture_output=True, text=True, env={"PANEL_AUTHORITIES": str(folder / "ca.pem")}, timeout=60)
    finally:
        relay.listener.close()
    said = done.stdout.split()
    if done.returncode or len(said) != 2:
        return "ended badly", 0, "\n".join(line for line in done.stderr.splitlines() if "ERROR" in line or line.lstrip().startswith("#"))[:900]
    return "taken" if said[0] == "taken" else "refused", int(said[1]), said[0]


class Servers:
    """One `openssl s_server` for each size of its certificate."""

    def __init__(self, folder):
        self.folder, self.ports, self.running = folder, {}, []

    def port(self, message):
        if message in self.ports:
            return self.ports[message]
        name = certificate(self.folder, message)
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = self.ports[message] = probe.getsockname()[1]
        self.running.append(subprocess.Popen(["openssl", "s_server", "-accept", f"127.0.0.1:{port}", "-cert", f"{name}.pem", "-key", "server.key", "-tls1_2", "-quiet"],
                                             cwd=self.folder, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, stdin=subprocess.PIPE))
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", port), 1).close()
                break
            except OSError:
                time.sleep(0.05)
        return port


def main():
    wrong = ran = 0
    with tempfile.TemporaryDirectory(prefix="tls-receive-") as scratch:
        folder = Path(scratch)
        certificates(folder)
        binary, full = build(folder, "before" if "--before" in sys.argv else "now"), build(folder, "full")
        if "--before" not in sys.argv and subprocess.run([str(binary)]).returncode:
            print("  FAIL  a message whose beginning is gone, or a connection with functions of its own")
            wrong += 1
        servers = Servers(folder)
        try:
            for message, size, times, short in cases():
                port = servers.port(message)
                said, grew, why = connects(binary, folder, port, size, times, short)
                wanted = "refused" if short and size < message else connects(full, folder, port, size, 1, 0)[0]
                good = said == wanted and grew <= 1
                ran, wrong = ran + 1, wrong + (not good)
                print(f"  {'ok  ' if good else 'FAIL'}  {message} bytes in records of {size}{f', {times} times' if times > 1 else ''}{', no memory' if short else ''}: "
                      f"{said}, grew {grew} times" + ("" if good else f"; the full size: {wanted}\n{why}"))
        finally:
            for server in servers.running:
                server.kill()
    print(f"test_tls_receive: {ran} cases, wrong: {wrong}")
    return bool(wrong)


if __name__ == "__main__":
    sys.exit(main())
