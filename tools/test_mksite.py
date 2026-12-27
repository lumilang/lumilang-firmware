#!/usr/bin/env python3
"""What a flash actually writes, asserted on the files mksite.py produces.

@req WEB-4
@req PROV-1
@req WEB-16

The defect: flashing a panel over USB erased its Wi-Fi credentials. The storage
was never at fault - panel_wifi.c puts `ssid` and `pass` in NVS and they
survive a reboot and an OTA update. The merged image the flashing page served
was written from offset 0 with every gap between its parts filled 0xFF, `nvs`
sits at 0x9000 in one of those gaps, and 0xFF is erased flash.

So this suite does not check that a manifest looks multi-part. It runs both
flash sequences into a flash image that has real credentials in it and asserts
what is left afterwards, because that is the only form of this claim that can
fail honestly. The old sequence is kept and asserted to destroy exactly what
the new one keeps: a harness in which both arms pass is a harness that has
stopped measuring anything.

What is faked, and what is not:

  * The write is modelled as "bytes appear at their offset". That is what
    esptool-js does for each entry of writeFlash's fileArray, and esp-web-tools
    10.4.0 passes eraseAll: false, so no sector outside a part is touched.
  * The partition table is the real one for panel/partitions.csv, built by
    ESP-IDF, and test_partition_table_matches_the_layout checks it still says
    what that file says rather than letting a checked-in binary drift.
  * testdata/nvs-fixture.bin is a real NVS partition made by ESP-IDF's
    nvs_partition_gen.py from testdata/nvs-fixture.csv. Its `pass` value is the
    string "flash-must-not-erase-me", which is the assertion rather than a
    credential.
  * The bootloader and app stand-ins are the smallest thing that carries an
    esp_image_header_t and (for the app) the esp_app_desc_t mksite.py reads.
    Nothing here needs them to be real code; the offsets and the header bytes
    that carry flash mode, size and frequency are what is under test.

The whole thing was first run against the artefacts of a real esp32s3 panel
build, with the merged image produced by `esptool merge_bin @flash_args` and
the NVS read back by ESP-IDF's nvs_tool.py. It agreed with this, which is why
this is allowed to be the fast version that runs on every push.
"""
import base64
import html.parser
import hashlib
import io
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import urllib.parse
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DATA = ROOT / "tools" / "testdata"
MKSITE = ROOT / "tools" / "mksite.py"
sys.path.insert(0, str(ROOT / "tools"))
import experimental_boards  # noqa: E402
import fetchdep  # noqa: E402
import mksite  # noqa: E402 - the reader under test, imported for image_facts
import sitecheck  # noqa: E402 - its reading of a page's scripts
import pages_manifest  # noqa: E402

FLASH_BYTES = 0x800000
NVS_OFF, NVS_LEN = 0x9000, 0x6000
OTA_OFF, OTA_LEN = 0xf000, 0x2000
SSID = b"THIS-IS-A-TEST-FIXTURE"
PASS = b"flash-must-not-erase-me"
HANDOFF = b"dlc35010r"

# esp_image_header_t byte 2 is the SPI flash mode and byte 3 packs size and
# frequency. dio / 16 MB / 80 MHz is what panel/sdkconfig produces and what
# `esptool merge_bin` was baking into the merged image's own header.
FLASH_MODE, FLASH_SIZE_FREQ = 0x02, 0x4F

failures = []


def check(name, ok, detail=""):
    print(f"  {'ok  ' if ok else 'FAIL'}  {name}" + (f"  — {detail}" if detail else ""))
    if not ok:
        failures.append(name)


def same_fields(line, want):
    """The composer fixes the order of a line's fields; a fixture is held to the same fields and values."""
    return sorted(line.split()) == sorted(want.split())


# --------------------------------------------------------------- stand-in bits

def app_image(version="0.1.0+testpage", project="panel", pad=0x400, number=6611):
    """The smallest thing mksite.py accepts as an application image; `number` is its build number (OTA-2)."""
    b = bytearray(b"\0" * pad)
    b[0] = 0xE9
    b[1] = 1
    b[2] = FLASH_MODE
    b[3] = FLASH_SIZE_FREQ
    struct.pack_into("<II", b, 0x20, 0xABCD5432, number)
    b[0x20 + 16:0x20 + 16 + len(version)] = version.encode()
    b[0x20 + 48:0x20 + 48 + len(project)] = project.encode()
    return bytes(b)


def bootloader_image(pad=0x4000):
    b = bytearray(b"\0" * pad)
    b[0] = 0xE9
    b[1] = 1
    b[2] = FLASH_MODE
    b[3] = FLASH_SIZE_FREQ
    return bytes(b)


def flasher_args(files):
    return json.dumps({
        "write_flash_args": ["--flash_mode", "dio", "--flash_size", "16MB",
                             "--flash_freq", "80m"],
        "flash_settings": {"flash_mode": "dio", "flash_size": "16MB",
                           "flash_freq": "80m"},
        "flash_files": files,
    }, indent=2)


def parts_dir(root, name="panel-esp32s3", files=None, drop=()):
    """A published multi-part flash, in the layout ESP-IDF names it in."""
    files = files or {
        "0x0": "bootloader/bootloader.bin",
        "0x8000": "partition_table/partition-table.bin",
        "0xf000": "ota_data_initial.bin",
        "0x20000": "panel.bin",
    }
    d = root / "firmware" / name
    (d / "bootloader").mkdir(parents=True, exist_ok=True)
    (d / "partition_table").mkdir(parents=True, exist_ok=True)
    (d / "flasher_args.json").write_text(flasher_args(files))
    content = {
        "bootloader/bootloader.bin": bootloader_image(),
        "partition_table/partition-table.bin":
            (DATA / "panel-partition-table.bin").read_bytes(),
        "ota_data_initial.bin": b"\xff" * OTA_LEN,
        "panel.bin": app_image(),
    }
    for rel in set(files.values()):
        if rel in drop:
            continue
        (d / rel).write_bytes(content[rel])
    return d


def site(root, with_parts=True, version="0.1.0+testpage", **kw):
    """The firmware directory CI assembles, in the shape the pages job leaves it.

    The merged `panel-esp32s3.bin` is built beside the parts, as CI does, so this fixture
    carries both shapes for one chip family, which is the case the page has to resolve
    the right way round (mksite then publishes only the parts).
    """
    fw = root / "firmware"
    fw.mkdir(parents=True, exist_ok=True)
    (fw / "panel-ota-esp32s3.bin").write_bytes(app_image(version))
    (fw / "probe-esp32.bin").write_bytes(app_image(project="probe"))
    (fw / "probe-esp32c3.bin").write_bytes(app_image(project="probe"))   # @req HW-71
    if with_parts:
        d = parts_dir(root, **kw)
        (fw / "panel-esp32s3.bin").write_bytes(
            merged_from([{"path": rel, "offset": int(off, 16)}
                         for off, rel in json.loads(
                             (d / "flasher_args.json").read_text())
                         ["flash_files"].items()], d))
    return root


def run_mksite(root):
    return subprocess.run([sys.executable, str(MKSITE), str(root)],
                          capture_output=True, text=True)


def published(root, **kw):
    """The slug directory mksite.py writes for site(root), or None when it refused."""
    r = run_mksite(site(root, **kw))
    check("mksite.py ran", r.returncode == 0, r.stderr.strip()[-200:])
    return root / "cvsfl" if r.returncode == 0 else None


# ------------------------------------------------------------- the flash model

def ota_data_entry(slot):
    """One ota_data sector selecting `slot`, as esp_ota_set_boot_partition writes it."""
    seq = (slot + 1).to_bytes(4, "little")
    crc = (zlib.crc32(seq, 0xFFFFFFFF) & 0xFFFFFFFF).to_bytes(4, "little")
    return seq + b"\xff" * 20 + (0xFFFFFFFF).to_bytes(4, "little") + crc


def booted_slot(flash):
    """Which app slot this ota_data sends the bootloader to."""
    best = None
    for base in (OTA_OFF, OTA_OFF + 0x1000):
        e = bytes(flash[base:base + 32])
        seq = int.from_bytes(e[0:4], "little")
        if seq == 0xFFFFFFFF:
            continue
        if int.from_bytes(e[28:32], "little") != \
                (zlib.crc32(e[0:4], 0xFFFFFFFF) & 0xFFFFFFFF):
            continue
        best = seq if best is None else max(best, seq)
    return 0 if best is None else (best - 1) % 2


def board_in_the_field():
    """Erased flash, credentials in NVS, and running out of ota_1."""
    f = bytearray(b"\xff" * FLASH_BYTES)
    f[NVS_OFF:NVS_OFF + NVS_LEN] = (DATA / "nvs-fixture.bin").read_bytes()
    f[OTA_OFF:OTA_OFF + 32] = ota_data_entry(1)
    return f


def apply_parts(flash, manifest_dir, build):
    """Write a manifest's parts the way esptool-js writes writeFlash's fileArray."""
    for p in build["parts"]:
        blob = (manifest_dir / p["path"]).read_bytes()
        flash[p["offset"]:p["offset"] + len(blob)] = blob
    return flash


def merged_from(parts, manifest_dir):
    """What `esptool merge_bin` produces: one blob, gaps filled 0xFF."""
    end = max(p["offset"] + (manifest_dir / p["path"]).stat().st_size
              for p in parts)
    blob = bytearray(b"\xff" * end)
    for p in parts:
        b = (manifest_dir / p["path"]).read_bytes()
        blob[p["offset"]:p["offset"] + len(b)] = b
    return bytes(blob)


def nvs_of(flash):
    return bytes(flash[NVS_OFF:NVS_OFF + NVS_LEN])


# -------------------------------------------------------------------- the tests

def test_partition_table_matches_the_layout():
    """The checked-in table still says what panel/partitions.csv says.

    A binary fixture that has drifted from the file it was built from would let
    every offset assertion below pass while testing the wrong board.
    """
    sys.path.insert(0, str(ROOT / "tools"))
    import mksite
    table = {label: (off, size) for label, _t, _s, off, size
             in mksite.partition_table(
                 (DATA / "panel-partition-table.bin").read_bytes())}
    csv = {row[0]: (row[3], row[4]) for row in csv_rows("partitions.csv")}
    check("the fixture partition table is panel/partitions.csv",
          table == csv, f"{len(table)} entries")
    check("nvs is where the defect said it was",
          table.get("nvs") == (0x9000, 0x6000), str(table.get("nvs")))


def test_panel_is_published_as_parts():
    with tempfile.TemporaryDirectory() as t:
        root = site(Path(t))
        r = run_mksite(root)
        check("mksite.py accepts a parts directory", r.returncode == 0,
              r.stderr.strip()[-200:])
        if r.returncode != 0:
            return
        hidden = root / "cvsfl"
        m = json.loads((hidden / "panel-manifest.json").read_text())
        if not m["builds"]:
            check("the panel is offered at all", False, "no builds in the manifest")
            return
        build = m["builds"][0]
        offs = [p["offset"] for p in build["parts"]]
        check("the panel manifest is multi-part", len(build["parts"]) == 4,
              f"{len(build['parts'])} part(s)")
        check("the parts are at the offsets flasher_args.json named",
              offs == [0x0, 0x8000, 0xf000, 0x20000],
              ", ".join(hex(o) for o in offs))
        check("no part starts at 0 and runs past the partition table",
              build["parts"][0]["offset"] + (hidden / build["parts"][0]["path"])
              .stat().st_size <= 0x8000)
        check("every part it names was published beside it",
              all((hidden / p["path"]).is_file() for p in build["parts"]))
        check("the deliberate wipe is still on offer",
              m["new_install_prompt_erase"] is True)
        # The merged image is published beside the parts. Only one of them may
        # be offered for a chip family, and it has to be the parts: esp-web-
        # tools takes the first build matching the chip and would otherwise
        # flash the blob that started all this.
        check("one build per chip family, even with both shapes published",
              len(m["builds"]) == 1, f"{len(m['builds'])} build(s)")
        check("the parts win over the merged image published beside them",
              all(p["path"].startswith("firmware/panel-esp32s3/")
                  for p in build["parts"]))
        # The probe keeps the old shape on purpose: nothing on the chip is
        # worth keeping when it is the first thing flashed onto a board.
        pm = json.loads((hidden / "probe-manifest.json").read_text())
        check("the probe is still published merged, from offset 0",
              [p["offset"] for p in pm["builds"][0]["parts"]] == [0])
        check("a C3 is offered the probe (HW-71)",
              "ESP32-C3" in [build["chipFamily"] for build in pm["builds"]],
              str([build["chipFamily"] for build in pm["builds"]]))
        return hidden, build


