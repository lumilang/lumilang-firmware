#!/usr/bin/env python3
"""imagefacts - what a built image is: its parts and partition table, its version and plugin set read out of the
binary, its signature, and the update feed firmware.json. Moved unchanged out of mksite.py; it imports
boardsite, firstflash and ota_signature, never mksite."""
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import firstflash  # noqa: E402
from boardsite import CHIP_FAMILY  # noqa: E402


# --------------------------------------------------------- what a flash writes
# @req WEB-4
# Images are published as parts, each at its built offset: a merged image is 0xFF over nvs (0x9000..0xf000) and wipes Wi-Fi on every flash.
# `otadata` is still written every time, or a board running ota_1 keeps running it; refuse_unbootable_flash() fails a build that stops.


# (label, type, subtype, offset, size) of the table the board will have, read out of the published artefact.
partition_table = firstflash.partitions


def parts_of(part_dir):
    """The parts of one multi-part flash, at the offsets the build named.

    `flasher_args.json` is written by every ESP-IDF build and is the file
    `idf.py flash` itself reads. It is copied beside the artefacts it names and
    read here, so this file never holds a second opinion about where a
    bootloader goes: if the partition table moves, the manifest moves with it.
    """
    spec = json.loads((part_dir / "flasher_args.json").read_text())
    parts = []
    for off, rel in sorted(spec["flash_files"].items(),
                           key=lambda kv: int(kv[0], 16)):
        f = part_dir / rel
        if not f.is_file():
            raise SystemExit(
                f"refused: {part_dir.name}/flasher_args.json names {rel} at "
                f"{off}, which is not published, so a flashed board would not "
                f"boot. Publish {rel} beside it.")
        parts.append(part_entry(f"firmware/{part_dir.name}/{rel}", int(off, 16), f.read_bytes()))
    if not parts:
        raise SystemExit(f"refused: {part_dir.name}/flasher_args.json names "
                         f"no files to flash.")
    return parts


def part_entry(path, offset, data):
    """One part a manifest names: where it goes, its size and its sha256, which the page checks before it writes. @req WEB-39"""
    return {"path": path, "offset": offset, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}


def table_of(parts_folder):
    """(label, type, subtype, offset, size) of the partition table published with the parts, [] when there is none."""
    table_file = parts_folder / "partition_table" / "partition-table.bin"
    return partition_table(table_file.read_bytes()) if table_file.is_file() else []


def table_dicts(rows):
    """A partition table as the manifest carries it: what the page compares a board's own table with (WEB-4, WEB-79)."""
    return [dict(zip(("label", "type", "subtype", "offset", "size"), row)) for row in rows]


def nvs_slot(part_dir):
    """Where a new install writes the NVS image the page builds (WEB-24): the
    `nvs` partition of the table published with the parts, or why not. A build
    that encrypts flash or NVS would read a plaintext image as garbage."""
    spec = json.loads((part_dir / "flasher_args.json").read_text())
    if any(isinstance(v, dict) and str(v.get("encrypted")).lower() == "true" for v in spec.values()):
        return {"refused": "This build encrypts its flash, so a plaintext NVS image would be wrong."}
    table = table_of(part_dir)
    if any(t == 0x01 and s == 0x04 for _, t, s, _, _ in table):     # nvs_keys
        return {"refused": "This build encrypts NVS, so a plaintext NVS image would be wrong."}
    return next(({"offset": off, "size": size} for label, t, s, off, size in table
                 if (label, t, s) == ("nvs", 0x01, 0x02)),
                {"refused": "This build publishes no partition table with an nvs partition."})


