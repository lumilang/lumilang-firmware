#!/usr/bin/env python3
"""A certificate's dates are judged by the panel's clock once it is known, and not before (SEC-65), on the host.

Builds ESP-IDF's mbedTLS as the image has it, links panel/main/tls_dates.c with the chain verification wrapped as the image
links it, makes a throwaway authority and three server certificates (inside their dates, expired, not yet valid), serves each with
`openssl s_server` on loopback, and runs test_tls_dates.c's real handshakes with the panel's clock answering what each case says.

    python3 panel/test/test_tls_dates.py            the panel as it is built
    python3 panel/test/test_tls_dates.py --before   mbedTLS alone: what the panel did, and fails

@req SEC-65
"""
import argparse
import calendar
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path[:0] = [str(ROOT / "plugin" / "host"), str(HERE), str(ROOT / "tools")]
import live_panel  # noqa: E402  - tls_library()
import test_plug_verify  # noqa: E402  - crypto_library() and the host compiler
import test_tls_receive  # noqa: E402

OPENSSL_CONFIG = """[ca]
default_ca = main
[main]
database = index.txt
serial = serial
new_certs_dir = .
default_md = sha256
policy = anything
unique_subject = no
email_in_dn = no
[anything]
commonName = supplied
[authority]
basicConstraints = critical, CA:TRUE
keyUsage = critical, keyCertSign
[server]
basicConstraints = CA:FALSE
keyUsage = digitalSignature
extendedKeyUsage = serverAuth
subjectAltName = DNS:localhost
"""
# (name, notBefore, notAfter) as `openssl ca` writes them; the clock the test calls "now" is 2026-12-29.
CERTIFICATES = (("valid", "20260102000000Z", "20360101000000Z"), ("expired", "20260102000000Z", "20260601000000Z"),
                ("future", "20270601000000Z", "20361231000000Z"))


def seconds(text):
    return calendar.timegm(time.strptime(text, "%Y-%m-%d"))


def openssl(*arguments, cwd):
    subprocess.run(["openssl", *arguments], cwd=cwd, check=True, capture_output=True)


def authority_and_certificates(folder):
    (folder / "openssl.cnf").write_text(OPENSSL_CONFIG)
    (folder / "index.txt").write_text("")
    (folder / "serial").write_text("01\n")
    key = ["-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes"]
    openssl("req", "-new", *key, "-keyout", "ca.key", "-out", "ca.csr", "-subj", "/CN=Test authority", cwd=folder)
    openssl("ca", "-config", "openssl.cnf", "-selfsign", "-batch", "-notext", "-in", "ca.csr", "-keyfile", "ca.key", "-out", "ca.pem",
            "-startdate", "20200101000000Z", "-enddate", "20400101000000Z", "-extensions", "authority", cwd=folder)
    # A certificate no authority of the panel vouches for, signed by itself and expired: the dates are not what is wrong with it.
    openssl("req", "-new", *key, "-keyout", "foreign.key", "-out", "foreign.csr", "-subj", "/CN=localhost", cwd=folder)
    openssl("ca", "-config", "openssl.cnf", "-selfsign", "-batch", "-notext", "-in", "foreign.csr", "-keyfile", "foreign.key",
            "-out", "foreign.pem", "-startdate", "20200101000000Z", "-enddate", "20260601000000Z", "-extensions", "server", cwd=folder)
    for name, start, end in CERTIFICATES:
        openssl("req", "-new", *key, "-keyout", f"{name}.key", "-out", f"{name}.csr", "-subj", "/CN=localhost", cwd=folder)
        openssl("ca", "-config", "openssl.cnf", "-batch", "-notext", "-in", f"{name}.csr", "-keyfile", "ca.key", "-cert", "ca.pem",
                "-out", f"{name}.pem", "-startdate", start, "-enddate", end, "-extensions", "server", cwd=folder)


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def transfer_call_sites():
    """Every firmware transfer drops dates: a call site that went back to the bundle's own attach would judge them."""
    fails = []
    ota = (ROOT / "panel" / "main" / "panel_ota.c").read_text()
    if ota.count(".crt_bundle_attach = tls_dates_undated") != ota.count(".crt_bundle_attach") or "tls_dates_undated" not in ota:
        fails.append("panel_ota.c: a fetch of the manifest or the image does not use tls_dates_undated")
    chain = (ROOT / "panel" / "components" / "chainload" / "chain_fetch.c").read_text()
    if "tls_dates_undated(config)" not in chain:
        fails.append("chain_fetch.c: the chain-load fetch does not use tls_dates_undated")
    return fails


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--before", action="store_true", help="what the panel did before: no dates judged, the bundle's own attach")
    args = parser.parse_args()
    sites = transfer_call_sites()
    for site in sites:
        print("  FAIL ", site)
    if sites:
        return 1
    library, crypto_includes = test_plug_verify.crypto_library()
    tls, tls_includes = live_panel.tls_library(crypto_includes)
    real = ROOT / "plugin" / "host" / "real"
    with tempfile.TemporaryDirectory(prefix="tls-dates-") as scratch:
        folder = Path(scratch)
        authority_and_certificates(folder)
        binary = folder / "test_tls_dates"
        sources = [HERE / "test_tls_dates.c", real / "real_tls.c"] + ([] if args.before else [ROOT / "panel" / "main" / "tls_dates.c"])
        flags = ["-DBEFORE"] if args.before else ["-Wl,--wrap=mbedtls_x509_crt_verify_restartable"]
        built = subprocess.run(
            [test_plug_verify.harness.CC, "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-o", str(binary), *flags,
             f"-I{real}", f"-I{ROOT / 'plugin' / 'host' / 'shim'}", f"-I{ROOT / 'panel' / 'main'}",
*tls_includes, *map(str, sources), str(tls), str(library)],
            capture_output=True, text=True)
        if built.returncode:
            sys.exit(f"test_tls_dates: build failed:\n{built.stderr[-4000:]}")
        servers, ports = [], []
        try:
            for name in [n for n, _, _ in CERTIFICATES] + ["foreign"]:
                port = free_port()
                ports.append(str(port))
                servers.append(subprocess.Popen(["openssl", "s_server", "-accept", f"127.0.0.1:{port}", "-cert", f"{name}.pem", "-key",
                                                 f"{name}.key", "-tls1_2", "-quiet", "-www"], cwd=folder, stdout=subprocess.DEVNULL,
                                                stderr=subprocess.DEVNULL, stdin=subprocess.PIPE))
            for port in ports:
                for _ in range(100):
                    try:
                        socket.create_connection(("127.0.0.1", int(port)), 1).close()
                        break
                    except OSError:
                        time.sleep(0.05)
            env = {"PANEL_AUTHORITIES": str(folder / "ca.pem")}
            done = subprocess.run([str(binary), *ports, str(seconds("2026-12-29")), str(seconds("2025-06-01")), str(seconds("2040-01-01"))],
                                  capture_output=True, text=True, env=env, timeout=120)
        finally:
            for server in servers:
                server.kill()
    print(done.stdout, end="")
    if done.returncode:
        print(done.stderr[-2000:], file=sys.stderr)
    return done.returncode or (0 if args.before else test_tls_receive.main())   # the other file every connection is linked with


if __name__ == "__main__":
    sys.exit(main())