def test_the_old_shape_destroys_what_the_new_one_keeps():
    """Both sequences, on one board, with the credentials actually in NVS."""
    with tempfile.TemporaryDirectory() as t:
        hidden = published(Path(t))
        if not hidden:
            return
        builds = json.loads((hidden / "panel-manifest.json").read_text())["builds"]
        if not builds:
            check("the panel is offered at all", False, "no builds in the manifest")
            return
        build = builds[0]

        before = board_in_the_field()
        check("the board under test has credentials to lose",
              SSID in nvs_of(before) and PASS in nvs_of(before)
              and HANDOFF in nvs_of(before))
        check("...and is running the other app slot",
              booted_slot(before) == 1)

        # OLD — one merged blob at offset 0, which is what the page served.
        merged = merged_from(build["parts"], hidden)
        old = board_in_the_field()
        old[0:len(merged)] = merged
        check("OLD: a merged image spans the nvs partition",
              len(merged) > NVS_OFF + NVS_LEN, f"{len(merged)} bytes")
        check("OLD: it is 0xFF over the whole of nvs",
              all(b == 0xFF for b in merged[NVS_OFF:NVS_OFF + NVS_LEN]))
        check("OLD: the credentials are gone after it is written",
              PASS not in nvs_of(old) and SSID not in nvs_of(old))
        check("OLD: the probe's handoff is gone with them",
              HANDOFF not in nvs_of(old))

        # NEW — each part at its own offset.
        new = apply_parts(board_in_the_field(), hidden, build)
        check("NEW: nvs is byte-identical to what was there before",
              nvs_of(new) == nvs_of(before))
        check("NEW: the credentials survive the flash",
              SSID in nvs_of(new) and PASS in nvs_of(new))
        check("NEW: so does the probe's handoff",
              HANDOFF in nvs_of(new))
        check("NEW: the app was written where the table puts ota_0",
              bytes(new[0x20000:0x20001]) == b"\xe9")
        check("NEW: the flash mode, size and frequency are the merged image's",
              bytes(new[2:4]) == bytes(merged[2:4])
              == bytes([FLASH_MODE, FLASH_SIZE_FREQ]))

        # otadata is the trap in the other direction, so it is asserted in the
        # only way that can fail: by taking it out and watching the board keep
        # booting the slot the flash did not write.
        check("NEW: otadata is written, so the board boots the slot just flashed",
              booted_slot(new) == 0)
        without = apply_parts(board_in_the_field(), hidden,
                              {"parts": [p for p in build["parts"]
                                         if p["offset"] != OTA_OFF]})
        check("...and without it the board would keep booting ota_1, "
              "which is what a flash that appears to do nothing looks like",
              booted_slot(without) == 1)


def test_a_blank_board_still_comes_up():
    with tempfile.TemporaryDirectory() as t:
        hidden = published(Path(t))
        if not hidden:
            return
        builds = json.loads((hidden / "panel-manifest.json").read_text())["builds"]
        if not builds:
            check("the panel is offered at all", False, "no builds in the manifest")
            return
        build = builds[0]
        blank = bytearray(b"\xff" * FLASH_BYTES)
        f = apply_parts(blank, hidden, build)
        check("a blank board gets a bootloader at 0x0",
              bytes(f[0:1]) == b"\xe9")
        check("...a partition table at 0x8000",
              bytes(f[0x8000:0x8002]) == b"\xaa\x50")
        check("...an app in ota_0", bytes(f[0x20000:0x20001]) == b"\xe9")
        check("...and boots it, because otadata was written",
              booted_slot(f) == 0)
        check("...with nvs left erased, which is what provisioning expects",
              all(b == 0xFF for b in nvs_of(f)))


def test_a_flash_that_would_erase_nvs_is_refused():
    """The check has to be able to fail, so it is shown failing."""
    with tempfile.TemporaryDirectory() as t:
        root = Path(t)
        site(root, with_parts=False)
        # The old shape, expressed as a parts directory: the app moved down to
        # 0x8000 so that writing it covers nvs. This is the manifest the page
        # served for months, and it must not be publishable now.
        d = parts_dir(root, files={"0x0": "bootloader/bootloader.bin",
                                   "0x8000": "panel.bin",
                                   "0xf000": "ota_data_initial.bin"})
        (d / "panel.bin").write_bytes(app_image(pad=0x40000))
        (d / "partition_table" / "partition-table.bin").write_bytes(
            (DATA / "panel-partition-table.bin").read_bytes())
        r = run_mksite(root)
        check("a manifest whose parts cover nvs is refused",
              r.returncode != 0 and "nvs" in (r.stdout + r.stderr),
              (r.stdout + r.stderr).strip().splitlines()[-1][:120]
              if r.returncode != 0 else "it was published")


def test_a_flash_that_skips_otadata_is_refused():
    with tempfile.TemporaryDirectory() as t:
        root = Path(t)
        site(root, with_parts=False)
        parts_dir(root, files={"0x0": "bootloader/bootloader.bin",
                               "0x8000": "partition_table/partition-table.bin",
                               "0x20000": "panel.bin"})
        r = run_mksite(root)
        check("a manifest that writes no otadata is refused",
              r.returncode != 0 and "otadata" in (r.stdout + r.stderr),
              (r.stdout + r.stderr).strip().splitlines()[-1][:120]
              if r.returncode != 0 else "it was published")


def test_a_missing_part_is_refused():
    with tempfile.TemporaryDirectory() as t:
        root = Path(t)
        site(root, with_parts=False)
        parts_dir(root, drop=("ota_data_initial.bin",))
        r = run_mksite(root)
        # The message matters, not only the exit code: with a zero-length part
        # the otadata check below refuses this too, and "it was refused for
        # some reason" would let the guard that names the actual fault rot
        # away unnoticed.
        check("a part named but not published is refused, and named",
              r.returncode != 0
              and "which is not published" in (r.stdout + r.stderr)
              and "ota_data_initial.bin" in (r.stdout + r.stderr),
              (r.stdout + r.stderr).strip().splitlines()[-1][:120]
              if r.returncode != 0 else "it was published")


def test_two_chips_ota_images_share_one_manifest():
    """The S3 stays the top level, which panels already flashed read; the P4 is chips.esp32p4. @req OTA-17"""
    with tempfile.TemporaryDirectory() as temporary:
        root = site(Path(temporary))
        (root / "firmware" / "panel-ota-esp32p4.bin").write_bytes(app_image("0.1.0+p4set.build"))
        result = run_mksite(root)
        check("two chips' OTA images are published", result.returncode == 0, result.stderr.strip()[-200:])
        body = (root / "cvsfl" / "firmware" / "firmware.json").read_text()
        manifest = json.loads(body)
        check("the top level is still the S3's, in the fields an old panel reads",
              [manifest[field] for field in ("version", "url", "target")] == ["0.1.0+testpage", "panel-ota-esp32s3.bin", "esp32s3"])
        check("the P4 has its own version and url, and names its table",
              manifest.get("chips") == {"esp32p4": {"version": "0.1.0+p4set.build", "url": "panel-ota-esp32p4.bin", "table": "esp32p4"}},
              str(manifest.get("chips")))
        check("the S3's top level names no table, so a panel already flashed reads what it read", "table" not in manifest)
        check("it stays inside the panel's read", len(body) < 1024, str(len(body)))
    with tempfile.TemporaryDirectory() as temporary:
        root = site(Path(temporary))
        (root / "firmware" / "panel-ota-esp32s3.bin").rename(root / "firmware" / "panel-ota-esp32p4.bin")
        result = run_mksite(root)
        only = mksite.manifest_json((root / "cvsfl" / "firmware" / "firmware.json").read_text())
        check("without an S3 image the P4 leads and no S3 panel is offered it",
              result.returncode == 0 and only["target"] == "esp32p4" and "chips" not in only, result.stderr.strip()[-200:])
        check("and the manifest it leads names the P4's table, which a P4 on partitions.csv refuses", only.get("table") == "esp32p4", str(only))


def test_an_update_image_without_a_build_number_is_not_published():
    """Every panel that ran a numbered image refuses an unnumbered one, so it never reaches firmware.json. @req OTA-2"""
    with tempfile.TemporaryDirectory() as temporary:
        root = site(Path(temporary))
        (root / "firmware" / "panel-ota-esp32s3.bin").write_bytes(app_image(number=0))
        result = run_mksite(root)
        check("an update image with no build number is refused, and the reason named",
              result.returncode != 0 and "no build number" in result.stdout + result.stderr
              and not (root / "cvsfl" / "firmware" / "firmware.json").exists(), result.stderr.strip()[-200:])


def test_the_probe_images_name_their_released_builds():
    """WEB-28, SRV-31: the builds a probe's `hello` names (16 hex of its ELF sha256) come from the probe images
    published, a bare app or a merged image's app partition, and the page and install/probe-builds.json carry the same list."""
    def with_sha(image, sha):
        image_bytes = bytearray(image)
        image_bytes[0x20 + 144:0x20 + 152] = bytes.fromhex(sha)
        return bytes(image_bytes)
    merged = bytearray(b"\xff" * 0x10000)
    struct.pack_into("<2sBBII16sI", merged, 0x8000, b"\xaa\x50", 0, 0x10, 0x10000, 0x100000, b"factory", 0)
    merged += with_sha(app_image(project="probe"), "a1217595a06009a0")
    with tempfile.TemporaryDirectory() as temporary:
        root = site(Path(temporary))
        (root / "firmware" / "probe-esp32.bin").write_bytes(with_sha(app_image(project="probe"), "0efe33d400e14045"))
        (root / "firmware" / "probe-esp32c3.bin").write_bytes(bytes(merged))
        result = run_mksite(root)
        check("mksite.py ran", result.returncode == 0, result.stderr.strip()[-200:])
        listed = json.loads((root / "install" / "probe-builds.json").read_text())["builds"]
        check("both images' builds are listed", listed == ["0efe33d400e14045", "a1217595a06009a0"], str(listed))
        page = (root / "install" / "index.html").read_text()
        check("and the page carries the same list", '"probeBuilds": ["0efe33d400e14045", "a1217595a06009a0"]' in page, "")


def test_the_version_carries_the_build():
    """OTA-5: the set is the part before the dot, the build the part after it,
    and both the page and the manifest name the version the image names."""
    with tempfile.TemporaryDirectory() as t:
        d = Path(t)
        cases = {
            "0.1.1+7c0eacd6.4dfa0c7": ("7c0eacd6", "4dfa0c7"),
            "0.1.1+7c0eacd6.dev": ("7c0eacd6", "dev"),
            "0.1.0+1cb10bdc": ("1cb10bdc", None),
        }
        for version, (sid, build) in cases.items():
            (d / "img.bin").write_bytes(app_image(version))
            f = mksite.image_facts(d / "img.bin")
            check(f"{version}: set {sid}, build {build}",
                  (f["set_id"], f["build"]) == (sid, build),
                  f"got set {f['set_id']!r}, build {f['build']!r}")
        (d / "img.bin").write_bytes(app_image("0.1.0+uncomposed.dev"))
        refused = False
        try:
            mksite.refuse_uncomposed(mksite.image_facts(d / "img.bin"))
        except SystemExit:
            refused = True
        check("an uncomposed hand build is still refused for publishing",
              refused)

        version = "0.1.1+7c0eacd6.4dfa0c7"
        root = site(d / "site", version=version)
        r = run_mksite(root)
        check("mksite.py publishes an image whose version carries a build",
              r.returncode == 0, r.stderr.strip()[-200:])
        if r.returncode != 0:
            return
        hidden = root / "cvsfl"
        ota = mksite.manifest_json((hidden / "firmware" / "firmware.json").read_text())
        check("firmware.json names the version read out of the image, build "
              "included", ota["version"] == version, ota["version"])
        pm = json.loads((hidden / "panel-manifest.json").read_text())
        check("the installer's manifest carries it, so the flash dialog "
              "shows it", pm["version"] == version, pm["version"])
        page = (hidden / "index.html").read_text()
        check("the flashing page shows it beside the button",
              version in page)


def signed(blob, seed):
    """`blob` padded to a sector, then a signature sector whose key is `seed` bytes."""
    body = blob + b"\xff" * (-len(blob) % 4096)
    sig = bytearray(4096)
    sig[0], sig[1] = 0xE7, 0x02
    sig[36:36 + 776] = bytes([seed]) * 776
    return body + bytes(sig)


def throwaway_key(directory):
    """A fresh RSA-3072 PEM made for this run only, never a real key."""
    path = Path(directory) / "throwaway.pem"
    subprocess.run(["openssl", "genrsa", "-out", str(path), "3072"], check=True, capture_output=True)
    return path.read_text()


def signature_verifies(pem, data, signature_hex):
    """openssl's verdict on `signature_hex` over `data` against the public half of `pem`."""
    public = mksite.openssl_with_key(["pkey", "-in", "{key}", "-pubout"], pem, b"").stdout.decode()
    with tempfile.TemporaryDirectory() as scratch:
        signature = Path(scratch) / "sig"
        signature.write_bytes(bytes.fromhex(signature_hex))
        return mksite.openssl_with_key(["dgst", "-sha256", "-verify", "{key}", "-signature", str(signature)],
                                       public, data).returncode == 0


def signed_pair_site(directory):
    root = site(Path(directory) / "site")
    app = app_image("0.1.1+7c0eacd6.4dfa0c7")
    (root / "firmware" / "panel-ota-esp32s3.bin").write_bytes(signed(app, 1))
    (root / "firmware" / "panel-ota-esp32s3-dev.bin").write_bytes(signed(app, 2))
    return root


def test_a_manifest_is_signed_before_any_panel_reads_it():
    """OTA-2, OTA-7: the JSON line, then `sig <hex>` over every byte before it; signed images without a key are refused."""
    with tempfile.TemporaryDirectory() as temporary:
        root = signed_pair_site(temporary)
        result = run_mksite(root)
        check("signed images with no key to sign their manifest are refused, and the reason named",
              result.returncode != 0 and "no key to sign it" in result.stdout + result.stderr, result.stderr.strip()[-200:])
        pem = throwaway_key(temporary)
        os.environ[mksite.SIGNING_KEY_VARIABLE] = pem
        try:
            result = run_mksite(root)
        finally:
            os.environ.pop(mksite.SIGNING_KEY_VARIABLE)
        check("with a key they publish", result.returncode == 0, result.stderr.strip()[-200:])
        if result.returncode:
            return
        body = (root / "cvsfl" / "firmware" / "firmware.json").read_bytes()
        signed_part, _, line = body.rpartition(b"\n" + mksite.SIGNATURE_LINE.encode())
        signed_part += b"\n"
        check("the last line is the signature, after a JSON line an older panel reads whole",
              line.endswith(b"\n") and len(signed_part) < mksite.MANIFEST_READ_BYTES
              and json.loads(signed_part)["version"] == "0.1.1+7c0eacd6.4dfa0c7", body[-80:])
        signature = line.decode().strip()
        check("it verifies over every byte before it", signature_verifies(pem, signed_part, signature))
        tampered = signed_part.replace(b"0.1.1", b"0.1.2")
        check("and not over a manifest changed after signing", not signature_verifies(pem, tampered, signature))
        check("the whole file stays inside a panel's read", len(body) < mksite.MANIFEST_SIGNED_BYTES, len(body))
        pages_job_reads_it(root / "cvsfl", temporary)