def refuse_unbootable_flash(name, parts, part_dir):
    """Does this flash sequence write what it must, and spare what it must?

    Both halves of WEB-4, as a check on the produced manifest rather than as a
    comment about the intention behind it. The partition table is the one
    published here, so this compares an artefact against an artefact.

    It prints what is written and what is skipped either way, because the
    interesting line in a job log is the one that says 0x9000..0xf000 was not
    touched by anything.
    """
    table = table_of(part_dir)
    spans = [(p["offset"], p["offset"] + p["bytes"], p["path"]) for p in parts]
    print(f"{name}: {len(spans)} part(s)")
    for a, z, path in spans:
        print(f"  {a:#010x}..{z:#010x}  {z - a:>9}  {path}")

    def covered(a, z):
        return [s for s in spans if s[0] < z and a < s[1]]

    # Preserved: a data partition holding device state must not be in the way
    # of any part. `nvs` is the one the defect was about; `storage` is here for
    # the same reason and would be a worse loss.
    for label, ptype, subtype, off, size in table:
        if ptype == 0x01 and subtype in (0x02, 0x82):   # nvs, spiffs
            hit = covered(off, off + size)
            if hit:
                raise SystemExit(
                    f"refused: the {name} flash would write over `{label}` at "
                    f"{off:#x}..{off + size:#x} — "
                    + ", ".join(f"{p} covers {a:#x}..{z:#x}" for a, z, p in hit)
                    + ".\n  That is the whole of WEB-4: what a person stored on "
                      "the board (Wi-Fi credentials, the probe's handoff) is in "
                      "that partition, and a flash that spans it erases them. "
                      "Publish the parts at their own offsets, not one merged "
                      "blob from 0.")
            print(f"  keeps  {off:#010x}..{off + size:#010x}  `{label}` — "
                  f"not written by any part")

    # Written: otadata is the trap in the other direction. It is 0xFF in a
    # fresh ota_data_initial.bin, which is "no valid slot" and sends the
    # bootloader to ota_0. A board running ota_1 that is flashed without it
    # keeps running ota_1, so the new image is on the board and invisible —
    # which looks exactly like a broken build and is not one.
    for label, ptype, subtype, off, size in table:
        if ptype == 0x01 and subtype == 0x00:           # otadata
            if not covered(off, off + size):
                raise SystemExit(
                    f"refused: the {name} flash writes nothing to `{label}` at "
                    f"{off:#x}, so a board keeps booting its old slot and the "
                    f"new image never runs. Publish ota_data_initial.bin.")
            print(f"  writes {off:#010x}..{off + size:#010x}  `{label}` — "
                  f"so the board boots the slot this flash wrote")
    return parts


def class_targets():
    """{target name: targets.json spec} for the memory classes: one image per silicon family and flash
    size, published as `panel-<target>/` and offered to every board file of that chip and flash. @req HW-54"""
    spec = json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"]
    return {name: t for name, t in spec.items() if t.get("publish") == "class"}


def missing_first_flashes(firmware):
    """The published targets (targets.json `publish`: chip or class) the firmware folder has no first flash for: a panel image
    without its chip's probe, or no image at all. `--every-image` refuses a site that leaves one out. @req WEB-39"""
    spec = json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"]
    return sorted(name for name, target in spec.items() if target.get("publish") in ("chip", "class") and not (firmware / f"first-{name}").is_dir())


def chip_builds(builds):
    """The all-boards manifest: a chip's own image; a chip with only class images offers its first; never an experimental one. @req HW-54"""
    builds = [x for x in builds if not x.get("experimental")]
    out = [x for x in builds if not x.get("class")]
    seen = {x["chipFamily"] for x in out}
    for x in builds:
        if x.get("class") and x["chipFamily"] not in seen:
            out.append(x)
            seen.add(x["chipFamily"])
    return out


EXPERIMENTAL_SUFFIX = "-exp"   # plugc PLUG_EXPERIMENTAL: a class built again with panel/sdkconfig.experimental (HW-274)


def family_of(target):
    """(chip family, class name or None) for a published name's target part; an experimental image's is its base's."""
    target = target and target.removesuffix(EXPERIMENTAL_SUFFIX)
    if target in CHIP_FAMILY:
        return CHIP_FAMILY[target], None
    t = class_targets().get(target)
    return (CHIP_FAMILY.get(t["chip"]), target) if t else (None, None)


