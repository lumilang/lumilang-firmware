#!/usr/bin/env python3
# @req PLAB-7
# @req PLAB-9
"""
redact — turn a capture of a real device into a recording that may be committed,
and check that a recording still is one.

    redact.py apply    --in DIR --out DIR --rules FILE [--offset N]
    redact.py show     --in DIR --rules FILE        # what would change, writes nothing
    redact.py reredact --in DIR --out DIR --rules FILE
    redact.py check    DIR [DIR...]

Redaction is part of recording, not a tidy-up afterwards. A capture from a real
device carries the identity of that device and of the house it is in: MAC
addresses, serial numbers, UUIDs derived from the MAC, a LAN address plan, the
names somebody gave their rooms, and the account identifier of whatever was
playing. BIZ-4 says a secret must not be readable back through any interface
this project offers, and a fixture file in a repository is such an interface.

## The rule that makes this hard

**A consistent mapping, not a scrub.** Redacting every occurrence
independently produces files that are individually clean and collectively
meaningless, and a plugin tested against them will fail - or worse, pass - for
reasons that have nothing to do with the plugin. The relations in a UPnP
capture that have to survive:

  1. the UUID embeds the MAC. `RINCON_` + `347E5C000004` + `01400` is the six
     bytes of `<MACAddress>34:7E:5C:00:00:04` with the separators removed, and
     `<serialNum>34-7E-5C-00-00-04:B` is the same six bytes again. So one
     identity is redacted once, and the other two forms are *derived* from the
     result.
  2. service UUIDs are suffixes of the device UUID: `..._MS`, `..._MR`.
  3. the topology names its coordinator by the UUID the description defines.
     That link is the topology.
  4. five distinct devices stay five distinct devices. Collapsing them onto one
     replacement hides every multi-zone bug these captures exist to find.
  5. the address in an SSDP LOCATION, in URLBase and in whatever the plugin
     connects to is one address, and stays one address, in a private range.
  6. formats are preserved, because parsers parse them: six hex bytes stay six
     hex bytes, the serial keeps its `:B`, the UUID keeps its `01400`, an
     address stays a dotted quad, a room name keeps a multi-byte codepoint.

Every substitution happens in **one pass** over an alternation, longest key
first, so a replacement can never be re-matched by a later rule - which is how
`Zöne 1` becomes `Zöne 10105` in a tool that loops.

## Two properties that cost nothing now and everything later

**Deterministic.** The same real value maps to the same replacement every
time - the ordinal is assigned by sorted order over the set, not by order of
appearance - so re-recording the same household produces a diff rather than a
new file.

**The map is never written down.** The replacement carries no information
about the original: `00:00:03` is the third MAC in sorted order and nothing
else. There is no key to lose and nobody has to hold one.

## What is not redacted, because it is the evidence

Model names, firmware and API versions, service types and ids, control URLs,
status codes, UPnP error codes and descriptions, and the structure of a fault
envelope. `fault.SetVolume.xml` is valuable *because* it is what a real
speaker said when it refused; a scrubbed fault proves nothing. `--rules`
carries a `keep` list of element names and `apply` fails if any of them
changed, so over-redaction is caught rather than admired.

## reredact, and why it exists

"The suite passes before and after redaction" is the proof that the mapping
preserved everything the plugin depends on. It is also a one-time attestation:
the raw capture must be destroyed, so the before-half can never be run again,
and an attestation nobody can re-run decays into folklore.

`reredact` is the repeatable version. It maps the *committed* fixtures onto a
second, different mapping - same shapes, different values - and the suite is
run against that. It needs no original, it runs forever, and it catches the
one failure the attestation cannot: a test that passes because it was quietly
tuned to the placeholder values rather than to the structure.

    redact.py reredact --in plugin/host/fixtures/sonos-remote \\
                       --out /tmp/rr/sonos-remote \\
                       --rules plugin/host/fixtures/sonos-remote/redaction.json
    FIXTURES=/tmp/rr python3 plugin/host/harness.py test sonos-remote
"""

import argparse
import datetime
import json
import re
import sys
from pathlib import Path

VERSION = "1.0"