def pages_job_reads_it(published_root, temporary):
    """#3093: the pages job runs on main alone; its manifest readers run here, on the manifest just signed."""
    firmware = published_root / "firmware"
    version = pages_manifest.leading_json((firmware / "firmware.json").read_text())["version"]
    pages_manifest.check(firmware)
    bundle = Path(temporary) / "virtual-panel.tgz"
    with tarfile.open(bundle, "w:gz") as archive:
        data = json.dumps({"fw": version}).encode()
        member = tarfile.TarInfo("bundle.json")
        member.size = len(data)
        archive.addfile(member, io.BytesIO(data))
    panel = published_root / "virtual-panel"
    check("the pages job checks it against its image, reads the set and publishes the virtual panel it names",
          pages_manifest.set_id(firmware / "panel-ota-esp32s3.bin") in version
          and pages_manifest.virtual_panel(Path(temporary) / "none", panel, firmware / "firmware.json", [bundle]) == version
          and (panel / version / "virtual-panel.tgz").is_file())


def test_each_key_gets_its_own_image():
    """OTA-2: a board takes only its own key's image, so the manifest names one per key."""
    with tempfile.TemporaryDirectory() as temporary:
        root = signed_pair_site(temporary)
        app = app_image("0.1.1+7c0eacd6.4dfa0c7")
        os.environ[mksite.SIGNING_KEY_VARIABLE] = throwaway_key(temporary)
        try:
            result = run_mksite(root)
        finally:
            os.environ.pop(mksite.SIGNING_KEY_VARIABLE)
        check("a release/dev pair publishes", result.returncode == 0, result.stderr.strip()[-200:])
        if result.returncode:
            return
        manifest = mksite.manifest_json((root / "cvsfl" / "firmware" / "firmware.json").read_text())
        images = {image["key"]: image for image in manifest.get("images", [])}
        check("url stays the release image, for boards that predate images",
              manifest["url"] == "panel-ota-esp32s3.bin", manifest["url"])
        check("the manifest names the chip its image is for, so another chip's board declines it (OTA-4)",
              manifest.get("target") == "esp32s3", manifest)
        check("the manifest names both keys' images",
              images.get("release", {}).get("url") == "panel-ota-esp32s3.bin"
              and images.get("dev", {}).get("url") == "panel-ota-esp32s3-dev.bin", manifest)
        check("...under different digests",
              len({image["digest"] for image in images.values()}) == 2, images)
        check("an unsigned image has no key", mksite.image_key(app) is None)


def test_dev_channel_gets_its_own_manifest():
    """WEB-16: the page's Dev choice hands the installer the -dev parts."""
    with tempfile.TemporaryDirectory() as t:
        root = site(Path(t))
        parts_dir(root, name="panel-esp32s3-dev")
        r = run_mksite(root)
        check("a site with dev parts publishes", r.returncode == 0, r.stderr.strip()[-200:])
        if r.returncode:
            return
        hidden = root / "cvsfl"
        dev = json.loads((hidden / "panel-dev-manifest.json").read_text())
        rel = json.loads((hidden / "panel-manifest.json").read_text())
        check("the dev manifest names only the -dev parts",
              [p["path"].split("/")[1] for p in dev["builds"][0]["parts"]] == ["panel-esp32s3-dev"] * 4,
              dev["builds"])
        check("the release manifest never names them",
              all("-dev" not in p["path"] for b in rel["builds"] for p in b["parts"]), rel["builds"])
        own = json.loads((hidden / "install-dlc35010r-dev.json").read_text())
        check("each board gets a dev manifest, naming only -dev parts",
              [p["path"].split("/")[1] for p in own["builds"][0]["parts"]] == ["panel-esp32s3-dev"] * 4,
              own["builds"])
        data = page_data(hidden)
        check("and offers it", "dlc35010r" in data["dev"] and "lines" not in data)


def test_the_packages_are_inlined_unchanged():
    """@req WEB-25: the page carries @lumilang/board-fingerprint and the importers byte for byte."""
    import mksite
    root = mksite.package_root("board-fingerprint")
    script, version = mksite.module_script("BoardFingerprint")
    check("the module script holds the package's index.js whole", (root / "index.js").read_text() in script, version)
    out = Path(tempfile.mkdtemp())
    try:
        mksite.publish_importer.cache_clear()
        mksite.publish_importer(out)
        imp = mksite.package_root("board-import")
        same = all((out / "board-import" / r).read_bytes() == (imp / r).read_bytes() for r in ("src/index.js", "src/formats/esphome.js"))
        check("the importers are published beside the page unchanged", same)
        mksite.publish_setup_composer.cache_clear()
        mksite.publish_setup_composer(out)
        setup = mksite.package_root("board-fingerprint")
        check("the setup composer and its schema are published beside the page unchanged (HW-149)",
              all((out / "board-fingerprint" / name).read_bytes() == (setup / name).read_bytes() for name in ("index.js", "setup.js", "setup_fields.json")))
        check("and the page's head imports it", mksite.PAGE_HEAD.count('import * as BoardSetup from "./board-fingerprint/setup.js"') == 1)
    finally:
        shutil.rmtree(out)
        mksite.publish_importer.cache_clear()
        mksite.publish_setup_composer.cache_clear()


def test_a_board_install_keeps_nvs_and_names_one_chip():
    """@req WEB-16: /install/ is the one install page, and a board's own manifest names that board's chip only, as parts."""
    with tempfile.TemporaryDirectory() as t:
        hidden = published(Path(t))
        if not hidden:
            return
        m = json.loads((hidden / "install-dlc35010r.json").read_text())
        pub = hidden.parent / "install"
        public = (pub / "index.html").read_bytes()
        check("/install/ holds the install page byte for byte, never naming the unlisted slug (WEB-35)",
              public == (hidden / "index.html").read_bytes() and b"cvsfl" not in public and b'id="fpChoice"' in public, public[:80])
        second = []
        sitecheck.check_one_install_page(sitecheck.Site(str(hidden.parent)), second)
        check("no other page or script of the site installs boards", not second, second)
        (pub / "ha").mkdir()
        (pub / "ha" / "index.html").write_bytes(public)
        sitecheck.check_one_install_page(sitecheck.Site(str(hidden.parent)), second)
        check("and a third address for it is named, even as an exact copy", len(second) == 1 and second[0].startswith("install/ha/index.html"), second)
        check("neither the page nor the site carries the old installer", not list(hidden.parent.rglob("*esp-web-tools*")))
        check("with the probe's manifest, its parts and the importers beside it",
              (pub / "probe-manifest.json").is_file() and (pub / "board-import" / "src" / "index.js").is_file() and
              all((pub / p["path"]).is_file() for b in json.loads((pub / "probe-manifest.json").read_text())["builds"] for p in b["parts"]))
        pm = json.loads((pub / "install-dlc35010r.json").read_text())
        check("with its own manifest and every part it names beside it",
              all((pub / p["path"]).is_file() for b in pm["builds"] for p in b["parts"]), pm["builds"])
        check("the board's manifest holds one build, for its chip",
              [b["chipFamily"] for b in m["builds"]] == ["ESP32-S3"])
        check("the erase is asked, not done", m["new_install_prompt_erase"] is True)
        after = apply_parts(board_in_the_field(), hidden, m["builds"][0])
        check("a re-install keeps Wi-Fi and broker in nvs",
              nvs_of(after) == nvs_of(board_in_the_field()))


def page_data(hidden):
    """The data the published install page carries."""
    return json.loads(re.search(r"window.FLEET = (\{.*?\});</script>", (hidden / "index.html").read_text()).group(1))


def test_the_install_page_keeps_pins_out():
    """WEB-29, WEB-33: no setup line and no pin travels with the page; the board service answers them."""
    with tempfile.TemporaryDirectory() as scratch:
        hidden = published(Path(scratch))
        if not hidden:
            return
        page, data = (hidden / "index.html").read_text(), page_data(hidden)
        check("no setup line travels with the page", "lines" not in data and "setup=" not in page)
        check("and no pin", not re.search(r"sig=\d", page))
        check("and carries no board, since none is built into the panel image", "boards" not in data)
        check("every board with a manifest is named, experimental ones too, and each manifest is a file",
              len(data["installable"]) > 5 and "dlc35010r" in data["installable"] and "nm-epd-420" in data["installable"]
              and all((hidden / f"install-{board}.json").is_file() for board in data["installable"]), data["installable"])
        check("no per-board setup file is published", not (hidden / "setup").exists() and not (hidden.parent / "install" / "setup").exists())


def test_no_published_page_takes_its_service_from_its_address():
    """WEB-35: a query override of the board service is a test hook; no published page reads one (WEB-22's rule)."""
    with tempfile.TemporaryDirectory() as scratch:
        hidden = published(Path(scratch))
        if not hidden:
            return
        pages = [hidden / "index.html", hidden.parent / "install" / "index.html"]
        override = re.compile(r"""\.get\(\s*['"]api['"]\s*\)""")
        check("none reads an api query", not [page.name for page in pages if override.search(page.read_text())])


def test_a_stand_in_board_service_is_not_published():
    """An empty service, or a name that can never resolve, fails the build of the site and not a check after its publish. @req WEB-39"""
    with tempfile.TemporaryDirectory() as temporary:
        root = site(Path(temporary))
        for value, fine in (("/api/setup", True), ("", False), ("https://board-service.example.invalid", False), ("https://board-service.test/v1", False)):
            result = subprocess.run([sys.executable, str(MKSITE), str(root), "--identify-api", value], capture_output=True, text=True)
            check(f"--identify-api {value!r} is {'published' if fine else 'refused, and named'}",
                  result.returncode == 0 if fine else result.returncode != 0 and "board service" in result.stderr, result.stderr.strip()[-200:])


def test_a_served_store_channel_comes_forward():
    """A panel pinned to a set's channel keeps the manifest and the images it reads today once that set is no longer built. @req OTA-18"""
    with tempfile.TemporaryDirectory() as temporary:
        old, new = Path(temporary, "old"), Path(temporary, "new")
        for store, name in ((old, "0ld"), (new, "4ew")):
            (store / "sets" / name).mkdir(parents=True)
            (store / "img").mkdir()
            images = [{"key": key, "url": f"../../img/{name}{suffix}.bin"} for key, suffix in (("release", ""), ("dev", "-dev"))]
            (store / "sets" / name / "firmware.json").write_text(json.dumps({"url": images[0]["url"], "images": images}) + "\nsig 00\n")
            for suffix in ("", "-dev"):
                (store / "img" / f"{name}{suffix}.bin").write_bytes(app_image(f"0.1.0+{name}.build"))

        def carry():
            return subprocess.run([sys.executable, str(MKSITE.with_name("pages_manifest.py")), "channels", str(old), str(new)], capture_output=True, text=True)
        result = carry()
        served = [path.relative_to(old) for path in old.rglob("*") if path.is_file()]
        check("the served channel and both its images are in the new store, byte for byte",
              result.returncode == 0 and len(served) == 3 and all((new / path).is_file() and (new / path).read_bytes() == (old / path).read_bytes() for path in served),
              result.stderr.strip()[-200:])
        check("the channel this build made is kept as built", (new / "sets" / "4ew" / "firmware.json").is_file())
        built = (new / "sets" / "0ld" / "firmware.json")
        if built.is_file():
            built.write_text("{}")
        check("a set this build does make is not replaced by the served one", carry().returncode == 0 and built.is_file() and built.read_text() == "{}")
        shutil.rmtree(new / "sets" / "0ld", ignore_errors=True)
        (old / "img" / "0ld-dev.bin").unlink()
        broken = carry()
        check("a channel whose image is gone is refused, and named", broken.returncode != 0 and "0ld-dev.bin" in broken.stderr, broken.stderr.strip()[-200:])


def test_the_page_offers_what_the_manifest_calls_supported():
    """HW-151: a board whose expander or expander role the firmware cannot drive is listed with what it waits on; no generated file carries a touch part the image cannot open."""
    support = mksite.firmware_support()
    experimental, left_out = experimental_boards.install_inputs(mksite.read_board_text, support)
    with tempfile.TemporaryDirectory() as hidden:
        entries, _ = mksite.install_boards([], experimental, left_out, [], [], Path(hidden), "1", support)
    by = {entry["id"]: entry for entry in entries}
    check("a board behind an expander chip the firmware cannot drive is not offered, and says what it waits on",
          by["elecrow_crowpanel_advance_43_v11"]["status"] == "unsupported" and "STC8H1K28 expander" in by["elecrow_crowpanel_advance_43_v11"]["why"],
          by["elecrow_crowpanel_advance_43_v11"])
    check("a touch_en is no block: CoreS3 waits on its PMIC backlight, not on a role",
          [each["node"] for each in support.results["m5stack_core_s3"]["blocked"]] == ["pmic:AXP2101"], support.results["m5stack_core_s3"])
    blocked = [board["id"] for board in experimental if board.get("touch") and support.result_of(board)["touch"] == "blocked"]
    check("no generated board file carries a touch part the image cannot open", blocked == [], blocked)


