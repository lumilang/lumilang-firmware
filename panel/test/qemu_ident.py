#!/usr/bin/env python3
"""The panel's identity in QEMU: none and no id without a link, then key, id and self-signed certificate made
once the link and the clock are up, the id derived from the key and not the MAC, and the same after a restart.

Full lab only (a NIC, and the lab build's broker so mqtt-link starts):

    python3 panel/test/qemu_ident.py [--no-build]

QEMU's link is open_eth, not RF: this proves the flow, not the RNG's entropy.

@req SEC-10
"""
import argparse
import base64
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "panel" / "tools"))
import espsim  # noqa: E402
from qemu_setup_door import ANNOUNCE, check, door, fails, sim  # noqa: E402  - the same console helpers

IDENT = r'\{"t":"ident"[^\n]*\}'
MADE = r"identity ([0-9a-f]{32}) \("


def ident_state():
    m = re.search(IDENT, door("ident state", IDENT))
    return json.loads(m.group(0)) if m else {}


def openssl(*args, data=None):
    return subprocess.run(["openssl", *args], input=data, capture_output=True, check=False)


def self_cert():
    """`ident cert` as DER, or b''."""
    m = re.search(r'"cert":"([A-Za-z0-9+/=]+)"', door("ident cert", IDENT))
    return base64.b64decode(m.group(1)) if m else b""


def unplugged():
    """Take the NIC's link down before the firmware's DHCP (SIM_NET=none cannot: QEMU then adds its default NIC)."""
    for _ in range(200):
        if Path(espsim.QMP_SOCK).exists():
            break
        time.sleep(0.05)
    espsim.qmp("set_link", {"name": "open_eth.0", "up": False})   # exits if QMP does not answer


def without_link():
    """A fresh board whose link stays down: no key, no id, no certificate. Returns the MAC its boot line names."""
    espsim.blank_nvs()
    sim("restart")
    unplugged()
    sim("wait-boot", "--timeout", "90")
    start = espsim.log_size()
    mac = re.search(r'"mac":"([0-9A-F:]{17})"', door("id", ANNOUNCE))
    mac = mac.group(1).replace(":", "").lower() if mac else ""
    check(len(mac) == 12, "the boot line names the board's MAC")
    time.sleep(30)   # long past the boot; still no link
    st = ident_state()
    check(st.get("state") == "none" and st.get("id", "x") is None, f"no link: no key and no id ({st})")
    check(not self_cert(), "and no certificate")
    log = espsim.log_since(start)
    check("link=none" in log and not re.search(MADE, log), "the link stayed down, and nothing was made")
    sim("stop")
    return mac


def cert_says(der):
    """openssl's subject/issuer text, the certificate key's DER SPKI, and whether -x509_strict verifies it."""
    with tempfile.TemporaryDirectory() as t:
        pem = Path(t, "c.pem")
        pem.write_bytes(openssl("x509", "-inform", "DER", data=der).stdout)
        text = openssl("x509", "-in", str(pem), "-noout", "-subject", "-issuer").stdout.decode()
        spki = openssl("pkey", "-pubin", "-outform", "DER",
                       data=openssl("x509", "-in", str(pem), "-noout", "-pubkey").stdout).stdout
        ver = openssl("verify", "-x509_strict", "-check_ss_sig", "-CAfile", str(pem), str(pem))
    return text, spki, ver


def with_link(mac):
    """Booted with a link: the identity is made, named by the door, and in the certificate. Returns (id, DER)."""
    sim("restart")
    m = re.search(MADE, espsim.wait_for(MADE, espsim.log_size(), 120) or "")
    check(m is not None, "with a link and the clock, the identity is made and its id said")
    st = ident_state()
    ident = st.get("id") or ""
    check(m is not None and ident == m.group(1) and st.get("state") == "key-made", f"the door names it ({st})")
    der = self_cert()
    text, spki, ver = cert_says(der)
    check(f"subject=CN = {ident}" in text and f"issuer=CN = {ident}" in text, "the certificate's CN is the id, as issuer too")
    check(len(spki) == 91 and hashlib.sha256(spki).hexdigest()[:32] == ident,
          "and the id is SHA-256 of its public key's SPKI, 128 bits")
    check(len(mac) == 12 and mac not in text.lower() and bytes.fromhex(mac) not in der,
          "no MAC in the certificate, hex or raw")
    check(ver.returncode == 0, f"openssl verify -x509_strict accepts it ({ver.stdout.decode().strip()})")
    return ident, der


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--no-build", action="store_true", help="boot the last build")
    a = ap.parse_args()
    if not os.environ.get("PANEL_MQTT_URI"):
        sys.exit("qemu_ident: needs a full lab's PANEL_MQTT_* (lab skill), or mqtt-link never starts")
    if not a.no_build:
        subprocess.run(["espsim", "build", "launcher", "mqtt-link"], check=True,
                       env=dict(os.environ, PLUG_LINK="openeth"))
    start = espsim.log_size()
    ident, der = with_link(without_link())
    door("restart", r"restarting")
    again = re.search(MADE, espsim.wait_for(MADE, espsim.log_size(), 120) or "")
    check(again is not None and again.group(1) == ident, "after a restart: the same id")
    check(self_cert() == der, "and the same certificate")
    check("identity not made" not in espsim.log_since(start), "nothing failed on the way")
    sim("stop")
    print(f"qemu_ident: {'FAIL' if fails else 'ok'} ({len(fails)} failed)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