def image_fields(target):
    """What a build is for, for a page choosing by measured flash, PSRAM and silicon revision: its flash header, the
    PSRAM modes it is the image for (targets.json `psram_modes`) and the revisions it boots (`chip_revisions`). @req HW-94 @req HW-208"""
    record = json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"].get(target)
    return {"flashMb": record["flash_bytes"] >> 20, "psram": record.get("psram_modes", []),
            **({"revisions": record["chip_revisions"]} if record.get("chip_revisions") else {})} if record else {}


def revisions_of(target):
    """{"revisions": [lowest, highest]} for a target whose images boot only those silicon revisions, else {}. @req HW-208"""
    return {key: value for key, value in image_fields(target).items() if key == "revisions"}


def builds_for(fw_dir, prefix, skip_prefixes=(), suffix=""):
    """One build entry per silicon family, from what was published for it.

    Two shapes, and the name is still the contract.

    `<prefix>-<target>/` is a directory copied verbatim out of an ESP-IDF build
    — its `flasher_args.json` and the artefacts that file names. It is flashed
    as parts at their own offsets and it is preferred wherever it exists, for
    the reason argued above: the gaps between the parts are then never written,
    so a re-flash keeps what the device stored.

    `<prefix>-<target>.bin` is the older shape, one merged image written from
    offset 0 with its flash settings in its own header. The probe is still
    published this way on purpose: it is the first thing on a board, a clean
    start is what bring-up wants, and there is nothing on the chip yet to keep.

    Anything that is neither is not offered — `panel-ota-esp32s3.bin` is the
    bare app for the OTA path and writing it over USB would put an app where a
    bootloader goes.
    """
    builds, seen = [], set()
    # `suffix` picks one channel's builds (WEB-16): `-dev` for dev, "" for release.
    def target_of(name):
        rest = name[len(prefix) + 1:]
        return rest[:-len(suffix)] if suffix and rest.endswith(suffix) else (None if suffix else rest)
    for d in sorted(fw_dir.glob(f"{prefix}-*")):
        if not (d.is_dir() and (d / "flasher_args.json").is_file()):
            continue
        target = target_of(d.name)
        family, cls = family_of(target)
        if not family:
            continue
        parts = refuse_unbootable_flash(d.name, parts_of(d), d)
        seen.add(target)
        builds.append({"chipFamily": family,
                       "parts": parts,   # path, offset and bytes: the page checks each download's size (WEB-39)
                       "nvs": nvs_slot(d),   # the update writes only what the table says it may (WEB-4)
                       "table": table_dicts(table_of(d)),
                       **({"class": cls} if cls else {}), **image_fields(target.removesuffix(EXPERIMENTAL_SUFFIX)),
                       **({"experimental": True} if target.endswith(EXPERIMENTAL_SUFFIX) else {})})
    for f in sorted(fw_dir.glob(f"{prefix}-*.bin")):
        if any(f.name.startswith(p) for p in skip_prefixes):
            continue
        target = target_of(f.stem)
        # a class's merged image is a probe's alone (probe-esp32p4-rev3.bin, HW-208); a panel class publishes parts
        family, cls = family_of(target) if target in CHIP_FAMILY or prefix == "probe" else (None, None)
        if not family or target in seen:
            # A merged image beside a parts directory for the same target is not what
            # the browser is handed, and two builds naming one chip family would be
            # resolved by whichever came first (drop_unused_merged publishes only
            # those a board file names).
            continue
        print(f"{f.name}: 1 part, merged, written from 0x0 "
              f"({f.stat().st_size} bytes)")
        builds.append({"chipFamily": family,
                       "parts": [part_entry(f"firmware/{f.name}", 0, f.read_bytes())],
                       "table": table_dicts(partition_table(f.read_bytes()[0x8000:0x8C00])),   # a merged image carries its table at 0x8000
                       **({"class": cls} if cls else {}), **revisions_of(target)})
    return builds


def chip_of(target):
    """The silicon a published target is built for: the target itself, or a class's chip."""
    target = target.removesuffix(EXPERIMENTAL_SUFFIX)
    return target if target in CHIP_FAMILY else class_targets()[target]["chip"]