def test_the_listing_never_drops_a_board():
    """WEB-29: install_boards, which the board service's catalogue is built from, lists a board the image cannot drive with its reason."""
    boards = [b for b in map(mksite.read_board, sorted((ROOT / "boards").glob("*.yml"))) if b.get("id")]
    experimental, left_out = experimental_boards.install_inputs(mksite.read_board_text, mksite.firmware_support())
    with tempfile.TemporaryDirectory() as hidden:
        entries, _ = mksite.install_boards(boards, experimental, left_out, [], [], Path(hidden), "1", mksite.firmware_support())
    by = {board["id"]: board for board in entries}
    check("each left-out board is listed with a reason", all(by[item["id"]]["status"] == "unsupported" and by[item["id"]]["why"]
                                                           for item in left_out if not (ROOT / "boards" / (item["id"] + ".yml")).exists()))
    check("an unverified hand-written board is experimental, not verified",
          by["nm-epd-420"]["tier"] == "experimental" and by["dlc35010r"]["tier"] == "verified")


def test_no_board_is_compiled_in():
    """HW-1: no image carries a board; the P4's was the last."""
    c = (ROOT / "panel" / "main" / "panel_config.c").read_text()
    check("panel_config.c names no board", "strlcpy(c->id, \"" not in c and "static void fallback(" not in c)
    check("and the page offers none as built in", not hasattr(mksite, "builtin_ids"))


def test_a_turned_board_line_carries_its_mounting():
    """HW-70: the 7B's glass is built in upside down and no image default says so; its line does."""
    turned = mksite.board_setup(mksite.read_board(ROOT / "boards" / "waveshare-p4-7b.yml"))
    upright = mksite.board_setup(mksite.read_board(ROOT / "boards" / "dlc35010r.yml"))
    check("the Waveshare 7B's line says rotm=180", " rotm=180 " in turned + " ", turned)
    check("an upright board's line says nothing of it", "rotm" not in upright, upright)


# @req HW-192
def test_an_unturned_glass_shown_turned_sends_its_shown_rotation():
    """HW-192: the Tab5's glass is mounted unturned and its picture shown landscape, so its line says rot=90 and no rotm, which
    would tell the panel that touch already reports the turned frame."""
    line = mksite.board_setup(mksite.read_board(ROOT / "boards" / "m5stack-tab5.yml"), unverified_ok=True)
    check("the Tab5's line says rot=90", " rot=90 " in line + " ", line)
    check("and no rotm", "rotm" not in line, line)
    check("a shown rotation of 0 is stated, not dropped", mksite.rotation_setup({"rotation": 180, "rotation_shown": 0}) == ["rotm=180", "rot=0"])
    check("a board that states neither sends neither", mksite.rotation_setup({"interface": "spi"}) == [])


def test_an_epaper_line_carries_busy():
    """WEB-24/HW-23: an SPI e-paper's line is the one the door's test stores, BUSY eighth; an SPI LCD keeps seven."""
    b = mksite.read_board(ROOT / "boards" / "trmnl-og-75.yml")
    door = (ROOT / "panel" / "test" / "test_setup_door.c").read_text()
    at = door.index('"setup id=trmnl-og-75')
    want = "".join(re.findall(r'"([^"]*)"', door[at:door.index(";", at)]))
    check("the TRMNL line is the one the door's test stores",
          same_fields("setup " + (mksite.board_setup(b, unverified_ok=True) or ""), want), want)
    lcd = {"panel": {"interface": "spi", "unverified": False, "width": 240, "height": 320, "sck": 1, "mosi": 2, "cs": 3, "dc": 4, "rst": 5},
           "mcu": {"unverified": False}, "id": "x"}
    check("an SPI LCD's line keeps seven pins", "sig=1,2,-1,3,4,5,-1 " in mksite.board_setup(lcd) + " ")
    support = mksite.firmware_support()
    with tempfile.TemporaryDirectory() as scratch:
        unready, _ = mksite.install_entry({**b, "panel": {key: value for key, value in b["panel"].items() if key != "busy"}}, [], [], Path(scratch), "1", support)
        ready, _ = mksite.install_entry(b, [], [], Path(scratch), "1", support)
    check("an e-paper whose line names no BUSY is not offered, and says why", unready["status"] == "unsupported" and "BUSY" in unready["why"], unready)
    check("with its BUSY it is refused for nothing of the kind", "BUSY" not in ready.get("why", ""), ready)
    generated = [board for board in experimental_boards.install_inputs(mksite.read_board_text, support)[0] if support.result_of(board)["epaper"]]
    busy_absent = [board["id"] for board in generated if mksite.busy_missing(support.result_of(board), mksite.board_setup(board, unverified_ok=True) or "")]
    check("every generated e-paper board carries the BUSY its catalogue entry states", generated and busy_absent == [], (len(generated), busy_absent))


def test_a_diagonal_stated_in_inch_reaches_the_line():
    """HW-11: diagonal_inch alone gives dmm = round(inch x 25.4), a round panel's sqrt(2) more; a stated diagonal_mm wins."""
    panel = {"interface": "spi", "unverified": False, "width": 240, "height": 320, "sck": 1, "mosi": 2, "cs": 3, "dc": 4, "rst": 5}
    board = {"panel": panel, "mcu": {"unverified": False}, "id": "x", "diagonal_inch": 2.8}
    check("2.8 in is 71 mm", " dmm=71" in mksite.board_setup(board), mksite.board_setup(board))
    round_board = {**board, "diagonal_inch": 1.28, "panel": {**panel, "height": 240, "shape": "round"}}
    check("1.28 in across a round panel is 46 mm corner to corner", " dmm=46" in mksite.board_setup(round_board), mksite.board_setup(round_board))
    check("a stated diagonal_mm wins", " dmm=60" in mksite.board_setup({**board, "panel": {**panel, "diagonal_mm": 60}}))
    sized = mksite.board_setup({**board, "panel": {**panel, "width_mm": 40, "height_mm": 50}})
    check("a stated active area carries wmm and hmm, and the composer derives dmm from them (HW-11)", " wmm=40 hmm=50 dmm=64 " in sized + " ", sized)
    check("a diagonal beside an active area is not stated twice", " dmm=64 " in mksite.board_setup({**board, "panel": {**panel, "width_mm": 40, "height_mm": 50, "diagonal_mm": 90}}) + " ")
    del board["diagonal_inch"]
    check("no size, no dmm", "dmm" not in mksite.board_setup(board))


def catalogue_lines():
    """{id: setup line} for every board on file, hand-written and generated, as the page reads it."""
    boards = [board for board in map(mksite.read_board, sorted((ROOT / "boards").glob("*.yml"))) if board.get("id")]
    boards += experimental_boards.install_inputs(mksite.read_board_text, mksite.firmware_support())[0]
    return {board["id"]: mksite.board_setup(board, unverified_ok=True) for board in boards}


def line_density(line):
    """The density the panel derives from a setup line, as panel_dpi() does; None without a size."""
    stated = {key: int(value) for key, value in (word.split("=", 1) for word in line.split()) if key in ("w", "h", "wmm", "hmm", "dmm")}
    millimetres = math.hypot(stated["wmm"], stated["hmm"]) if stated.get("wmm") and stated.get("hmm") else stated.get("dmm")
    return math.hypot(stated["w"], stated["h"]) / (millimetres / 25.4) if millimetres else None


def wrong_round_densities():
    """{id: (density of its line, width over diameter)} of the round boards whose line is off by more than whole-mm rounding."""
    import boardgen
    boards = [board for board in map(mksite.read_board, sorted((ROOT / "boards").glob("*.yml"))) if board.get("id")]
    boards += experimental_boards.install_inputs(mksite.read_board_text, mksite.firmware_support())[0]
    checked, wrong = 0, {}
    for board in boards:
        panel = board.get("panel") or {}
        area = boardgen.active_area(panel)
        diameter = area[0] / 25.4 if area else board.get("diagonal_inch")
        if panel.get("shape") != "round" or not diameter:
            continue
        checked += 1
        density, expected = line_density(mksite.board_setup(board, unverified_ok=True)), panel["width"] / diameter
        if density is None or abs(density - expected) > expected * 0.5 / (diameter * 25.4 - 0.5):
            wrong[board["id"]] = (density, expected)
    return checked, wrong


def test_a_round_board_is_as_dense_as_width_over_diameter():
    """@req HW-109: a round panel's stated size is its diameter, so no line may carry it as the diagonal of a square."""
    import boardgen
    checked, wrong = wrong_round_densities()
    check("every round board's line gives width over diameter", checked >= 10 and not wrong, (checked, wrong))
    fixed = boardgen.diagonal_millimetres
    boardgen.diagonal_millimetres = lambda board: (board.get("panel") or {}).get("diagonal_mm") or (board.get("diagonal_inch") or 0) * 25.4 or None
    try:
        check("mutant: the diameter sent as a diagonal is caught", len(wrong_round_densities()[1]) >= 6)
    finally:
        boardgen.diagonal_millimetres = fixed


def keys_of(line):
    return [word.split("=")[0] for word in line.split()]


def test_every_catalogue_line_comes_from_the_composer():
    """HW-149: each board on file has a line the composer accepts, inside its body budget and in the schema's order."""
    board_setup = mksite.line_composer()
    lines = catalogue_lines()
    check("a line for every board on file", len(lines) > 90 and all(lines.values()), len(lines))
    widest = max(len(line.encode()) for line in lines.values())
    check("every body fits the composer's budget, leaving room for mac=, len=, fp= and share=", widest <= board_setup.BODY_MAX, f"widest {widest} of {board_setup.BODY_MAX}")
    keys = list(board_setup.SETUP_FIELDS)
    check("in the schema's field order", all(keys_of(line) == sorted(keys_of(line), key=keys.index) for line in lines.values()))


def test_no_catalogue_line_states_a_missing_touch_bus():
    """HW-149 HW-11: no placeholder touch bus (which reads as a touch controller left unnamed), and a diagonal beside any size."""
    board_setup = mksite.line_composer()
    lines = catalogue_lines()
    check("no line states a touch bus of -1", not [ident for ident, line in lines.items() if re.search(r"\btsda=-1\b", line)])
    lacks = [item["field"] for line in lines.values() for item in board_setup.compose_line(board_setup.parse_line(line)["fields"])["lacks"]]
    check("so the composer reports no false lacks tctrl", "tctrl" not in lacks, lacks.count("tctrl"))
    sized = [set(keys_of(line)) for line in lines.values()]
    check("a line that states any size carries the diagonal", all("dmm" in keys for keys in sized if keys & {"wmm", "hmm"}))


def test_a_board_the_composer_refuses_has_no_line():
    """HW-149: a board file without pixels cannot be configured, and the page does not offer a line the panel would refuse."""
    bare = {"panel": {"interface": "spi", "unverified": False, "sck": 1, "mosi": 2, "cs": 3, "dc": 4, "rst": 5}, "mcu": {"unverified": False}, "id": "x"}
    check("no width, no line", mksite.board_setup(bare) is None)


def test_the_tab5_line_is_the_one_the_cut_short_test_uses():
    """HW-147: the longest line on file, as panel/test/test_setup_door.c cuts it (tab5_line.h)."""
    board = mksite.read_board(ROOT / "boards" / "m5stack-tab5.yml")
    door = (ROOT / "panel" / "test" / "tab5_line.h").read_text()
    at = door.index('TAB5_LINE[] = "setup id=m5stack-tab5')
    want = "".join(re.findall(r'"([^"]*)"', door[at:door.index(";", at)]))
    check("the Tab5's line is the one the door's test cuts",
          same_fields("setup " + (mksite.board_setup(board, unverified_ok=True) or ""), want), want)


def test_the_picker_preselects_what_the_firmware_parses():
    """WEB-24/HW-31: the 4848S040's line is the one panel/test/test_setup_door.c
    feeds the door, and its pick manifest names only its chip's build."""
    b = mksite.read_board(ROOT / "boards" / "esp32-4848s040c.yml")
    door = (ROOT / "panel" / "test" / "test_setup_door.c").read_text()
    want = "".join(re.findall(r'"([^"]*)"', door[door.index("LINE = "):door.index(";", door.index("LINE = "))]))
    check("the picker's line is the one the door's test stores",
          same_fields("setup " + (mksite.board_setup(b, unverified_ok=True) or ""), want), want)
    check("without `unverified_ok` it has no line while unverified", mksite.board_setup(b) is None)
    g = mksite.read_board(ROOT / "boards" / "esp32-2424s012.yml")
    at = door.index('LINE = "setup id=esp32-2424s012')
    want = "".join(re.findall(r'"([^"]*)"', door[at:door.index(";", at)]))
    check("the 2424S012's line is the one the door's test stores (HW-32)",
          same_fields("setup " + (mksite.board_setup(g, unverified_ok=True) or ""), want), want)
    with tempfile.TemporaryDirectory() as t:
        hidden = published(Path(t))
        if not hidden:
            return
        have = set(page_data(hidden)["installable"])
        check("the 4848S040 has an image and a manifest",
              "esp32-4848s040c" in have and (hidden / "install-esp32-4848s040c.json").is_file())
        m = json.loads((hidden / "install-esp32-4848s040c.json").read_text())
        check("its manifest holds the ESP32-S3 build only",
              [x["chipFamily"] for x in m.get("builds", [])] == ["ESP32-S3"], m)
        check("the 2424S012 waits for an ESP32-C3 build this fixture does not publish (HW-32)", "esp32-2424s012" not in have)
        check("the CrowPanel 2.4 waits for the 4 MB ESP32 class image, not a chip's (HW-54)", "dis03024h" not in have)
        check("the CrowPanel 7.0 waits for the 4 MB ESP32-S3 class image, not the 16 MB one (HW-54)", "dis08070h" not in have)