# ---------------------------------------------------------------- shapes
#
# The shapes this tool knows. They are UPnP/Sonos-shaped and this file says so
# rather than pretending to be general: a checker that claims to understand
# every protocol understands none of them well enough to say that a reference
# is dangling.

MAC_SEP = re.compile(r"\b([0-9A-Fa-f]{2})([:-])(?:[0-9A-Fa-f]{2}\2){4}[0-9A-Fa-f]{2}\b")
RINCON = re.compile(r"RINCON_([0-9A-Fa-f]{12})")
IPV4 = re.compile(r"\b(?:\d{1,3}\.){3}\d{1,3}\b")
HEX32 = re.compile(r"\b[0-9a-f]{32}\b")
HEX40 = re.compile(r"\b[0-9a-f]{40}\b")
SPOTIFY_TRACK = re.compile(r"spotify:track:([0-9A-Za-z]{22})")
ROOM_ELEM = re.compile(r"<roomName>([^<]*)</roomName>"
                       r"|<CurrentZoneName>([^<]*)</CurrentZoneName>"
                       r"|ZoneName=&quot;([^&]*)&quot;")
SERIAL = re.compile(r"<serialNum>([^<]+)</serialNum>")
SERVED_IP = re.compile(r"(?:LOCATION:\s*|URLBase>|Location=&quot;)"
                       r"http://(\d+\.\d+\.\d+\.\d+)")

# A dotted quad inside a version element is a version, not an address:
# <hardwareVersion>1.20.3.3-2.0</hardwareVersion> is not somebody's LAN.
VERSIONISH = re.compile(r"<[A-Za-z]*[Vv]ersion>[^<]*$")

# Addresses that are not anybody's: unspecified, loopback, the lab's own SLIRP
# segment, the SSDP group, broadcast, and the private block this tool redacts
# into.
ALLOWED_IP = re.compile(r"^(0\.0\.0\.0|127\.\d+\.\d+\.\d+|10\.0\.2\.\d+|"
                        r"239\.255\.255\.250|255\.255\.255\.255|"
                        r"192\.168\.4\.\d+)$")

# The same set minus the block this tool redacts into, so a re-redaction can
# move an address that a first redaction already moved.
NOBODYS_IP = re.compile(r"^(0\.0\.0\.0|127\.\d+\.\d+\.\d+|10\.0\.2\.\d+|"
                        r"239\.255\.255\.250|255\.255\.255\.255)$")

REDACTED_MAC_TAIL = re.compile(r"^[0-9A-Fa-f]{6}0000[0-9A-Fa-f]{2}$")
REDACTED_ROOM = re.compile(r"^Zöne \d+$")

ROOM_BASE = "Zöne"     # keeps a multi-byte codepoint, is obviously synthetic
IP_BASE = "192.168.4."

META = ("recording.json", "redaction.json")


def norm_mac(text):
    """Twelve upper-case hex digits, however the six bytes were written."""
    return re.sub(r"[^0-9A-Fa-f]", "", text).upper()


def mac_forms(hex12):
    """Every spelling of one MAC that a capture might carry."""
    b = [hex12[i:i + 2] for i in range(0, 12, 2)]
    return [":".join(b), "-".join(b), "".join(b),
            ":".join(b).lower(), "-".join(b).lower(), "".join(b).lower()]


def serial_of(hex12):
    return "-".join(hex12[i:i + 2] for i in range(0, 12, 2)) + ":B"


def uuid_of(hex12):
    return "RINCON_%s01400" % hex12


# ------------------------------------------------------------- the mapping

class Mapping:
    """Real value -> replacement, one identity at a time, derived not invented.

    `offset` shifts every ordinal. It is what makes a second, different
    mapping over the same shapes possible, which is what `reredact` runs.
    """

    def __init__(self, offset=0):
        self.offset = offset
        self.mac = {}        # 12 hex upper -> 12 hex upper
        self.ip = {}
        self.room = {}

    def learn(self, macs, ips, rooms):
        for n, real in enumerate(sorted(macs), start=1 + self.offset):
            # The OUI stays: it names the manufacturer, which the capture also
            # states in <manufacturer> and which identifies no one. The three
            # device bytes are the identity and they go.
            self.mac[real] = real[:6] + "0000" + "%02X" % n
        for n, real in enumerate(sorted(ips, key=lambda s: [int(p) for p in s.split(".")]),
                                 start=1 + self.offset):
            self.ip[real] = IP_BASE + str(n)
        for n, real in enumerate(sorted(rooms), start=1 + self.offset):
            self.room[real] = "%s %d" % (ROOM_BASE, n)

    def pairs(self):
        out = []
        for real, new in self.mac.items():
            out += list(zip(mac_forms(real), mac_forms(new)))
        out += list(self.ip.items())
        out += list(self.room.items())
        return out

    def counts(self):
        return {"device identity (MAC, and the UUID and serial derived from it)":
                len(self.mac),
                "network address": len(self.ip),
                "human-chosen room name": len(self.room)}