def chip_families(builds):
    return sorted({build["chipFamily"] for build in builds})


# ----------------------------------------------------------- what an image is
# @req OTA-3
# @req PLG-5
#
# Two facts about a firmware image, read out of the image itself rather than
# assembled beside it from the same variables the build was given.
#
# The version is the load-bearing one. panel/main/panel_ota.c fetches
# firmware.json once a minute and compares its `version` against
# esp_app_get_description()->version with strcmp, so a manifest that names
# anything other than the exact string inside the binary it points at is a
# fleet re-downloading the image it is already running, forever. That is easy
# to write down twice and get wrong once, so it is written down once: the
# manifest is generated from the binary.
#
# The plugin set is the fact #51 was about. `plugc` stamps the set identifier
# into the version ("0.1.1+6ba3d071.4dfa0c7" - base, set, and since OTA-5 the
# build: the commit CI composed it from, or `dev` for a hand build) and emits
# g_plug_set_id and g_plug_count into the generated component; a plain
# `idf.py build` links plug_empty.c and gets "uncomposed", 0 plugins, and a
# panel with nothing on it. Reading those two symbols back out of the linked
# image is how CI knows which of the two it is about to publish. The set is
# the part before the dot: the store keys on it, and the build is what tells
# two publishes of the same set apart. @req OTA-5

APP_DESC_OFFSET = 0x20     # esp_image_header_t (24) + first segment header (8)
APP_DESC_MAGIC = 0xABCD5432
IMAGE_MAGIC = 0xE9


def image_segments(blob):
    """(load address, length, file offset) for each segment of an app image.

    An app binary is a 24-byte header, then `segment_count` segments each
    introduced by (load address, length). That is the whole mapping from the
    addresses a linker map talks about to offsets in the file, and it is
    twenty lines rather than a dependency on esptool.
    """
    if not blob or blob[0] != IMAGE_MAGIC:
        raise ValueError("not an ESP-IDF application image (no 0xE9 magic)")
    off, out = 24, []
    for _ in range(blob[1]):
        load, length = struct.unpack_from("<II", blob, off)
        out.append((load, length, off + 8))
        off += 8 + length
        if off > len(blob):
            raise ValueError("truncated image: a segment runs past the end")
    return out


def image_read(blob, segments, addr, size):
    """`size` bytes at link address `addr`, or None if no segment holds them."""
    for load, length, off in segments:
        if load <= addr < load + length:
            start = off + (addr - load)
            if addr - load + size > length:
                return None
            return blob[start:start + size]
    return None


def app_descriptor(blob):
    """The version and project name the image reports about itself."""
    magic, = struct.unpack_from("<I", blob, APP_DESC_OFFSET)
    if magic != APP_DESC_MAGIC:
        raise ValueError("no esp_app_desc_t where one should be "
                         f"(magic {magic:#x} at {APP_DESC_OFFSET:#x})")
    field = lambda o, n: blob[o:o + n].split(b"\0")[0].decode("utf-8", "replace")
    return {"version": field(APP_DESC_OFFSET + 16, 32),
            "project": field(APP_DESC_OFFSET + 48, 32),
            "number": struct.unpack_from("<I", blob, APP_DESC_OFFSET + 4)[0]}


def map_symbols(map_path, names):
    """Link addresses for `names`, from the linker map.

    The map is the only place the address of a plain C symbol is written down;
    the values still come out of the binary. A wrong address cannot pass
    quietly, because the set identifier read at it is checked against the one
    in the image's own version string.
    """
    want = dict.fromkeys(names)
    line = re.compile(r"^\s+0x([0-9a-f]+)\s+(\S+)\s*$")
    with open(map_path, errors="replace") as fh:
        for raw in fh:
            m = line.match(raw)
            if m and m.group(2) in want and want[m.group(2)] is None:
                want[m.group(2)] = int(m.group(1), 16)
    return want