def test_a_class_gets_its_own_image():
    """HW-54: a 4 MB class (panel-esp32s3-4mb/) is the manifest of the boards of that chip and flash size only;
    the chip's own image stays every other board's, and the all-boards manifest names one build."""
    b = mksite.read_board(ROOT / "boards" / "dis08070h.yml")
    door = (ROOT / "panel" / "test" / "test_setup_door.c").read_text()
    at = door.index('"setup id=dis08070h')
    want = "".join(re.findall(r'"([^"]*)"', door[at:door.index(";", at)]))
    check("the CrowPanel 7.0 line is the one the door's test stores",
          same_fields("setup " + (mksite.board_setup(b, unverified_ok=True) or ""), want), want)
    g = mksite.read_board(ROOT / "boards" / "dis03024h.yml")
    at = door.index('"setup id=dis03024h')
    want = "".join(re.findall(r'"([^"]*)"', door[at:door.index(";", at)]))
    check("the CrowPanel 2.4 line is the one the door's test stores, its XPT2046 on spi",
          same_fields("setup " + (mksite.board_setup(g, unverified_ok=True) or ""), want), want)
    with tempfile.TemporaryDirectory() as t:
        parts_dir(Path(t), name="panel-esp32s3-4mb")
        hidden = published(Path(t))
        if hidden:
            check_board_image(hidden)


def test_a_revision_class_has_its_own_probe():
    """HW-208: the rev 3 P4's probe is a class build beside the P4's own, each naming the revisions it boots."""
    with tempfile.TemporaryDirectory() as temporary:
        firmware = Path(temporary)
        for name in ("probe-esp32p4.bin", "probe-esp32p4-rev3.bin", "panel-esp32p4-rev3.bin"):
            (firmware / name).write_bytes(app_image(project="probe"))
        probes = {build.get("class"): build for build in mksite.builds_for(firmware, "probe")}
        check("the P4 has a probe for rev 0 to 1 and a class probe for rev 3",
              set(probes) == {None, "esp32p4-rev3"} and probes[None]["revisions"] == [0, 199]
              and probes["esp32p4-rev3"]["revisions"] == [300, 399]
              and probes["esp32p4-rev3"]["parts"][0]["path"] == "firmware/probe-esp32p4-rev3.bin", probes)
        check("a panel class's merged image is not offered: it publishes parts", mksite.builds_for(firmware, "panel") == [],
              mksite.builds_for(firmware, "panel"))


def test_the_install_site_offers_every_published_image():
    """WEB-39: lumilang.ai's site (`--every-image`) is refused without a first flash for every published chip and class, and
    release-image.yml builds every one of them and its chip's probe on every run, so no run's site is S3 alone."""
    published_targets = sorted(name for name, target in json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"].items()
                               if target.get("publish") in ("chip", "class"))
    with tempfile.TemporaryDirectory() as t:
        root = site(Path(t))
        (root / "firmware" / "probe-esp32s3.bin").write_bytes(app_image(project="probe"))
        refused = subprocess.run([sys.executable, str(MKSITE), str(root), "--every-image"], capture_output=True, text=True)
        check("a site with the S3 image alone is refused", refused.returncode != 0 and "esp32c3-4mb" in refused.stderr
              and "esp32s3," not in refused.stderr, refused.stderr.strip()[-300:])
        plain = subprocess.run([sys.executable, str(MKSITE), str(root), "--no-board-pages"], capture_output=True, text=True)
        page = (root / "install" / "index.html").read_text() if plain.returncode == 0 else ""
        check("--no-board-pages writes no page per board, and the install page links none", plain.returncode == 0
              and not (root / "boards").exists() and '"boardPages": false' in page, plain.stderr.strip()[-300:])
        firmware = Path(t) / "every"
        for name in published_targets:
            (firmware / f"first-{name}").mkdir(parents=True)
        check("every published target's first flash is enough", mksite.missing_first_flashes(firmware) == [])
        entry = {"version": "1", "url": "x.bin"}
        feed = {**entry, "target": "esp32s3", "chips": {"esp32p4": entry, "esp32p4-rev3": entry}}
        (firmware / "firmware.json").write_text(json.dumps(feed) + "\nsig 00\n")
        mksite.refuse_missing_updates(firmware)   # raises when an entry is missing
        del feed["chips"]["esp32p4-rev3"]
        (firmware / "firmware.json").write_text(json.dumps(feed))
        try:
            mksite.refuse_missing_updates(firmware)
            said = ""
        except SystemExit as refusal:
            said = str(refusal)
        check("a feed without a published class's update is refused by name", "no update for esp32p4-rev3:" in said, said)
    if not (ROOT / ".github" / "workflows" / "release-image.yml").is_file():
        return   # the release workflows are not part of this repository; the checks below are of them
    workflow = (ROOT / ".github" / "workflows" / "release-image.yml").read_text()
    images = json.loads(re.search(r"image: (\[[^\]]*\])", workflow).group(1))
    chips = json.loads(re.search(r"chip: (\[[^\]]*\])", workflow).group(1))
    check("release-image.yml builds every published target on every run", sorted(images) == published_targets, images)
    own_probes = {name for name in published_targets if (ROOT / "probe" / f"sdkconfig.{name}").is_file()}   # HW-208: esp32p4-rev3
    check("and the probe of each of their chips, and of a class with its own probe",
          sorted(chips) == sorted({mksite.chip_of(name) for name in published_targets} | own_probes), chips)
    check("and its install page asks for every image, with no page per board", "--every-image --no-board-pages" in workflow)


def test_a_release_waits_for_the_whole_green_build():
    """CI-60: tools/release_publish.py's own checks pass, release-image.yml publishes nothing, and build.yml lets no push rest on an unproved commit."""
    if not (ROOT / ".github" / "workflows" / "release-image.yml").is_file():
        return   # the release workflows are not part of this repository
    workflow, build = ((ROOT / ".github" / "workflows" / name).read_text() for name in ("release-image.yml", "build.yml"))
    tried = subprocess.run([sys.executable, "-I", str(ROOT / "tools" / "release_publish.py"), "selftest"], capture_output=True, text=True)
    check("a release waits for the whole green build of its commit", tried.returncode == 0, (tried.stdout + tried.stderr)[-800:])
    check("and release-image.yml publishes none itself", "/releases" not in workflow and "contents: write" not in workflow)
    base = build.find('elif ! python3 -I tools/release_publish.py built "$published"; then')
    check("a push on main builds less only from a published commit whose build was green", 0 < base < build.find('--published-sha "$published"'))
    before = [line for line in build.splitlines() if "github.event.before" in line and "CLASSIFIED_FROM" not in line and " BASE_SHA:" not in line]
    check("and no check counts from the push before it, which may be red", not before and "|| (github.event_name != 'push' && github.sha) || '' }}" in build, before)
    check("every image takes the run's one build number", workflow.count("date -u +%s") == 1 and "PLUG_BUILD_NUMBER: ${{ needs.number.outputs.minutes }}" in workflow)
    names = re.search(r'JOURNEYS_JOB, JOURNEYS_STEP = "([^"]+)", "([^"]+)"', (ROOT / "tools" / "release_publish.py").read_text()).groups()
    check("the journeys job and step it reads are build.yml's", f'name: "{names[0]}"' in build and f"- name: {names[1]}\n" in build, names)


def part_paths(hidden, board_id):
    """Every part path the manifest of a board would write; none when it has no manifest."""
    manifest = hidden / f"install-{board_id}.json"
    m = json.loads(manifest.read_text()) if manifest.is_file() else {}
    return [p["path"] for x in m.get("builds", []) for p in x["parts"]]


def check_board_image(hidden):
    data = json.loads(re.search(r"window.FLEET = (\{.*?\});</script>", (hidden / "index.html").read_text()).group(1))
    paths = part_paths(hidden, "dis08070h")
    check("the 7.0 installs on its class image", "dis08070h" in data["installable"] and paths
          and all(p.startswith("firmware/panel-esp32s3-4mb/") for p in paths), paths)
    builds = json.loads((hidden / "install-dis08070h.json").read_text())["builds"]
    check("its build names its flash header and PSRAM modes (HW-94)",
          [(x.get("flashMb"), x.get("psram")) for x in builds] == [(4, ["oct"])], builds)
    paths = part_paths(hidden, "esp32-4848s040c")
    check("the 4848 keeps the chip's image",
          paths and all(p.startswith("firmware/panel-esp32s3/") for p in paths), paths)
    m = json.loads((hidden / "panel-manifest.json").read_text())
    check("the all-boards manifest names one ESP32-S3 build, the chip's",
          [x["chipFamily"] for x in m["builds"]] == ["ESP32-S3"] and not m["builds"][0].get("class"), m)
    check("panelFamilies counts the chip once", data["panelFamilies"].count("ESP32-S3") == 1,
          data["panelFamilies"])


def test_a_new_board_of_a_class_needs_no_rule():
    """HW-54: a board file's chip and flash size pick the class image; no target, flag or rule names the board."""
    part = [{"path": "firmware/x/panel.bin", "offset": 0}]
    chip_s3 = {"chipFamily": "ESP32-S3", "parts": part}
    classes = {"esp32s3-4mb": "ESP32-S3", "esp32c3-4mb": "ESP32-C3", "esp32-4mb": "ESP32"}
    builds = [chip_s3] + [{"chipFamily": f, "parts": part, "class": n} for n, f in classes.items()]
    for n, f in classes.items():
        b = {"id": "new-" + n, "name": "New", "mcu": {"chip": f, "flash_mb": "4"}}
        with tempfile.TemporaryDirectory() as t:
            out = mksite.board_manifests(b, builds, [], Path(t), "1")
            got = json.loads((Path(t) / out["manifest"]).read_text())["builds"] if out else []
            check(f"{f} 4 MB gets the class image and no other", [x.get("class") for x in got] == [n], got)
    sixteen = {"id": "new-16", "name": "New", "mcu": {"chip": "ESP32-S3", "flash_mb": 16}}
    with tempfile.TemporaryDirectory() as t:
        out = mksite.board_manifests(sixteen, builds, [], Path(t), "1")
        got = json.loads((Path(t) / out["manifest"]).read_text())["builds"]
        check("a 16 MB ESP32-S3 board keeps the chip's image", got == [chip_s3], got)
    check("the all-boards manifest names the chip's image, and a class for a chip with none",
          [x.get("class") for x in mksite.chip_builds(builds)] == [None, "esp32c3-4mb", "esp32-4mb"],
          mksite.chip_builds(builds))
    check("a 4 MB board file of a chip with no class waits, never the other flash size's image",
          mksite.pick_build({"mcu": {"chip": "ESP32-S2", "flash_mb": 4}}, builds) is None)


def test_only_a_board_needing_an_untried_driver_gets_the_experimental_image():
    """HW-274: the experimental images go to the boards whose drivers only they carry, and to no other board or list."""
    part = [{"path": "firmware/x/panel.bin", "offset": 0}]
    builds = [{"chipFamily": "ESP32-S3", "parts": part}, {"chipFamily": "ESP32-S3", "parts": part, "experimental": True},
              {"chipFamily": "ESP32-S3", "parts": part, "class": "esp32s3-4mb"},
              {"chipFamily": "ESP32-S3", "parts": part, "class": "esp32s3-4mb", "experimental": True},
              {"chipFamily": "ESP32-C3", "parts": part, "class": "esp32c3-4mb", "experimental": True}]
    proven, untried = {"mcu": {"chip": "ESP32-S3", "flash_mb": 16}}, {"mcu": {"chip": "ESP32-S3", "flash_mb": 16}, "experimental_drivers": ["SSD1677"]}
    check("a proven 16 MB board keeps the proven image", mksite.pick_build(proven, builds) == builds[0])
    check("a 16 MB board that needs an untried driver takes the experimental 16 MB image", mksite.pick_build(untried, builds) == builds[1])
    check("an 8 MB one takes the experimental 4 MB class",
          mksite.pick_build({**untried, "mcu": {"chip": "ESP32-S3", "flash_mb": 8}}, builds) == builds[3])
    check("a proven ESP32-C3 board is never handed the experimental image of its chip",
          mksite.pick_build({"mcu": {"chip": "ESP32-C3", "flash_mb": 4}}, builds) is None)
    check("the all-boards manifest names no experimental image", not any(x.get("experimental") for x in mksite.chip_builds(builds)))
    with tempfile.TemporaryDirectory() as temporary:
        for board, want in ((proven, False), (untried, True)):
            out = mksite.board_manifests({"id": "x", **board}, builds, [], Path(temporary), "1")
            classes = json.loads((Path(temporary) / out["manifest"]).read_text())["classes"]
            check(f"the flash-size choices of a {'board needing an untried driver' if want else 'proven board'} are only "
                  f"{'experimental' if want else 'proven'} images", classes and all(bool(x.get("experimental")) == want for x in classes), classes)
    facts = mksite.untried_facts(["SSD1677"])
    check("a driver named in experimental_drivers.yml carries its comparison count and what to look for in both languages",
          facts["comparedWith"] >= 0 and all(facts["lookFor"][language] for language in ("en", "de")))
    check("a board the cross-check expects to fail says so first, and another board of the driver does not",
          all(mksite.untried_facts(["SSD1677"], "m5stack_papermono")["unlikely"][language] for language in ("en", "de"))
          and not any(facts["unlikely"].values()))
    check("the drivers come from the support result's experimental nodes",
          mksite.experimental_drivers({"experimental": ["controller:SSD1677@spi"]}) == ["SSD1677"])
    import yaml
    rows = yaml.safe_load((ROOT / "components/board_io/experimental_drivers.yml").read_text())["drivers"]
    for row in rows:   # an expander node marks a board as a controller node does, and each row's own facts reach it
        name = row["names"][0]
        drivers = mksite.experimental_drivers({"experimental": [f"expander:{name}"]})
        check(f"a board needing the untried {name} takes the experimental image with that row's comparison count",
              drivers == [name] and mksite.pick_build({**untried, "experimental_drivers": drivers}, builds) == builds[1]
              and mksite.untried_facts(drivers)["comparedWith"] == row["compared_with"])