def seed(texts, rules, again=False):
    """Find the identities in a capture set, before changing anything.

    `again` is a re-redaction: an address this tool already moved into
    192.168.4.0/24 is a value to move again, not a value to leave alone.
    """
    skip = NOBODYS_IP if again else ALLOWED_IP
    macs, ips, rooms = set(), set(), set()
    for text in texts:
        for pat in rules["seed"].get("mac", []):
            for m in re.finditer(pat, text):
                macs.add(norm_mac(m.group(1)))
        for m in MAC_SEP.finditer(text):
            macs.add(norm_mac(m.group(0)))
        for m in RINCON.finditer(text):
            macs.add(m.group(1).upper())
        for m in IPV4.finditer(text):
            if skip.match(m.group(0)):
                continue
            if VERSIONISH.search(text[max(0, m.start() - 200):m.start()]):
                continue
            ips.add(m.group(0))
        for pat in rules["seed"].get("room", []):
            for m in re.finditer(pat, text):
                if m.group(1).strip():
                    rooms.add(m.group(1))
    return macs, ips, rooms


def substitute(text, pairs):
    """Every pair applied in ONE pass, longest key first.

    A loop of str.replace() lets rule B rewrite what rule A just produced -
    `Zöne 1` -> `Zöne 101` -> `Zöne 10101` - which is a silent corruption of
    exactly the relations this tool exists to preserve.
    """
    if not pairs:
        return text
    table = dict(pairs)
    keys = sorted(table, key=len, reverse=True)
    rx = re.compile("|".join(re.escape(k) for k in keys))
    return rx.sub(lambda m: table[m.group(0)], text)


def apply_declared(text, rules):
    for o in rules.get("opaque", []):
        text = re.sub(o["pattern"],
                      lambda m, o=o: m.group(0).replace(
                          m.group(1), o.get("fill", "0") * len(m.group(1))),
                      text)
    for t in rules.get("text", []):
        text = re.sub(t["pattern"],
                      lambda m, t=t: m.group(0).replace(m.group(1), t["with"]),
                      text)
    return text


def kept(text, names):
    out = {}
    for m in re.finditer(r"<(%s)>([^<]*)</\1>" % "|".join(names), text):
        out.setdefault(m.group(1), []).append(m.group(2))
    return out


def fields_touched(text, pairs):
    """Which XML elements and attributes a substitution reached, by name.

    The manifest has to let a reviewer judge whether anything was missed
    without ever seeing the original, and "some values in some files" does not.
    """
    names = set()
    reals = [k for k, _ in pairs]
    for m in re.finditer(r"<([A-Za-z:]+)>([^<]*)</\1>", text):
        if any(r in m.group(2) for r in reals):
            names.add(m.group(1))
    for m in re.finditer(r"([A-Za-z]+)=&quot;([^&]*)&quot;", text):
        if any(r in m.group(2) for r in reals):
            names.add(m.group(1) + "=")
    return names


# ------------------------------------------------------------------ apply

def read_set(src):
    texts, binary = {}, []
    for f in sorted(x for x in src.iterdir() if x.is_file()):
        if f.name in META:
            continue
        raw = f.read_bytes()
        try:
            texts[f.name] = raw.decode("utf-8")
        except UnicodeDecodeError:
            binary.append(f.name)
    return texts, binary