def image_facts(bin_path, map_path=None):
    """What this image is: version, project, and — with a map — its set."""
    blob = Path(bin_path).read_bytes()
    facts = app_descriptor(blob)
    facts["image"] = str(bin_path)
    facts["bytes"] = len(blob)
    tail = facts["version"].partition("+")[2]
    facts["set_id"] = tail.partition(".")[0] or None
    facts["build"] = tail.partition(".")[2] or None
    facts["plugins"] = None
    if not map_path:
        return facts
    segments = image_segments(blob)
    syms = map_symbols(map_path, ["g_plug_set_id", "g_plug_count"])
    missing = [n for n, v in syms.items() if v is None]
    if missing:
        raise ValueError(f"{', '.join(missing)} not in {map_path} — that is "
                         "not a panel image, or the map is from another link")
    sid = image_read(blob, segments, syms["g_plug_set_id"], 64)
    cnt = image_read(blob, segments, syms["g_plug_count"], 4)
    if sid is None or cnt is None:
        raise ValueError("the map's addresses are not in this image's "
                         "segments — the map and the binary disagree")
    facts["g_plug_set_id"] = sid.split(b"\0")[0].decode("utf-8", "replace")
    facts["plugins"] = struct.unpack("<I", cnt)[0]
    if facts["set_id"] and facts["g_plug_set_id"] != facts["set_id"]:
        raise ValueError(f"the image calls itself {facts['version']} but the "
                         f"set linked into it is {facts['g_plug_set_id']}")
    return facts


def refuse_uncomposed(facts):
    """The check #51 exists for, stated once and called from both ends."""
    count = facts.get("plugins")
    if facts["set_id"] == "uncomposed" or count == 0:
        linked = (f"{count} plugin(s) linked" if count is not None
                  else "no map given, so no plugin count")
        raise SystemExit(
            f"refused: {facts['image']} contains no plugins "
            f"(version {facts['version']}, {linked}).\n"
            "  That is a plain `idf.py build` of panel/, which links\n"
            "  panel/components/plug/plug_empty.c: no launcher, no plugin\n"
            "  manager, no home screen. Compose a set with\n"
            "  `plugc build --target esp32s3 <ids>` and publish that image.")


def refuse_unnumbered(facts):
    """A panel refuses an update numbered below the image it ran (OTA-2), so an unnumbered one would reach none."""
    if not facts.get("number"):
        raise SystemExit(f"refused: {facts['image']} has no build number, so every panel that ran a numbered update "
                         "refuses it. Publish an image CI built, which numbers every run.")


from ota_signature import KEY_AT, KEY_LEN, SIG_SECTOR, SIGNATURE_LINE, block_key  # noqa: E402,F401  - the layout lives there


def image_key(blob):
    """The digest (16 hex) of the key in an image's first signature block, which
    is the one IDF checks against the running image's; None when unsigned. @req OTA-2"""
    if len(blob) <= SIG_SECTOR or len(blob) % SIG_SECTOR or blob[-SIG_SECTOR] != 0xE7:
        return None
    return block_key(blob[-SIG_SECTOR:])


MANIFEST_READ_BYTES = 1024   # a panel built before the signature line reads this much: the JSON must fit it
MANIFEST_SIGNED_BYTES = 2048  # panel_ota.c MANIFEST_MAX: the JSON and its signature line
SIGNING_KEY_VARIABLE = "PANEL_OTA_KEY"    # plugc.SIGNING_KEY_VARIABLE: the key the images are signed with and whose public half they embed


def signing_key():
    """The OTA signing key (PEM) from the environment, or None: the local path signs nothing and the repository holds no key."""
    return (os.environ.get(SIGNING_KEY_VARIABLE) or "").strip() or None


def openssl_with_key(arguments, pem, data):
    """`openssl <arguments>` with the key in a private temporary file named where '{key}' stands, and `data` on stdin."""
    handle, key_path = tempfile.mkstemp(suffix=".pem")
    try:
        os.write(handle, (pem + "\n").encode())
        os.close(handle)
        return subprocess.run(["openssl", *[argument.replace("{key}", key_path) for argument in arguments]], input=data, capture_output=True)
    finally:
        os.unlink(key_path)