def test_an_experimental_image_has_its_own_update_entry():
    """HW-274: panel-ota-esp32s3-exp.bin is chips.esp32s3-exp, beside the proven S3 image, inside the panel's read."""
    with tempfile.TemporaryDirectory() as temporary:
        root = site(Path(temporary))
        (root / "firmware" / "panel-ota-esp32s3-exp.bin").write_bytes(app_image("0.1.0+expset.build"))
        result = run_mksite(root)
        check("an experimental update image is published", result.returncode == 0, result.stderr.strip()[-200:])
        body = (root / "cvsfl" / "firmware" / "firmware.json").read_text()
        manifest = json.loads(body)
        check("the proven S3 image stays the top level", [manifest[field] for field in ("url", "target")] == ["panel-ota-esp32s3.bin", "esp32s3"])
        check("the experimental image is its own entry, naming no table",
              manifest.get("chips") == {"esp32s3-exp": {"version": "0.1.0+expset.build", "url": "panel-ota-esp32s3-exp.bin"}}, str(manifest.get("chips")))
        check("it stays inside the panel's read", len(body) < 1024, str(len(body)))


def test_the_flash_a_board_has_decides_its_image():
    """HW-54: the largest image whose flash header fits; an unknown flash is 4 MB and says so; the 16 MB header needs a stated 16 MB."""
    part = [{"path": "firmware/x/panel.bin", "offset": 0}]
    builds = [{"chipFamily": family, "parts": part, **({"class": name} if name else {})} for family, name in
              (("ESP32-S3", None), ("ESP32-P4", None), ("ESP32-S3", "esp32s3-4mb"), ("ESP32-C3", "esp32c3-4mb"), ("ESP32", "esp32-4mb"))]

    def picked(chip, **mcu):
        build = mksite.pick_build({"mcu": {"chip": chip, **mcu}}, builds)
        return build and (build.get("class") or "chip")
    for chip, name in (("ESP32", "esp32-4mb"), ("ESP32-C3", "esp32c3-4mb"), ("ESP32-S3", "esp32s3-4mb")):
        check(f"{chip} with no stated flash gets the 4 MB image, not a larger one", picked(chip) == name, picked(chip))
    check("an 8 MB ESP32-S3 gets the 4 MB header, never the 16 MB one", picked("ESP32-S3", flash_mb=8) == "esp32s3-4mb")
    check("a 16 MB ESP32 gets the 4 MB class, the only image it has", picked("ESP32", flash_mb=16) == "esp32-4mb")
    check("a 16 MB and a 32 MB ESP32-S3 get the chip's 16 MB image", picked("ESP32-S3", flash_mb=16) == picked("ESP32-S3", flash_mb=32) == "chip")
    check("a P4 with 16 or 32 MB gets the chip's 16 MB-header image, one with no stated flash none",
          picked("ESP32-P4") is None and picked("ESP32-P4", flash_mb=16) == picked("ESP32-P4", flash_mb=32) == "chip")
    check("a flash that is not a number is no evidence", picked("ESP32-S3", flash_mb="unknown") == "esp32s3-4mb")
    for text, mb in (("ESP32-S3-WROOM-1-N16R8", 16), ("esp32_s3_wroom_1_n4r2", 4), ("ESP32-WROOM-32E-N8", 8), ("ESP32-PICO-D4", 4),
                     ("ESP32-D2WD", 2), ("ESP32-S3FH4R2", 4), ("ESP32-C3FN4", 4), ("m5stack_core_n8", None), ("ESP32-WROVER-E", None)):
        check(f"the part number {text} fixes {mb} MB of flash", mksite.part_flash_mb(text) == mb, mksite.part_flash_mb(text))
    named = {"mcu": {"chip": "ESP32-S3", "module": "ESP32-S3-WROOM-1-N16R8"}}
    check("a module part number is evidence when no flash is stated", mksite.flash_of(named) == (16, "part number ESP32-S3-WROOM-1-N16R8"))
    check("and a stated flash outranks it", mksite.flash_of({"mcu": {**named["mcu"], "flash_mb": 8, "flash_source": "corpus module.flash_mb"}})
          == (8, "corpus module.flash_mb"))
    check("a 2 MB package fits no image", picked("ESP32", module="ESP32-D2WD") is None)
    boards = {label: {"mcu": {"chip": "ESP32-S3", **mcu}} for label, mcu in (("unknown", {}), ("eight", {"flash_mb": 8}), ("sixteen", {"flash_mb": 16}))}
    notes = {label: mksite.flash_fields(board, mksite.pick_build(board, builds)) for label, board in boards.items()}
    check("an assumed flash says it was assumed", notes["unknown"]["flashSource"] == "assumed" and "not stated" in notes["unknown"]["flashNote"], notes)
    check("a larger flash than the image's says the rest is unused", "8 MB" in notes["eight"]["flashNote"] and "unused" in notes["eight"]["flashNote"], notes)
    check("a flash the image fits says nothing", "flashNote" not in notes["sixteen"], notes)
    chained = dict(builds[2], parts=part + [{"path": "firmware/x/chainload.bin", "offset": 0x2C0000}])
    moved = mksite.flash_fields({"mcu": {"chip": "ESP32-S3", "flash_mb": 4}}, chained).get("flashNote", "")
    check("a chain-loading image says an installed board moves its layout once (OTA-11)", "moves it, once" in moved, moved)
    with tempfile.TemporaryDirectory() as scratch:
        entry, _ = mksite.install_entry({"id": "x", "name": "X", "experimental": True, "mcu": {"chip": "ESP32-P4", "flash_mb": 8},
                                         "panel": {"interface": "spi", "controller": "ST7789", "width": 1, "height": 1, "unverified": True,
                                                   "sck": 1, "mosi": 2, "cs": 3, "dc": 4, "rst": 5, "backlight": 6}},
                                        builds, [], Path(scratch), "1", mksite.firmware_support())
    check("a board below every image of its chip is listed with the flash as the reason",
          entry["status"] == "unsupported" and entry["why"] == "This build has no panel image for ESP32-P4 with 8 MB flash.", entry)


def test_a_borrowed_init_is_offered_and_the_entry_says_so():
    """@req HW-162. A board the manifest calls borrowed is offered like a supported one and its entry says so; an unknown one is not offered."""
    part = [{"path": "firmware/x/panel.bin", "offset": 0}]
    builds = [{"chipFamily": "ESP32-S3", "parts": part}]
    board = {"id": "x", "name": "X", "experimental": True, "mcu": {"chip": "ESP32-S3", "flash_mb": 16},
             "panel": {"interface": "spi", "controller": "ST7789", "width": 1, "height": 1, "unverified": True,
                       "sck": 1, "mosi": 2, "cs": 3, "dc": 4, "rst": 5, "backlight": 6}}

    class Fixed:
        def __init__(self, verdict, borrowed):
            self.result = {"verdict": verdict, "borrowed": borrowed, "touch": "none stated", "blocked": []}

        def result_of(self, _board):
            return self.result
    with tempfile.TemporaryDirectory() as scratch:
        borrowed = mksite.install_entry(board, builds, [], Path(scratch), "1", Fixed("borrowed", ["controller:X@spi"]))[0]
        supported = mksite.install_entry(board, builds, [], Path(scratch), "1", Fixed("supported", []))[0]
        unknown = mksite.install_entry(board, builds, [], Path(scratch), "1", Fixed("unknown", ["controller:X@spi"]))[0]
    check("a borrowed board is offered and its entry says so", borrowed["status"] == "soon" and borrowed.get("borrowed") is True, borrowed)
    check("a supported board's entry says nothing of it", supported["status"] == "soon" and "borrowed" not in supported, supported)
    check("a board with a missing fact is not offered, borrowed or not", unknown["status"] == "unsupported" and "borrowed" not in unknown, unknown)


def test_a_new_install_knows_where_nvs_is():
    """WEB-24: each parts build names its own nvs partition, and a build that
    encrypts flash or NVS names why a plaintext NVS image is not offered."""
    with tempfile.TemporaryDirectory() as t:
        d = parts_dir(Path(t))
        check("the nvs slot is read from the published table",
              mksite.nvs_slot(d) == {"offset": NVS_OFF, "size": NVS_LEN}, mksite.nvs_slot(d))
        spec = json.loads((d / "flasher_args.json").read_text())
        spec["app"] = {"offset": "0x20000", "file": "panel.bin", "encrypted": "true"}
        (d / "flasher_args.json").write_text(json.dumps(spec))
        published = mksite.builds_for(Path(t) / "firmware", "panel")[0]
        check("each parts build publishes its partition table, which the page's update reads to keep NVS and storage",
              any(row["label"] == "nvs" and row["offset"] == NVS_OFF for row in published["table"]), published.get("table"))
        check("an encrypted build is refused", "encrypts its flash" in mksite.nvs_slot(d).get("refused", ""))
        spec["app"]["encrypted"] = "false"
        (d / "flasher_args.json").write_text(json.dumps(spec))
        tab = bytearray((d / "partition_table" / "partition-table.bin").read_bytes())
        n = len(mksite.partition_table(bytes(tab)))
        tab[n * 32:n * 32 + 32] = struct.pack("<HBBII16sI", 0x50AA, 0x01, 0x04, 0x630000, 0x1000,
                                               b"nvs_keys", 0)
        (d / "partition_table" / "partition-table.bin").write_bytes(bytes(tab))
        check("a build with an nvs_keys partition is refused",
              "encrypts NVS" in mksite.nvs_slot(d).get("refused", ""), mksite.nvs_slot(d))


class References(html.parser.HTMLParser):
    """The files a page's tags name (src, href, manifest) and its import map's targets."""

    def __init__(self):
        super().__init__()
        self.found, self.in_importmap = [], False

    def handle_starttag(self, tag, attrs):  # namecheck: ok HTMLParser names it
        named = dict(attrs)
        self.in_importmap = tag == "script" and named.get("type") == "importmap"
        self.found += [named[key] for key in ("src", "href", "manifest") if named.get(key)]

    def handle_data(self, data):
        if self.in_importmap:
            self.found += list(json.loads(data).get("imports", {}).values())
            self.in_importmap = False


def page_references(text):
    """Every reference a page makes to a file of the site: its tags and the modules it imports."""
    parser = References()
    parser.feed(text)
    found = parser.found + re.findall(r'from "(\./[^"]+)"', text)
    return [reference for reference in found if not reference.startswith(("http:", "https:", "data:", "#", "?lang=", "mailto:"))]


SCRIPTED_PAGES = ("cvsfl/index.html", "install/index.html")


def check_page_scripts(page, text):
    """@req SEC-34: no script from elsewhere, and a policy ahead of the first script that names every inline one."""
    foreign = sitecheck.foreign_scripts(page, text)
    check(f"{page} loads no script from another origin", not foreign, foreign)
    policy = re.search(r'<meta http-equiv="Content-Security-Policy" content="([^"]*)">', text)
    rules = dict(rule.strip().split(" ", 1) for rule in policy.group(1).split(";")) if policy else {}
    scripts = sitecheck.References()
    scripts.feed(text)
    allowed = rules.get("script-src", "")
    unnamed = [body[:60] for body in scripts.inline
               if "'sha256-" + base64.b64encode(hashlib.sha256(body.encode()).digest()).decode() + "'" not in allowed]
    check(f"{page}'s policy names its {len(scripts.inline)} inline scripts", scripts.inline and not unnamed, unnamed)
    check(f"{page}'s policy otherwise allows only the site", allowed.startswith("'self' ") and "unsafe" not in allowed
          and rules.get("object-src") == "'none'" and rules.get("base-uri") == "'none'", rules)
    check(f"{page}'s policy stands before its first script", policy and policy.start() < text.index("<script"))


def test_the_pages_run_only_the_sites_own_scripts():
    """@req SEC-34: third-party scripts are served from the site, and each page's policy names its inline scripts."""
    with tempfile.TemporaryDirectory() as scratch:
        hidden = published(Path(scratch))
        if not hidden:
            return
        for page in SCRIPTED_PAGES:
            check_page_scripts(page, (hidden.parent / page).read_text())
        for name, pin in mksite.THIRD_PARTY.items():
            for tree in (hidden, hidden.parent / "install"):
                served = tree / mksite.third_party(name)
                files = sorted(served.rglob("*.js"))
                check(f"{served.relative_to(hidden.parent)} holds the pinned files and their licence",
                      files and mksite.tree_digest(served, files) == pin["published_sha256"] and (served / "LICENSE").is_file())