def cmd_apply(a, write=True, offset=0):
    rules = json.loads(Path(a.rules).read_text())
    src = Path(a.inp)
    texts, binary = read_set(src)

    mapping = Mapping(offset)
    mapping.learn(*seed(texts.values(), rules, again=offset != 0))
    pairs = mapping.pairs()

    print("identities found in %s:" % src)
    for real, new in sorted(mapping.mac.items()):
        print("  device  %s -> %s   (uuid %s, serial %s derived)"
              % (":".join(real[i:i + 2] for i in range(0, 12, 2)),
                 ":".join(new[i:i + 2] for i in range(0, 12, 2)),
                 uuid_of(new), serial_of(new)))
    for real, new in sorted(mapping.ip.items()):
        print("  address %-15s -> %s" % (real, new))
    for real, new in sorted(mapping.room.items()):
        print("  room    %-15s -> %s" % (real, new))
    if binary:
        print("  (%s carried no text and is copied unchanged; draw a stand-in "
              "and list it under stand_in_images)" % ", ".join(binary))

    bad, touched = [], {}
    out = Path(a.out) if write else None
    if out:
        out.mkdir(parents=True, exist_ok=True)
    for name, text in sorted(texts.items()):
        touched[name] = sorted(fields_touched(text, pairs))
        new = apply_declared(substitute(text, pairs), rules)
        before, after = kept(text, rules["keep"]), kept(new, rules["keep"])
        if before != after:
            changed = sorted(k for k in set(before) | set(after)
                             if before.get(k) != after.get(k))
            bad.append("%s: redaction changed %s, which the rules say to keep. "
                       "An over-redacted capture is evidence about nothing."
                       % (name, changed))
        if write:
            (out / name).write_text(new, encoding="utf-8")
    if write:
        for name in binary:
            (out / name).write_bytes((src / name).read_bytes())

    for msg in bad:
        print("\nFAIL " + msg)
    if bad:
        return 1
    if write:
        # The rules travel with the recording. A recording whose rules live
        # somewhere else is one nobody can check, and `check` says so.
        (out / "redaction.json").write_text(
            Path(a.rules).read_text(), encoding="utf-8")
        write_manifest(out, mapping, rules, touched, binary)
        print("\nwrote %d file(s) to %s" % (len(texts) + len(binary), out))
    return 0


def write_manifest(out, mapping, rules, touched, binary):
    """The note that makes a redaction reviewable without the original.

    Not the mapping - committing that would undo the redaction - but its shape:
    what was replaced, of what kind, how many distinct values, what was derived
    from what, and, the half people forget, what was deliberately left alone
    and why. Over-redaction is the failure this note exists to prevent as much
    as under-redaction is.
    """
    path = out / "recording.json"
    doc = json.loads(path.read_text()) if path.exists() else {"recording": 1}
    # The pairing of device, address and room is not ours to invent: the
    # topology states it, and that statement is the whole of what a
    # multi-zone fixture is worth. So it is read back out of what was just
    # written rather than zipped together from three sorted lists.
    member = re.compile(r"ZoneGroupMember UUID=&quot;(RINCON_[0-9A-Fa-f]+)"
                        r"&quot; Location=&quot;http://(\d+\.\d+\.\d+\.\d+)"
                        r"[^&]*&quot; ZoneName=&quot;([^&]*)&quot;")
    found = {}
    for f in sorted(out.iterdir()):
        if not f.is_file() or f.name in META:
            continue
        try:
            text = f.read_text(encoding="utf-8")
        except (UnicodeDecodeError, ValueError):
            continue
        for m in member.finditer(text):
            found[m.group(1)] = (m.group(2), m.group(3))
    ids, n = [], 0
    for h in sorted(mapping.mac.values()):
        n += 1
        ip, room = found.get(uuid_of(h), (None, None))
        rec = {"n": n, "mac": ":".join(h[i:i + 2] for i in range(0, 12, 2)),
               "uuid": uuid_of(h), "serial": serial_of(h)}
        if ip:
            rec["ip"], rec["room"] = ip, room
        ids.append(rec)
    doc["identities"] = ids
    doc["redaction"] = {
        "tool": ".claude/skills/plugin/redact.py",
        "version": VERSION,
        "on": datetime.date.today().isoformat(),
        "rules": "redaction.json, beside these files",
        "distinct_values_replaced": mapping.counts(),
        "derived_not_replaced": [
            "<serialNum> from <MACAddress>, same six bytes with dashes and :B",
            "RINCON_<mac>01400 from <MACAddress>, separators removed",
            "the _MS and _MR service UUIDs from the device UUID",
        ],
        "fields_touched": {k: v for k, v in sorted(touched.items()) if v},
        "copied_unchanged": binary,
        "deliberately_not_redacted": sorted(rules["keep"]),
        "why_not": "model names, firmware and API versions, service types and "
                   "ids, control URLs, transport state, volume and the "
                   "structure of a fault envelope are the evidence. A scrubbed "
                   "fault proves nothing, and over-redaction is how a "
                   "recording becomes a file that agrees with everything.",
    }
    path.write_text(json.dumps(doc, indent=2, ensure_ascii=False) + "\n",
                    encoding="utf-8")
    print("  manifest: %s" % path)