def sign_bytes(data, pem):
    """Hex RSA PKCS#1 v1.5 / SHA-256 signature of `data` with the OTA key. @req OTA-2 @req PLG-108"""
    made = openssl_with_key(["dgst", "-sha256", "-sign", "{key}"], pem, data)
    if made.returncode:
        raise SystemExit(f"refused: could not sign with the update key (openssl exit {made.returncode}).")
    return made.stdout.hex()


def manifest_json(text):
    """The manifest a panel parses: the JSON before its signature line."""
    return json.loads(text.partition("\n" + SIGNATURE_LINE)[0])


def write_manifest(path, manifest, signed_images):
    """`manifest` as one JSON line, then with the key its signature line; refused when a panel could not take it.
    @req OTA-2 @req OTA-7"""
    body = json.dumps(manifest, separators=(",", ":")) + "\n"
    if len(body) >= MANIFEST_READ_BYTES:
        raise SystemExit(f"refused: {path.name} is {len(body)} bytes and an older panel reads {MANIFEST_READ_BYTES - 1}.")
    key = signing_key()
    if signed_images and not key:
        raise SystemExit(f"refused: {path.name} names signed images and has no key to sign it, so every signed panel "
                         "refuses it. Publish with the update key set.")
    if key:
        body += f"{SIGNATURE_LINE}{sign_bytes(body.encode(), key)}\n"
    if len(body) >= MANIFEST_SIGNED_BYTES:
        raise SystemExit(f"refused: {path.name} is {len(body)} bytes and a panel reads {MANIFEST_SIGNED_BYTES - 1}.")
    path.write_text(body)


def key_images(named):
    """The manifest's `images`: one entry per key, for {"release"|"dev": (url, blob)}. @req OTA-2"""
    out = []
    for key, (url, blob) in named.items():
        digest = image_key(blob)
        if digest:
            out.append({"key": key, "digest": digest, "url": url})
    return out


def table_name(target):
    """The partition table a target's images need beyond partitions.csv, as a manifest names it (targets.json `table`);
    None when they need none. A board on another table refuses the manifest before any download. @req OTA-11"""
    return json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"].get(target.removesuffix(EXPERIMENTAL_SUFFIX), {}).get("table")


def ota_manifest(fw_dir, notes=None):
    """firmware.json, generated from the images it points at.

    Written here rather than by the workflow so that the version in the
    manifest is the version in the binary by construction and not by
    agreement. `url` stays relative: panel_ota.c resolves it against the
    manifest's own location, so the site can move without an edit.
    The top level is one chip's entry, the S3's when published, because every panel already
    flashed reads only that; every other chip is `chips.<chip>`. @req OTA-17
    """
    images = sorted((file for file in fw_dir.glob("panel-ota-*.bin") if not file.stem.endswith("-dev")),
                    key=lambda file: (file.stem != "panel-ota-esp32s3", file.name))
    if not images:
        print("mksite: no panel OTA image, so no firmware.json — "
              "the page will offer nothing to update to", file=sys.stderr)
        return None
    entries, facts_of, signed_images = {}, {}, False
    for image in images:
        chip = image.stem.removeprefix("panel-ota-")
        facts_of[chip] = facts = image_facts(image)
        refuse_uncomposed(facts)
        refuse_unnumbered(facts)
        dev = image.with_name(image.stem + "-dev.bin")
        keyed = key_images({"release": (image.name, image.read_bytes()),
                            **({"dev": (dev.name, dev.read_bytes())} if dev.exists() else {})})
        table = table_name(chip)
        entries[chip] = {"version": facts["version"], "url": image.name, **({"images": keyed} if keyed else {}),
                         **({"table": table} if table else {})}
        signed_images = signed_images or bool(keyed)
    first = next(iter(entries))
    top = entries.pop(first)
    # `target`: a board of another chip declines the manifest instead of downloading this chip's image. @req OTA-4
    manifest = {"version": top["version"], "url": top["url"], "target": first,
                "notes": notes or "built from main", **({"images": top["images"]} if "images" in top else {}),
                **({"table": top["table"]} if "table" in top else {}),
                **({"chips": entries} if entries else {})}
    write_manifest(fw_dir / "firmware.json", manifest, signed_images)
    for chip, facts in facts_of.items():
        print(f"mksite: firmware.json {chip} {facts['version']} -> panel-ota-{chip}.bin "
              f"({facts['bytes']} bytes), read out of the image")
    return facts_of[first]