def test_a_page_without_its_charset_line_is_not_published_without_policy():
    """@req SEC-34: the policy rides on the charset line, so a page with none or two is refused rather than published bare."""
    for page in ("<html><head><script>go()</script></head></html>", '<meta charset="utf-8"><meta charset="utf-8"><script>go()</script>'):
        try:
            mksite.with_script_policy(page)
            refused = False
        except SystemExit as refusal:
            refused = "script policy" in str(refusal)
        check(f"a page with {page.count('charset')} charset lines is refused", refused)
    policed = mksite.with_script_policy('<meta charset="utf-8"><script>go()</script>')
    check("a page with one charset line gets its policy right after it", policed.startswith('<meta charset="utf-8">\n<meta http-equiv="Content-Security-Policy"'), policed[:120])


def test_a_changed_third_party_file_is_not_published():
    """@req SEC-34: the cache is not trusted; a changed file stops the publish and names its package."""
    for name in mksite.THIRD_PARTY:
        with tempfile.TemporaryDirectory() as scratch:
            cached = fetchdep.source_dir(ROOT / "tools" / "deps" / f"{name}.json")
            copy = Path(scratch) / "cache" / cached.name
            shutil.copytree(cached, copy)
            pin = mksite.THIRD_PARTY[name]
            first = sorted((copy / pin["publishes"]).glob(pin["files"]))[0]
            first.write_bytes(first.read_bytes() + b"\n")
            before = os.environ.get("FETCHDEP_CACHE")
            os.environ["FETCHDEP_CACHE"] = str(copy.parent)
            try:
                for other in mksite.THIRD_PARTY:
                    if other != name:
                        fetchdep.source_dir(ROOT / "tools" / "deps" / f"{other}.json")
                ran = run_mksite(site(Path(scratch) / "site"))
            finally:
                if before is None:
                    del os.environ["FETCHDEP_CACHE"]
                else:
                    os.environ["FETCHDEP_CACHE"] = before
            check(f"a changed {name} is not published", ran.returncode != 0 and name in ran.stderr and "the pin says" in ran.stderr,
                  ran.stderr.strip()[-200:])


def test_every_reference_in_the_published_pages_resolves():
    """No dead page or link: each file a page or a manifest names is in the tree, and the public install tree names only its own."""
    with tempfile.TemporaryDirectory() as scratch:
        hidden = published(Path(scratch))
        if not hidden:
            return
        root = hidden.parent
        missing = []
        for page in ("index.html", *SCRIPTED_PAGES):
            for reference in page_references((root / page).read_text()):
                target = (root / page).parent / urllib.parse.urlsplit(reference).path
                if not target.resolve().is_relative_to(root.resolve()) or not target.is_file():
                    missing.append(f"{page} -> {reference}")
        check("every page's script, stylesheet, link and module resolves to a file", not missing, missing[:5])
        lost = []
        for manifest in sorted(root.glob("*/*manifest*.json")) + sorted(root.glob("*/install-*.json")):
            for build in json.loads(manifest.read_text())["builds"]:
                lost += [f"{manifest.relative_to(root)} -> {part['path']}" for part in build["parts"]
                         if not (manifest.parent / part["path"]).is_file()]
        check("every part of every manifest is published beside it", not lost, lost[:5])
        public = [path.relative_to(root).as_posix() for path in (root / "install").rglob("*.html")]
        check("the public tree never names the unlisted slug", not any("cvsfl" in (root / name).read_text() for name in public), public)


def test_a_rerun_prunes_leftovers_and_unneeded_merged_images_are_not_published():
    """Stale generated files go; a merged panel image goes unless a board file names it; the OTA image and probes stay."""
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        parts_dir(root, name="panel-esp32-4mb", files={"0x1000": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin",
                                                          "0xf000": "ota_data_initial.bin", "0x20000": "panel.bin"})
        site(root)
        (root / "firmware" / "panel-esp32-4mb.bin").write_bytes(app_image())
        stale = [root / "cvsfl" / "install-gone-board.json", root / "cvsfl" / "panel-dev-manifest.json",
                 root / "install" / "old" / "part.bin", root / "cvsfl" / "board-import" / "src" / "gone.js"]
        for path in stale:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("{}")
        ran = run_mksite(root)
        check("mksite.py ran over a tree with leftovers", ran.returncode == 0, ran.stderr.strip()[-200:])
        hidden = root / "cvsfl"
        check("the leftovers of an earlier run are gone", not any(path.exists() for path in stale), [path.name for path in stale if path.exists()])
        check("and the manifests it writes are there", (hidden / "panel-manifest.json").is_file() and (root / "install" / "index.html").is_file())
        check("a merged image beside its parts is not published", not (hidden / "firmware" / "panel-esp32s3.bin").exists())
        check("one a board file names (esptool write_flash 0x0 ...) is", (hidden / "firmware" / "panel-esp32-4mb.bin").is_file())
        check("the OTA image and the probes stay", (hidden / "firmware" / "panel-ota-esp32s3.bin").is_file()
              and (hidden / "firmware" / "probe-esp32.bin").is_file())


def board_pages_site(out):
    """(listed entries, page text by id, the index, the expired page, the count written, every setup line) for WEB-38's tests."""
    import boardpages
    boards = [board for board in map(mksite.read_board, sorted((ROOT / "boards").glob("*.yml"))) if board.get("id")]
    experimental, left_out = experimental_boards.install_inputs(mksite.read_board_text, mksite.firmware_support())
    catalogue = experimental_boards.catalogue(mksite.firmware_support())
    lines = [item["setup"] for item in catalogue["boards"] if item.get("setup")] + [line for line in map(mksite.board_setup, boards) if line]
    entries, _ = mksite.install_boards(boards, experimental, left_out, [], [], out / "hidden", "1", mksite.firmware_support())
    for entry in entries[:3]:
        entry["status"] = "ready"   # without a firmware fixture nothing is installable; three are, to see the install link
    count = boardpages.write(out, entries, boards + experimental, "https://api.example")
    pages = {entry["id"]: (out / "boards" / entry["id"] / "index.html").read_text() for entry in entries}
    return entries, pages, (out / "boards" / "index.html").read_text(), (out / "support" / "expired" / "index.html").read_text(), count, lines


def test_every_listed_board_has_a_public_page():
    """WEB-38: a page per board the install page lists, indexed and linked, the install link with the board chosen; the expired support page."""
    with tempfile.TemporaryDirectory() as scratch:
        entries, pages, index, expired, count, _ = board_pages_site(Path(scratch))
        listed = json.loads((Path(scratch) / "boards" / "index.json").read_text())
    check("a page per listed board, and the index lists exactly them", count == len(entries) > 300 and listed == sorted(pages), count)
    check("the index links every page", all(f'href="{board}/"' in index for board in pages))
    first = entries[0]["id"]
    check("an installable board links the install page with it chosen", f'href="../../install/?board={first}"' in pages[first])
    check("board pages are indexed, the expired support page is not", 'content="index,follow"' in pages[first] and 'content="noindex,nofollow"' in expired)
    check("robots allows the board pages and nothing else", mksite.ROBOTS == "User-agent: *\nAllow: /boards/\nDisallow: /\n")


def test_no_board_page_carries_a_pin():
    """WEB-38, bulk-copy rule: no setup line, pin or pin number on any board page; a corpus source keeps its licence."""
    with tempfile.TemporaryDirectory() as scratch:
        _, pages, _, _, _, lines = board_pages_site(Path(scratch))
    leaks = [board for board, text in pages.items() if re.search(r"sig=|tsda=|bl_low=|GPIO ?\d", text) or any(line in text for line in lines)]
    check("no setup line, pin or pin number on any page", not leaks, leaks[:5])
    source = pages["cyd_2432s028r_2usb"]
    check("a corpus source names its repository, commit and licence", "licence: MIT" in source and "0564a140c76d" in source)


# @req WEB-92
def test_the_page_embeds_only_board_names():
    """WEB-92: the library the page embeds has names and makers, no fingerprint sample and no attribute; a sample or an attribute put back fails."""
    whole = mksite.board_library()
    page = mksite.page_library(whole)
    size = lambda value: len(json.dumps(value, separators=(",", ":")))  # noqa: E731
    check("no sample and no attribute", page["boards"] == {} and all(set(entry) <= {"id", "vendor", "name", "sku"} for entry in page["catalogue"]))
    by_id = {entry["id"]: entry for entry in page["catalogue"]}
    check("every name, maker and sku the library gives a board is still there", all(by_id[entry["id"]].get(key) == entry[key]
          for entry in whole["catalogue"] for key in ("vendor", "name", "sku") if entry.get(key)) and page["version"] == whole["version"])
    check("under 40 % of the library's bytes", size(page) < 0.4 * size(whole), (size(page), size(whole)))
    leaky = {**whole, "catalogue": [{**entry, "attrs": {"touch": True}} for entry in whole["catalogue"]]}
    check("an attribute in the source does not reach the page", "attrs" not in json.dumps(mksite.page_library(leaky)))


def table_image(rows):
    """A partition table image from (label, type, subtype, offset, size) rows, as gen_esp32part.py lays them out."""
    return b"".join(b"\xaa\x50" + bytes([kind, subtype]) + struct.pack("<II", offset, size)
                    + label.encode().ljust(16, b"\0") + b"\0" * 4 for label, kind, subtype, offset, size in rows) + b"\xff" * 32


CHAIN_TABLE = [("nvs", 1, 2, 0x9000, 0x6000), ("phy_init", 1, 1, 0xF000, 0x1000), ("app", 0, 0x10, 0x10000, 0x2B0000),
               ("loader", 0, 0x11, 0x2C0000, 0xF0000), ("otadata", 1, 0, 0x3B0000, 0x2000),
               ("storage", 1, 0x82, 0x3B2000, 0x4E000)]   # panel/partitions.chain-4mb.csv


def first_flash_of(hidden, size):
    builds = json.loads((hidden / "first-manifest.json").read_text())["builds"]
    return next((build for build in builds if build["chipFamily"] == "ESP32-S3" and build["flash"] == size), None)


def chain_first_flash(root, panel, bootloader_offset, probe):
    """Publish a 4 MB panel on the chain table (its bootloader at the chip's offset) and the chip's probe; (the hidden dir, its first-flash builds)."""
    chain = parts_dir(root, name=panel, files={bootloader_offset: "bootloader/bootloader.bin",
                      "0x8000": "partition_table/partition-table.bin", "0x3b0000": "ota_data_initial.bin",
                      "0x10000": "panel.bin"})
    boot = bytearray(bootloader_image())
    boot[3] = 0x2F                                       # 4 MB header
    (chain / "bootloader" / "bootloader.bin").write_bytes(boot)
    (chain / "partition_table" / "partition-table.bin").write_bytes(table_image(CHAIN_TABLE))
    (root / "firmware" / probe).write_bytes(app_image(project="probe"))
    result = run_mksite(root)
    check("mksite.py ran", result.returncode == 0, result.stderr.strip()[-300:])
    hidden = root / "cvsfl"
    return hidden, json.loads((hidden / "first-manifest.json").read_text())["builds"] if result.returncode == 0 else []


def test_the_first_flash_follows_the_flash_size():
    """WEB-39: one build per flash size a panel serves, the probe in ota_1 and otadata selecting it; nvs is kept."""
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        site(root)
        hidden, builds = chain_first_flash(root, "panel-esp32s3-4mb", "0x0", "probe-esp32s3.bin")
        check("ESP32-S3 has a first flash for 4, 8 and 16 MB; the ESP32-C3 has no panel, so none",
              sorted((build["chipFamily"], build["flash"]) for build in builds) == [("ESP32-S3", 4), ("ESP32-S3", 8), ("ESP32-S3", 16)],
              [(build["chipFamily"], build["flash"]) for build in builds])
        check("each says the PSRAM its image is for (HW-94)", all(build["psram"] == ["oct"] for build in builds), builds)
        if len(builds) != 3:
            return
        probe = (hidden / "firmware" / "probe-esp32s3.bin").read_bytes()
        for size, ota_1, otadata, bootloader in ((4, 0x2C0000, 0x3B0000, "firmware/panel-esp32s3-4mb/bootloader/bootloader.bin"),
                                                 (8, 0x320000, OTA_OFF, "firmware/first-esp32s3/bootloader-8mb.bin"),
                                                 (16, 0x320000, OTA_OFF, "firmware/panel-esp32s3/bootloader/bootloader.bin")):
            build = first_flash_of(hidden, size)
            flash = apply_parts(board_in_the_field(), hidden, build)
            check(f"{size} MB: the probe is in ota_1 at {ota_1:#x}", bytes(flash[ota_1:ota_1 + 32]) == probe[:32])
            entry = bytes(flash[otadata:otadata + 32])
            check(f"{size} MB: otadata boots ota_1",
                  entry[:4] == (2).to_bytes(4, "little") and entry[28:] == (zlib.crc32(entry[:4], 0xFFFFFFFF) & 0xFFFFFFFF).to_bytes(4, "little"))
            check(f"{size} MB: nvs is kept", nvs_of(flash) == (DATA / "nvs-fixture.bin").read_bytes())
            written = [part["path"] for part in build["parts"] if part["offset"] == 0][0]
            check(f"{size} MB: the bootloader is {bootloader}, its header {size} MB", written == bootloader
                  and (hidden / written).read_bytes()[3] >> 4 == mksite.firstflash.HEADER_SIZES.index(size), written)
            check(f"{size} MB: the panel's blank otadata is not written", not any(
                part["path"].endswith("ota_data_initial.bin") for part in build["parts"]))