# ------------------------------------------------------------------ check

def check_one(d):
    leaks, broken = {}, []

    def leak(name, msg):
        leaks[(name, msg)] = leaks.get((name, msg), 0) + 1

    files = sorted(f for f in d.iterdir() if f.is_file())
    texts = {}
    for f in files:
        try:
            texts[f.name] = f.read_bytes().decode("utf-8")
        except UnicodeDecodeError:
            pass

    rec, rules_f = d / "recording.json", d / "redaction.json"
    declared = json.loads(rec.read_text()) if rec.exists() else None
    rules = json.loads(rules_f.read_text()) if rules_f.exists() else None

    # ---- what leaked
    for name, text in texts.items():
        if name in META:
            continue
        for m in MAC_SEP.finditer(text):
            if not REDACTED_MAC_TAIL.match(norm_mac(m.group(0))):
                leak(name, "%s is a device's real MAC address" % m.group(0))
        for m in RINCON.finditer(text):
            if not REDACTED_MAC_TAIL.match(m.group(1).upper()):
                leak(name, "RINCON_%s embeds a real MAC address" % m.group(1))
        for m in IPV4.finditer(text):
            if ALLOWED_IP.match(m.group(0)):
                continue
            if VERSIONISH.search(text[max(0, m.start() - 200):m.start()]):
                continue
            leak(name, "%s is an address on somebody's own network" % m.group(0))
        for m in list(HEX32.finditer(text)) + list(HEX40.finditer(text)):
            if m.group(0).strip("0"):
                leak(name, "%s is an opaque account or content identifier"
                     % m.group(0))
        for m in SPOTIFY_TRACK.finditer(text):
            if m.group(1).strip("0"):
                leak(name, "spotify:track:%s is what somebody was listening to"
                     % m.group(1))
        for m in ROOM_ELEM.finditer(text):
            room = next(g for g in m.groups() if g is not None)
            if room.strip() and not REDACTED_ROOM.match(room):
                leak(name, "the room is named %r - which room of whose house "
                           "has a panel in it is personal data about the owner "
                           "rather than telemetry about us (BIZ-4)" % room)
        # Everything else this recording said it would remove, checked against
        # its own declaration rather than against a list in this file.
        for o in (rules or {}).get("opaque", []):
            for m in re.finditer(o["pattern"], text):
                if m.group(1).strip(o.get("fill", "0")):
                    leak(name, "%s is still there, and %s" % (m.group(1), o["why"]))
        for t in (rules or {}).get("text", []):
            for m in re.finditer(t["pattern"], text):
                if m.group(1) != t["with"]:
                    leak(name, "%r is still there, and %s" % (m.group(1), t["why"]))

    # ---- and what no longer adds up
    #
    # The half worth writing. An unredacted value is caught by looking at one
    # string; an *inconsistently* redacted set is caught only by asking whether
    # the references still resolve - PLAB-8's rule ("answer the request that was
    # made, or refuse") applied to the recordings themselves.
    synthetic = declared is not None and declared.get("recorded_from", "") is None
    if synthetic:
        print("%s: %d file(s)" % (d, len(files)))
        print("  not a recording: recording.json says nothing here was captured "
              "from anything, so there is nothing to redact and nothing to "
              "resolve")
        for (name, msg), n in sorted(leaks.items()):
            print("  LEAK       %s: %s%s"
                  % (name, msg, "" if n == 1 else "  (x%d)" % n))
        return 1 if leaks else 0

    if rules is None:
        broken.append("no redaction.json here, so what this set was supposed "
                      "to have removed is not written down, and nothing beyond "
                      "MACs, addresses, room names and opaque ids can be "
                      "checked at all.")
    if declared is None:
        broken.append("no recording.json here, so nothing states which devices "
                      "this set describes and no reference in it can be "
                      "resolved. A recording that does not say what it recorded "
                      "cannot be checked, only believed.")
    else:
        ids = declared.get("identities", [])
        by_mac = {norm_mac(i["mac"]): i for i in ids}
        ips = {i.get("ip") for i in ids}

        for i in ids:
            h = norm_mac(i["mac"])
            if i["uuid"] != uuid_of(h):
                broken.append("identity %d: %s is not derived from %s. The UUID "
                              "embeds the MAC on a real device and must here."
                              % (i["n"], i["uuid"], i["mac"]))
            if i.get("serial") and i["serial"] != serial_of(h):
                broken.append("identity %d: serial %s does not spell %s"
                              % (i["n"], i["serial"], i["mac"]))

        for name, text in texts.items():
            if name in META:
                continue
            for m in RINCON.finditer(text):
                if norm_mac(m.group(1)) not in by_mac:
                    broken.append("%s: RINCON_%s is referenced and no identity "
                                  "in recording.json defines it - a dangling "
                                  "device is a household that cannot exist"
                                  % (name, m.group(1)))
            for m in SERVED_IP.finditer(text):
                if m.group(1) not in ips:
                    broken.append("%s: %s is served to a caller and no identity "
                                  "claims that address" % (name, m.group(1)))
            for m in SERIAL.finditer(text):
                if norm_mac(m.group(1).split(":")[0]) not in by_mac:
                    broken.append("%s: serial %s belongs to no declared device"
                                  % (name, m.group(1)))

        n_seen = len({norm_mac(m.group(1))
                      for n, t in texts.items() if n not in META
                      for m in RINCON.finditer(t)})
        if n_seen and n_seen != len(ids):
            broken.append("the files describe %d distinct device(s) and "
                          "recording.json declares %d. Collapsing devices onto "
                          "one replacement hides every multi-zone bug these "
                          "captures exist to find." % (n_seen, len(ids)))

    print("%s: %d file(s)" % (d, len(files)))
    for (name, msg), n in sorted(leaks.items()):
        print("  LEAK       %s: %s%s" % (name, msg, "" if n == 1 else "  (x%d)" % n))
    for msg in sorted(set(broken)):
        print("  INCOHERENT %s" % msg)
    if not leaks and not broken:
        print("  clean: nothing identifying, every declared rule applied, and "
              "every reference resolves")
    return 1 if (leaks or broken) else 0