def refuse_over_budget(facts, target):
    """Does this image fit the board it was composed for?

    plugin/targets.json is the one place partition geometry is written down and
    `plugc build` already holds the linked image against it. This is the same
    arithmetic on the published file, which is a different file from the one
    the composer measured — it has been copied twice and through an artifact
    since then — and it is what puts the figure in the job log either way.
    """
    spec = json.loads((ROOT / "plugin" / "targets.json").read_text())
    spec = spec["targets"][target]
    slot, n = spec["app_slot_bytes"], facts["bytes"]
    room = (f"{slot - n} spare" if n <= slot else f"OVER BY {n - slot}")
    print(f"{'app slot':<14} {slot} on {target}, {spec['slots']} slot(s) — "
          f"{room}, {100.0 * n / slot:.1f}% used")
    if n > slot:
        raise SystemExit(
            f"refused: this image is {n - slot} bytes over the {target} app "
            f"slot. A set is one image: drop a plugin, or build it for a "
            f"bigger board.")


def cmd_inspect(argv):
    """`imagefacts.py --inspect <app.bin> [map] [--target esp32s3]`

    What is in this image, and does it fit? The same code the page assembly
    runs, aimed at one file, so a build job can refuse an empty or oversized
    set at the point it is built rather than after it is published.
    """
    target = None
    if "--target" in argv:
        i = argv.index("--target")
        target = argv[i + 1]
        argv = argv[:i] + argv[i + 2:]
    if not argv:
        raise SystemExit("usage: imagefacts.py --inspect <app.bin> [panel.map] "
                         "[--target <board>]")
    facts = image_facts(argv[0], argv[1] if len(argv) > 1 else None)
    for field_name in ("image", "project", "version", "number", "set_id", "build",
                       "g_plug_set_id", "plugins", "bytes"):
        if facts.get(field_name) is not None:
            print(f"{field_name:<14} {facts[field_name]}")
    print(f"{'signed by':<14} {image_key(Path(argv[0]).read_bytes()) or 'nobody (unsigned)'}")
    if target:
        refuse_over_budget(facts, target)
    refuse_uncomposed(facts)
    return 0


PARTITION_TABLE_OFFSET = 0x8000
APP_ELF_SHA_OFFSET = 144   # esp_app_desc_t.app_elf_sha256


def image_build(path):
    """What the image's `hello` names as its build: an app image's, or a merged image's first app partition's; None for anything else."""
    blob = Path(path).read_bytes()
    starts = [0]
    for entry in range(PARTITION_TABLE_OFFSET, min(len(blob), PARTITION_TABLE_OFFSET + 0xC00), 32):
        if blob[entry:entry + 2] == b"\xaa\x50" and blob[entry + 2] == 0:   # an app partition
            starts.append(struct.unpack_from("<I", blob, entry + 4)[0])
    for start in starts:
        desc = start + APP_DESC_OFFSET
        if len(blob) >= desc + APP_ELF_SHA_OFFSET + 8 and blob[start] == IMAGE_MAGIC and struct.unpack_from("<I", blob, desc)[0] == APP_DESC_MAGIC:
            return blob[desc + APP_ELF_SHA_OFFSET:desc + APP_ELF_SHA_OFFSET + 8].hex()
    return None


if __name__ == "__main__":   # imagefacts.py --inspect APP.BIN [MAP] [--target T]: what a built image carries, and whether it fits
    if sys.argv[1:2] != ["--inspect"]:
        sys.exit(__doc__ or "imagefacts.py --inspect APP.BIN [MAP] [--target T]")
    sys.exit(cmd_inspect(sys.argv[2:]))