def test_the_classic_esp32_4mb_class_has_a_first_flash():
    """HW-101: the class's chain-table panel and the ESP32 probe make one 4 MB build, the probe in the loader slot, nvs kept."""
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        site(root)
        hidden, builds = chain_first_flash(root, "panel-esp32-4mb", "0x1000", "probe-esp32.bin")
        check("the ESP32 has one first flash, for 4 MB", [(build["chipFamily"], build["flash"]) for build in builds] == [("ESP32", 4)], builds)
        if len(builds) != 1:
            return
        flash = apply_parts(board_in_the_field(), hidden, builds[0])
        probe = (hidden / "firmware" / "probe-esp32.bin").read_bytes()
        check("the probe is in the loader slot at 0x2c0000", bytes(flash[0x2C0000:0x2C0020]) == probe[:32])
        entry = bytes(flash[0x3B0000:0x3B0020])
        check("otadata boots the loader slot", entry[:4] == (2).to_bytes(4, "little"))
        check("the panel is in app at 0x10000 and nvs is kept", [part["offset"] for part in builds[0]["parts"]] == [0x1000, 0x8000, 0x10000, 0x2C0000, 0x3B0000]
              and nvs_of(flash) == (DATA / "nvs-fixture.bin").read_bytes(), [part["offset"] for part in builds[0]["parts"]])


TABLE_KINDS = {"app": 0x00, "data": 0x01}
TABLE_SUBTYPES = {"nvs": 0x02, "ota": 0x00, "phy": 0x01, "ota_0": 0x10, "ota_1": 0x11, "spiffs": 0x82}


def csv_rows(name):
    """(label, type, subtype, offset, size) of a panel/ partition table file, as the build's table image carries them."""
    rows = []
    for line in (ROOT / "panel" / name).read_text().splitlines():
        fields = [field.strip() for field in line.split("#")[0].split(",")]
        if len(fields) >= 5 and fields[0]:
            rows.append((fields[0], TABLE_KINDS[fields[1]], TABLE_SUBTYPES[fields[2]], int(fields[3], 0), int(fields[4], 0)))
    return rows


# @req OTA-1
def test_the_esp32p4_has_its_own_table():
    """OTA-1: the P4's two slots are 6 MB inside its 16 MB window; nvs, otadata and phy_init stay where the S3's are, so settings
    survive; targets.json holds the slot the table has; the P4 build selects the file and the S3's choice is untouched."""
    table, esp32s3_table = {row[0]: row for row in csv_rows("partitions.esp32p4.csv")}, {row[0]: row for row in csv_rows("partitions.csv")}
    check("the same nvs, otadata and phy_init as the S3's: a move to this table keeps settings",
          all(table[label] == esp32s3_table[label] for label in ("nvs", "otadata", "phy_init")))
    slots = [table["ota_0"], table["ota_1"]]
    check("two app slots of 0x600000 at 0x20000 and 0x620000, 64 KiB aligned", [(row[3], row[4]) for row in slots] == [(0x20000, 0x600000), (0x620000, 0x600000)]
          and all(row[3] % 0x10000 == 0 for row in slots), str(slots))
    check("storage is the 1 MiB spiffs partition after them", table["storage"] == ("storage", 1, 0x82, 0xC20000, 0x100000), str(table["storage"]))
    ordered = sorted(table.values(), key=lambda row: row[3])
    check("no two partitions overlap and the table ends inside the 24-bit 16 MB window",
          all(before[3] + before[4] <= after[3] for before, after in zip(ordered, ordered[1:])) and ordered[-1][3] + ordered[-1][4] == 0xD20000 <= 0x1000000)
    targets = json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"]
    check("targets.json holds each chip's slot as its table has it",
          targets["esp32p4"]["app_slot_bytes"] == table["ota_0"][4] and targets["esp32s3"]["app_slot_bytes"] == esp32s3_table["ota_0"][4] == 0x300000,
          (targets["esp32p4"]["app_slot_bytes"], targets["esp32s3"]["app_slot_bytes"]))
    check("the P4's build selects its file, and every other chip's stays partitions.csv",
          'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions.esp32p4.csv"' in (ROOT / "panel" / "sdkconfig.defaults.esp32p4").read_text().splitlines()
          and 'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions.csv"' in (ROOT / "panel" / "sdkconfig.defaults").read_text().splitlines())
    check("targets.json names the table a manifest carries for the P4, and the firmware says the same word",
          targets["esp32p4"]["table"] == "esp32p4" and "table" not in targets["esp32s3"]
          and f'return "{targets["esp32p4"]["table"]}";' in (ROOT / "panel" / "main" / "panel_ota.c").read_text())


# @req OTA-1
def test_the_esp32p4_first_flash_follows_its_own_table():
    """OTA-1, WEB-39: the P4's first flash is offered for 16 MB only (its table ends at 13.1 MB), the probe in ota_1 at 0x620000,
    otadata selecting it, nvs kept and storage untouched; a P4 board of 8 MB gets no combined flash."""
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        site(root)
        panel = parts_dir(root, name="panel-esp32p4", files={"0x2000": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin",
                                                             "0xf000": "ota_data_initial.bin", "0x20000": "panel.bin"})
        (panel / "partition_table" / "partition-table.bin").write_bytes(table_image(csv_rows("partitions.esp32p4.csv")))
        (root / "firmware" / "probe-esp32p4.bin").write_bytes(app_image(project="probe"))
        result = run_mksite(root)
        check("mksite.py ran", result.returncode == 0, result.stderr.strip()[-300:])
        if result.returncode != 0:
            return
        hidden = root / "cvsfl"
        builds = [build for build in json.loads((hidden / "first-manifest.json").read_text())["builds"] if build["chipFamily"] == "ESP32-P4"]
        check("the P4 has one first flash, for 16 MB, where the S3's table also served 8", [build["flash"] for build in builds] == [16], builds)
        if len(builds) != 1:
            return
        flash = bytearray(b"\xff" * 0x1000000)
        flash[NVS_OFF:NVS_OFF + NVS_LEN] = (DATA / "nvs-fixture.bin").read_bytes()
        flash[OTA_OFF:OTA_OFF + 32] = ota_data_entry(0)
        flash = apply_parts(flash, hidden, builds[0])
        probe = (hidden / "firmware" / "probe-esp32p4.bin").read_bytes()
        check("the probe is in ota_1 at 0x620000", bytes(flash[0x620000:0x620020]) == probe[:32])
        check("otadata boots ota_1", booted_slot(flash) == 1)
        check("the parts are the bootloader at 0x2000, the table, otadata, the panel at 0x20000 and the probe",
              sorted(part["offset"] for part in builds[0]["parts"]) == [0x2000, 0x8000, 0xF000, 0x20000, 0x620000], builds[0]["parts"])
        check("the bootloader keeps its 16 MB header and nvs is kept",
              (hidden / "firmware" / "panel-esp32p4" / "bootloader" / "bootloader.bin").read_bytes()[3] >> 4 == mksite.firstflash.HEADER_SIZES.index(16)
              and nvs_of(flash) == (DATA / "nvs-fixture.bin").read_bytes())
        check("no part reaches into storage at 0xC20000", all(part["offset"] + part["bytes"] <= 0xC20000 for part in builds[0]["parts"]))
        check("the build is for the manifest's table: the page compares a board's own table with it (WEB-4)",
              {row["label"]: (row["offset"], row["size"]) for row in builds[0]["table"]}["ota_1"] == (0x620000, 0x600000))
        try:
            mksite.firstflash.compose(hidden / "firmware" / "panel-esp32p4", probe, 8)
            refused = False
        except mksite.firstflash.Refused as why:
            refused = "serves [16]" in str(why)
        check("a first flash composed for an 8 MB board is refused, naming the 16 MB it serves", refused)


def test_a_patched_header_keeps_its_digest():
    """WEB-39: a bootloader with an appended sha256 gets one that matches its new header."""
    image = bytearray(bootloader_image(pad=32))          # the header and one empty segment
    image[23] = 1
    image += bytes((len(image) + 1 + 15) // 16 * 16 - len(image))
    image += hashlib.sha256(bytes(image)).digest()
    patched = mksite.firstflash.with_header(bytes(image), 8)
    check("the header says 8 MB and the digest covers it", patched[3] >> 4 == 3
          and patched[-32:] == hashlib.sha256(patched[:-32]).digest() and patched[:3] == bytes(image[:3]))


def test_a_marketed_size_changes_no_setup_line():
    """HW-109: diagonal_marketed labels the picker; the setup line's sizes come from the millimetres or diagonal_inch."""
    import copy
    labelled = 0
    for board in experimental_boards.install_inputs(mksite.read_board_text, mksite.firmware_support())[0]:
        bare = copy.deepcopy(board)
        for holder in (bare, bare.get("panel") or {}):
            for key in [key for key in holder if key.startswith("diagonal_marketed")]:
                del holder[key]
        labelled += board != bare
        if mksite.board_setup(board, unverified_ok=True) != mksite.board_setup(bare, unverified_ok=True):
            check(f"{board['id']}: the diagonal labels leave its setup line alone", False)
    check("some boards carry the label, and none changes its line", labelled > 20, labelled)



def test_the_three_modules_import_one_way():
    """boardsite <- imagefacts <- mksite: board reading imports no image or page code, image facts no page code, so each can
    move to where it belongs (R56). A tool that imports one of the upper ones counts as that one."""
    import ast
    upper = {"boardsite": {"imagefacts", "mksite", "hwsupport", "experimental_boards", "boardpages"},
             "imagefacts": {"mksite", "hwsupport", "experimental_boards", "boardpages"}}
    for name, banned in upper.items():
        tree = ast.parse((Path(__file__).resolve().parent / f"{name}.py").read_text())
        imported = {a.name.split(".")[0] for n in ast.walk(tree) if isinstance(n, ast.Import) for a in n.names}
        imported |= {n.module.split(".")[0] for n in ast.walk(tree) if isinstance(n, ast.ImportFrom) and n.module}
        check(f"{name}.py imports nothing above it", not imported & banned, sorted(imported & banned))


def main():
    share = tempfile.TemporaryDirectory()   # the tree-only half of each mksite.py run, made once (derived_cache.shared, CI-42)
    os.environ.setdefault("TREE_SHARE", share.name)
    os.environ.pop(mksite.SIGNING_KEY_VARIABLE, None)   # a lab's own key would sign every fixture; the tests that sign bring a throwaway one
    for test in (test_the_install_site_offers_every_published_image, test_a_release_waits_for_the_whole_green_build, test_the_page_embeds_only_board_names, test_the_picker_preselects_what_the_firmware_parses,
               test_the_tab5_line_is_the_one_the_cut_short_test_uses,
               test_an_unturned_glass_shown_turned_sends_its_shown_rotation,
               test_the_first_flash_follows_the_flash_size, test_the_classic_esp32_4mb_class_has_a_first_flash,
               test_the_esp32p4_has_its_own_table, test_the_esp32p4_first_flash_follows_its_own_table,
               test_a_patched_header_keeps_its_digest,
               test_a_class_gets_its_own_image, test_a_revision_class_has_its_own_probe,
               test_a_new_board_of_a_class_needs_no_rule,
               test_the_flash_a_board_has_decides_its_image, test_a_borrowed_init_is_offered_and_the_entry_says_so,
               test_an_epaper_line_carries_busy,
               test_every_catalogue_line_comes_from_the_composer,
               test_no_catalogue_line_states_a_missing_touch_bus,
               test_a_board_the_composer_refuses_has_no_line,
               test_a_new_install_knows_where_nvs_is,
               test_partition_table_matches_the_layout,
               test_dev_channel_gets_its_own_manifest,
               test_each_key_gets_its_own_image,
               test_a_manifest_is_signed_before_any_panel_reads_it,
               test_panel_is_published_as_parts,
               test_the_version_carries_the_build,
               test_the_old_shape_destroys_what_the_new_one_keeps,
               test_a_blank_board_still_comes_up,
               test_a_flash_that_would_erase_nvs_is_refused,
               test_a_flash_that_skips_otadata_is_refused,
               test_a_missing_part_is_refused,
               test_two_chips_ota_images_share_one_manifest,
               test_an_experimental_image_has_its_own_update_entry, test_only_a_board_needing_an_untried_driver_gets_the_experimental_image,
               test_an_update_image_without_a_build_number_is_not_published,
               test_a_board_install_keeps_nvs_and_names_one_chip,
               test_the_install_page_keeps_pins_out,
               test_no_published_page_takes_its_service_from_its_address, test_a_stand_in_board_service_is_not_published,
               test_a_served_store_channel_comes_forward,
               test_the_listing_never_drops_a_board, test_the_page_offers_what_the_manifest_calls_supported,
               test_every_listed_board_has_a_public_page,
               test_no_board_page_carries_a_pin,
               test_the_packages_are_inlined_unchanged,
               test_no_board_is_compiled_in,
        test_a_turned_board_line_carries_its_mounting,
               test_a_rerun_prunes_leftovers_and_unneeded_merged_images_are_not_published,
               test_every_reference_in_the_published_pages_resolves, test_the_probe_images_name_their_released_builds,
               test_the_pages_run_only_the_sites_own_scripts, test_a_page_without_its_charset_line_is_not_published_without_policy,
               test_a_changed_third_party_file_is_not_published,
               test_a_marketed_size_changes_no_setup_line, test_a_diagonal_stated_in_inch_reaches_the_line,
               test_a_round_board_is_as_dense_as_width_over_diameter, test_the_three_modules_import_one_way):
        print(f"{test.__name__}:")
        test()
    print()
    if failures:
        print(f"FAILED: {len(failures)}")
        for f in failures:
            print(f"  {f}")
        return 1
    print("ok — the flash writes four spans and nvs is not one of them")
    return 0


if __name__ == "__main__":
    sys.exit(main())