def cmd_check(a):
    rc = 0
    for d in a.dirs:
        rc |= check_one(Path(d))
    return rc


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    sub = ap.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("apply", help="redact a capture set into a recording")
    s.add_argument("--in", dest="inp", required=True)
    s.add_argument("--out", required=True)
    s.add_argument("--rules", required=True)
    s.add_argument("--offset", type=int, default=0,
                   help="shift every ordinal, for a second mapping")
    s.set_defaults(fn=lambda a: cmd_apply(a, write=True, offset=a.offset))

    s = sub.add_parser("show", help="what apply would change, writing nothing")
    s.add_argument("--in", dest="inp", required=True)
    s.add_argument("--rules", required=True)
    s.set_defaults(fn=lambda a: cmd_apply(a, write=False))

    s = sub.add_parser("reredact", help="map a committed recording onto a "
                                        "second, different mapping, so the "
                                        "suite can be run against it")
    s.add_argument("--in", dest="inp", required=True)
    s.add_argument("--out", required=True)
    s.add_argument("--rules", required=True)
    s.set_defaults(fn=lambda a: cmd_apply(a, write=True, offset=100))

    s = sub.add_parser("check", help="what leaked, and what no longer adds up")
    s.add_argument("dirs", nargs="+")
    s.set_defaults(fn=cmd_check)

    a = ap.parse_args()
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
