#!/usr/bin/env python3
# @req PLG-1
# @req PLG-4
# @req PLG-5
"""
plugc — compose a plugin set into a firmware image.

There is no dynamic linker on an ESP32 and this project is not going to grow
one. A panel that gains a plugin gains a new firmware: the set is resolved
here, on a build machine, into an ordinary list of IDF components, and the
device receives the result down the OTA path panel/ already has. "Downloading
a plugin" is "receiving a new image", and the plugin set identifier travels in
the app version string so the hourly manifest check in panel/ compares
sets with the comparison it already does.

That moves every interesting failure to the left. A plugin asking for a
capability nothing provides, or for a version of one that is not in the tree,
fails a build. It never reaches a device, so there is no half-loaded state to
recover from and no recovery path to write.

Resolution is deliberately dull. Capabilities are named and versioned; a plugin
names the ones it needs with a range; a provider is either a component compiled
into the base firmware (plugin/caps/) or another plugin that publishes one
(plugin/plugins/*/plugin.json "provides"). Both are looked up the same way,
because a second integration mechanism is how this rots.

    plugc list
    plugc resolve sonos-remote dlna-renderer
    plugc build   sonos-remote dlna-renderer --name pair
    plugc measure
    plugc ram     launcher mqtt-link --baseline launcher

Two board tiers, and a build says which one it is for. PANEL_PSRAM=1 or 0 in
the environment overrides the default, which is the target's own psram_bytes
in targets.json; on, panel/sdkconfig.psram is appended to the build's
SDKCONFIG_DEFAULTS and carries every PSRAM-dependent Kconfig choice in the
tree, and off, that file is not read at all. Asking for it on a target that
states no PSRAM is refused rather than half-applied. Every build prints the
tier it composed and the fragments it was handed. @req HW-18

    PANEL_PSRAM=0 plugc --target esp32s3 build launcher --name nopsram
    PANEL_PSRAM=quad plugc --target esp32s3 build launcher --name bench   # QEMU's quad part; every s3 QEMU bench
    plugc --target esp32s3-4mb-quad build launcher --name ship   # a class whose psram_fragments set quad PSRAM (HW-94)

PANEL_COLOR_DEPTH=24 or 32 appends panel/sdkconfig.depth<N>, an image whose LVGL draws RGB888 or XRGB8888; no shipped image is built so
(CI links one at 24 bits to keep it buildable, CAP-11), so use a set name of its own. @req CAP-11

    PANEL_COLOR_DEPTH=24 plugc --target esp32s3-4mb build launcher lumilang-remote mqtt-link --name rgb888

PANEL_LVGL_PROFILE=<name> appends panel/sdkconfig.lvgl-<name>, a list of LVGL capability flags turned off (panel/BUILD-FLAGS.md): `default`
(or unset) turns none off, `size-floor` is the smallest working LVGL. @req UI-180

    PANEL_LVGL_PROFILE=size-floor plugc --target esp32c3-4mb build launcher lumilang-remote mqtt-link --name size-floor

PANEL_DEBUG_LOGS=1 appends panel/sdkconfig.debug to an emulator build: every log level compiled in. No shipped image is built so. @req SEC-60

    PANEL_DEBUG_LOGS=1 plugc --target esp32c3 build launcher mqtt-link --name debug-logs

PANEL_OTA_KEY, a PEM (RSA-3072) in the environment, signs the image: the build
appends panel/sdkconfig.signed, so the image refuses any update its key did not
sign, and panel.bin is signed before the flash image is merged. CI builds and
labs pass the dev key; only CI's publishing job holds the release key and signs
the release copies (tools/release_sign.py). esp32 builds stay unsigned. @req DEV-14 @req CI-58
The same build embeds that key's public half, so the image verifies store rows signed by it and no other (PLG-108),
unless PANEL_OTA_VERIFY_KEY names a PEM public key to embed instead: CI names panel/ota_release.pub.
A lab build signed with the dev manifest's dev key embeds that manifest's signer instead, read from its release
image and checked against its signature, so the image confirms on a dev board (PANEL_OTA_MANIFEST names another). @req DEV-58
PANEL_OTA_DEV_KEY as well writes panel-dev.bin, the same bytes signed with it:
a board trusts one key, so each channel gets its own image. @req OTA-2

A capability that costs a chip internal RAM at link time names it (capability.json `internal_dram`: cap_ble on
esp32, the Bluetooth controller's reservation included); a set composing it is refused before it compiles when the
target's held static DRAM (benchmarks/image-budget.json) plus that cost leaves less than PLG-73's floor. @req PLG-109

JSON manifests rather than YAML: this repo already validates lumilang documents
with jsonschema in CI and reqtrace hand-parses requirements.yml specifically to
avoid a parser dependency. One less thing to install in every environment.
"""

import argparse
import ast
import datetime
import functools
import hashlib
import json
import os
import re
import shlex
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools" / "lumilangpack"))
import fetchdep                                              # noqa: E402
import packdocument                                          # noqa: E402


def cmake_text(d, pid):
    """A component's CMakeLists.txt with its fetchdep() pins resolved."""
    try:
        return fetchdep.expand_pins((Path(d) / "CMakeLists.txt").read_text(), d)
    except fetchdep.FetchError as e:
        raise Refused(f"{pid}: {e}") from None

ROOT = Path(__file__).resolve().parent.parent
CAPS = ROOT / "plugin" / "caps"
PLUGINS = ROOT / "plugin" / "plugins"
LUMILANGPACK = ROOT / "tools" / "lumilangpack"   # the bundle writer a python app ships through (PLG-126)
# panel/ is the application a composed set is built into. Until dc3b0cdd there
# was a second one with a second main, which existed only because panel/ had
# no plugin runtime; the two became one project then, and the remains of the
# other were deleted on 2026-09-04. The name HOST is kept because the thing
# being composed is the panel.
HOST = ROOT / "panel"
SETS = HOST / "sets"
TARGETS = ROOT / "plugin" / "targets.json"
COSTS = ROOT / "plugin" / "costs.json"
FLASHABLE = ROOT / "plugin" / "flashable.json"
BUDGET = ROOT / "benchmarks" / "image-budget.json"

DEFAULT_TARGET = "esp32c3"


def targets():
    return json.loads(TARGETS.read_text())["targets"]


def target_name(name):
    """The class target a per-board name stands for (`aliases` in targets.json); any other name as given. @req HW-54"""
    return json.loads(TARGETS.read_text()).get("aliases", {}).get(name, name)


def target(name):
    ts = targets()
    name = target_name(name)
    if name not in ts:
        raise Refused(f"no such target: {name}\n  known: {', '.join(sorted(ts))}")
    return ts[name]


class Refused(Exception):
    """A set that cannot be built. Carries the reason a person needs."""


# --------------------------------------------------------------------------
# versions
# --------------------------------------------------------------------------

def parse(v):
    m = re.match(r"^(\d+)\.(\d+)\.(\d+)$", v.strip())
    if not m:
        raise ValueError(f"not a version: {v!r}")
    return tuple(int(x) for x in m.groups())


def satisfies(version, spec):
    """Does `version` fall inside range `spec`?

    Caret is the interesting one and it is not "same major". Below 1.0.0 a
    minor bump is a breaking change by convention, and treating ^0.2.0 as
    "anything below 1.0" is how a pre-1.0 library silently breaks every
    consumer that pinned it politely.
    """
    v = parse(version)
    spec = spec.strip()
    if spec in ("*", ""):
        return True
    if spec.startswith("^"):
        lo = parse(pad(spec[1:]))
        if lo[0] > 0:
            hi = (lo[0] + 1, 0, 0)
        elif lo[1] > 0:
            hi = (0, lo[1] + 1, 0)
        else:
            hi = (0, 0, lo[2] + 1)
        return lo <= v < hi
    if spec.startswith("~"):
        lo = parse(pad(spec[1:]))
        return lo <= v < (lo[0], lo[1] + 1, 0)
    if spec.startswith(">="):
        return v >= parse(pad(spec[2:]))
    return v == parse(pad(spec))


def pad(s):
    """`^1.2` means `^1.2.0`. People write the short form and mean the long."""
    parts = s.strip().split(".")
    while len(parts) < 3:
        parts.append("0")
    return ".".join(parts)


# --------------------------------------------------------------------------
# the tree
# --------------------------------------------------------------------------

def load():
    """Every capability and every plugin, and the one index that joins them.

    A firmware capability and a capability published by a library plugin land
    in the same index with the same fields. That is the single mechanism the
    architecture rests on: a consumer cannot tell, and must not be able to
    tell, whether what it asked for came from the base image or from another
    plugin.
    """
    caps, plugins, index = {}, {}, {}

    for f in sorted(CAPS.glob("*/capability.json")):
        c = json.loads(f.read_text())
        c["dir"] = f.parent
        c["from"] = "firmware"
        if c["name"] in caps:
            # Same fix as the plugin-id check below, admitted deliberately
            # rather than by glob order (@req PLG-8) - see that
            # comment for the reasoning; this is the capability half of it.
            raise Refused(
                f"two capabilities claim name {c['name']!r}: "
                f"{caps[c['name']]['dir']} and {f.parent}")
        caps[c["name"]] = c
        index.setdefault(c["name"], []).append({
            "version": c["version"], "component": c["component"],
            "header": c["header"], "exposes": c["exposes"],
            "requires": c.get("requires", []), "owner": None, "dir": f.parent,
            "chips": c.get("chips"), "sdkconfig": c.get("sdkconfig"), "internal_dram": c.get("internal_dram"),
        })

    for f in sorted(PLUGINS.glob("*/plugin.json")):
        p = json.loads(f.read_text())
        if p.get("kind") == "python":   # pushed, never composed: python_apps()
            continue
        p["dir"] = f.parent
        if p["id"] in plugins:
            # A directory is not an id (BIZ-10, PLG-8: admitted
            # deliberately, not by being present). Without this, the
            # second manifest read here - decided by glob order, not by
            # anyone's intent - would silently replace the first in every
            # table this id-keyed dict feeds: resolve(), the generated set
            # plug_find() searches on a real board, and mkstore.py's
            # catalogue. PLG-13 refuses the same shape for a colliding
            # control-verb name ("refused at registration rather than
            # decided by link order"); an id gets the same answer.
            raise Refused(
                f"two plugin sources claim id {p['id']!r}: "
                f"{plugins[p['id']]['dir']} and {f.parent}\n"
                "  an id names one plugin everywhere - its directory, its "
                "store row, its set\n  member (plugin.schema.json) - so two "
                "sources cannot share one.")
        plugins[p["id"]] = p
        for prov in p.get("provides", []):
            index.setdefault(prov["cap"], []).append({
                "version": prov["version"], "component": p["component"],
                "header": prov["header"], "exposes": prov["exposes"],
                "requires": p.get("requires", []), "owner": p["id"],
                "dir": f.parent,
            })
    return caps, plugins, index


# --------------------------------------------------------------------------
# resolution
# --------------------------------------------------------------------------

def refusal_for_unknown(missing, plugins):
    """Why ids a set names cannot be composed: a python app compiles to nothing (PLG-103), anything else is
    unknown."""
    pushed = sorted(set(missing) & set(python_apps()))
    if pushed:
        return (f"{', '.join(pushed)}: a python app (PLG-103) compiles to nothing. It is pushed to a panel that "
                f"announces `python` and opened from its home screen; it is never composed.")
    return "no such plugin: " + ", ".join(sorted(missing)) + "\n  known: " + ", ".join(sorted(plugins))


def resolve(requested):
    """The requested set, closed over its dependencies, or Refused.

    Every refusal names both sides. "unsatisfied dependency" is the kind of
    message that sends someone reading manifests for an afternoon; "sonos-remote
    0.3.0 requires upnp.av ^2.0, and the tree publishes 1.2.0 (from upnp-av)"
    is the kind that ends the question.
    """
    _, plugins, index = load()

    missing = [r for r in requested if r not in plugins]
    if missing:
        raise Refused(refusal_for_unknown(missing, plugins))

    chosen = {}          # cap -> provider record
    demands = []         # (who, cap, range) — kept for the conflict pass
    included = {}        # plugin id -> manifest
    components = {}      # component name -> record, for ordering

    # One queue for plugins and for the capability providers they pull in. A
    # capability has dependencies of its own — `https` is nothing without `tls`
    # and `tcp` — and walking only the plugins leaves those components out of
    # the set entirely, which is a link failure if you are lucky.
    queue = [("plugin", r) for r in requested]

    while queue:
        kind, item = queue.pop(0)
        if kind == "plugin":
            if item in included:
                continue
            pl = plugins[item]
            included[item] = pl
            who, needs = f"{item} {pl['version']}", pl.get("requires", [])
            components[pl["component"]] = {"dir": pl["dir"], "requires": needs}
        else:
            if item["component"] in components:
                continue
            needs = item.get("requires", [])
            who = f"capability {item['cap']} {item['version']}"
            components[item["component"]] = {"dir": item["dir"], "requires": needs}

        for need in needs:
            cap, rng = need["cap"], need["range"]
            demands.append((who, cap, rng))

            if cap in chosen:
                continue
            offers = index.get(cap, [])
            if not offers:
                raise Refused(
                    f"{who} requires capability '{cap}', and nothing in this "
                    f"tree provides it.\n"
                    f"  provided here: {', '.join(sorted(index)) or '(none)'}")
            fit = [o for o in offers if satisfies(o["version"], rng)]
            if not fit:
                have = ", ".join(f"{o['version']}"
                                 + (f" (from {o['owner']})" if o["owner"] else " (firmware)")
                                 for o in offers)
                raise Refused(
                    f"{who} requires {cap} {rng}, and this tree publishes "
                    f"{have}.")
            best = max(fit, key=lambda o: parse(o["version"]))
            chosen[cap] = dict(best, cap=cap)
            if best["owner"]:
                queue.append(("plugin", best["owner"]))
            else:
                queue.append(("capability", chosen[cap]))

    # A choice made for the first demander can be wrong for a later one. Check
    # every demand against what was actually chosen, and name both consumers,
    # because "which plugin do I remove" is the only question that matters at
    # this point.
    for who, cap, rng in demands:
        got = chosen[cap]
        if not satisfies(got["version"], rng):
            others = [w for w, c, r in demands
                      if c == cap and satisfies(got["version"], r)]
            raise Refused(
                f"{who} requires {cap} {rng}, but this image resolves {cap} to "
                f"{got['version']} for {', '.join(sorted(set(others))) or 'another plugin'}. "
                f"One image carries one version of a capability.")

    return {
        "requested": sorted(requested),
        "plugins": included,
        "caps": chosen,
        "components": components,
        "order": order_components(components),
    }


def order_components(components):
    """Topological order over the closure.

    IDF resolves its own link order, so this is not for the linker. It is for
    the generated table: libraries must start before the plugins that use them,
    and plug_start_all() walks the table in order rather than carrying a second
    idea of what depends on what.
    """
    caps_by_component = {}
    _, _, index = load()
    for cap, offers in index.items():
        for o in offers:
            caps_by_component.setdefault(o["component"], set()).add(cap)

    provider_of = {}
    for cap, offers in index.items():
        for o in offers:
            provider_of[cap] = o["component"]

    out, seen = [], set()

    def visit(name, stack):
        if name in seen:
            return
        if name in stack:
            raise Refused(f"dependency cycle through {name}")
        stack = stack | {name}
        for need in components.get(name, {}).get("requires", []):
            dep = provider_of.get(need["cap"])
            if dep and dep in components:
                visit(dep, stack)
        seen.add(name)
        out.append(name)

    for name in sorted(components):
        visit(name, set())
    return out


# --------------------------------------------------------------------------
# identity
# --------------------------------------------------------------------------

def base_version():
    return (HOST / "base.txt").read_text().strip()


def canonical(res, tgt):
    """What an image is, as one line.

    Sorted and version-pinned, so the same set never has two names and a build
    cache keyed on this never builds it twice. Target and base firmware version
    are in the key because the same plugin set on a different chip, or on a
    different base, is a different binary.
    """
    ids = sorted(f"{p['id']}@{p['version']}" for p in res["plugins"].values())
    return f"target={tgt}{EXPERIMENTAL_SUFFIX if experimental(os.environ) else ''};base={base_version()};set={'+'.join(ids)}"


def set_id(res, tgt):
    return hashlib.sha256(canonical(res, tgt).encode()).hexdigest()[:8]


def build_id():
    """Which build this is, after the set. @req OTA-5

    CI sets PLUG_BUILD to the seven-character commit sha; anything composed
    without it is `dev`. It is not in the set id on purpose - the store keys
    its channels on the set, and a set does not change because the core did -
    and it is in the version because that is the string panel_ota.c compares,
    which is exactly where "a commit to panel/ never reached a board" was.
    """
    b = os.environ.get("PLUG_BUILD", "").strip()
    if not b:
        return "dev"
    if not re.fullmatch(r"[A-Za-z0-9-]{1,12}", b):
        raise Refused(f"PLUG_BUILD={b!r}: a build is 1 to 12 letters, digits "
                      f"or dashes - CI passes ${{GITHUB_SHA::7}}")
    return b


def build_number():
    """The replay floor's number (OTA-2): CI passes its run number as PLUG_BUILD_NUMBER; 0, no number, without it."""
    number = os.environ.get("PLUG_BUILD_NUMBER", "").strip()
    if not number:
        return 0
    if not re.fullmatch(r"[1-9][0-9]{0,8}", number):
        raise Refused(f"PLUG_BUILD_NUMBER={number!r}: a build number is 1 to 999999999 - CI passes $GITHUB_RUN_NUMBER")
    return int(number)


def configured_version(resolved, target_name):
    """The version CMake configures the image with: the build is stamped into the image afterwards (stamp_version),
    so a new commit does not configure the tree again. @req OTA-5"""
    return f"{base_version()}+{set_id(resolved, target_name)}.dev"


APP_DESC = 0x20            # esp_app_desc_t: the first segment's data, after the 24-byte header and its 8-byte one
APP_DESC_MAGIC = 0xABCD5432
NUMBER_FIELD = slice(APP_DESC + 4, APP_DESC + 8)     # secure_version: inert unless CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK burns eFuses
VERSION_FIELD = slice(APP_DESC + 16, APP_DESC + 48)
TIME_FIELD = slice(APP_DESC + 80, APP_DESC + 96)     # __TIME__ of the app-desc object: a build cache reuses it, so it dates no image
DATE_FIELD = slice(APP_DESC + 96, APP_DESC + 112)
MONTHS = "Jan Feb Mar Apr May Jun Jul Aug Sep Oct Nov Dec".split()


def commit_time(build):
    """The UTC datetime of commit `build`, or None when this tree does not hold it (a `dev` build, a lab without the sha)."""
    done = subprocess.run(["git", "-C", str(ROOT), "log", "-1", "--format=%ct", "--end-of-options", build], capture_output=True, text=True)
    return datetime.datetime.fromtimestamp(int(done.stdout), datetime.timezone.utc) if done.returncode == 0 and done.stdout.strip() else None


def image_end(blob):
    """The length of an app image without what follows it (a signature sector and its padding): the header, each
    segment, the checksum byte at the next 16-byte boundary and the appended SHA-256 when the header says so."""
    end = 24
    for _ in range(blob[1]):
        end += 8 + int.from_bytes(blob[end + 4:end + 8], "little")
    end += 16 - end % 16
    return end + (32 if blob[23] == 1 else 0)


def stamp_version(app, version, number=None, built=None):
    """`version` into the image's esp_app_desc_t.version and, unless None, `number` into its secure_version (the
    replay floor's build number) and `built` (a datetime) into its date and time, its checksum byte and appended
    SHA-256 recomputed, a signature and its padding dropped for sign() to add again. The bootloader and `esptool image_info` check both. @req OTA-5 @req OTA-2"""
    blob = bytearray(app.read_bytes())
    if blob[:1] != b"\xe9" or int.from_bytes(blob[APP_DESC:APP_DESC + 4], "little") != APP_DESC_MAGIC:
        raise Refused(f"{app} is not an app image with its descriptor at {APP_DESC:#x}: the build cannot be stamped")
    hashed = 32 if blob[23] == 1 else 0
    blob = blob[:image_end(blob)]
    checksum = len(blob) - hashed - 1
    fields = [(VERSION_FIELD, version.encode().ljust(VERSION_FIELD.stop - VERSION_FIELD.start, b"\0"))]
    if number is not None:
        fields.append((NUMBER_FIELD, number.to_bytes(4, "little")))
    if built is not None:
        day = f"{MONTHS[built.month - 1]} {built.day:2d} {built.year}"      # __DATE__'s layout
        fields += [(DATE_FIELD, day.encode().ljust(16, b"\0")), (TIME_FIELD, f"{built:%H:%M:%S}".encode().ljust(16, b"\0"))]
    for where, field in fields:
        for old, new in zip(blob[where], field):
            blob[checksum] ^= old ^ new
        blob[where] = field
    if hashed:
        blob[-32:] = hashlib.sha256(blob[:-32]).digest()
    app.write_bytes(blob)


def image_version(res, tgt):
    """What esp_app_desc_t.version says: <base>+<set>.<build>."""
    v = f"{base_version()}+{set_id(res, tgt)}.{build_id()}"
    if len(v) > 31:
        # esp_app_desc_t.version is 32 bytes including the NUL, and a version
        # the build truncated is a version the manifest can never equal.
        raise Refused(f"version {v!r} is {len(v)} characters and the app "
                      f"descriptor holds 31")
    return v


# --------------------------------------------------------------------------
# generation
# --------------------------------------------------------------------------

GEN_HEADER = """\
/* Generated by plugin/plugc.py. Do not edit.
 *
 * This file is the only place a plugin name appears in a build, and no person
 * writes it. That is what makes "adding a plugin edits zero core files" true
 * rather than aspirational — see plugin/test/test_boundaries.py, which fails
 * if a plugin identifier turns up in hand-written core code.
 *
 * set: {canon}
 */
"""


def restamp_if_stale(setdir, version):
    """`version`, after touching the set's CMake files when its tree was configured for another: CMake reads
    PLUG_SET_VERSION at configure time only, so a rebuild with a new PLUG_BUILD kept the old one. @req OTA-5
    A configure cut short (a cancelled job's parked tree) leaves a cache and no build.ninja, and idf.py then runs ninja alone: the
    cache goes, so it configures again. @req CI-12"""
    cache = setdir / "build" / "CMakeCache.txt"
    if cache.exists() and not (setdir / "build" / "build.ninja").exists():
        cache.unlink()
    try:
        configured = json.loads((setdir / "build" / "project_description.json").read_text()).get("project_version")
    except (OSError, ValueError):
        configured = version
    # The broker of an emulator image is read at configure time too (tools/emulator_broker.cmake). @req DEV-13
    asked, asked_file = os.environ.get("PANEL_SIM_BROKER") or "0", setdir / "emulator_broker_asked"
    was_asked = asked_file.read_text() if asked_file.exists() else "0"
    if configured != version or was_asked != asked:
        for listfile in (setdir / "components").rglob("CMakeLists.txt"):
            listfile.touch()
    if setdir.exists():
        _write_if_changed(asked_file, asked)
    return version


def _write_if_changed(path: Path, text: str):
    """Write only when the bytes differ, so mtime means "content changed".

    generate() is re-run for every build, and every tier's staleness check is
    mtime-based. Rewriting an identical file therefore invalidated its object
    and forced a recompile plus a relink on every single invocation - measured
    in a tinylab as one recompiled unit on all 175 of `wasmsim check`'s host
    renders, which is also what made those renders unsafe to run concurrently
    (they rebuild one shared path). Comparing first costs one read of a file
    that is already in page cache.
    """
    try:
        if path.read_text() == text:
            return
    except (FileNotFoundError, UnicodeDecodeError):
        pass
    path.write_text(text)


# The capability each `hardware` key is the grant of, the component that enforces it, its table's row type, and what
# closes everything one owner holds in it (plug_release_owner()). @req PLG-104 @req PLG-105 @req PLG-110 @req PLG-37
HARDWARE_CAPS = {"i2c": ("cap_i2c", "cap_i2c_grant_t", "cap_i2c_close_owner"),
                 "uart": ("cap_uart", "cap_uart_grant_t", "cap_uart_close_owner"),
                 "ble": ("cap_ble", "cap_ble_grant_entry_t", "cap_ble_release_owner")}


def hardware_grant(kind, plugin_id, grant):
    """One row of the grant table from a manifest's `hardware.<kind>`. A BLE grant stays in its text form
    ("<target>/<uuid>,.."), the one cap_ble_grant_parse() reads for the dev session and ble-agent too."""
    if kind == "i2c":
        addresses = [int(address, 16) for address in grant["addresses"]]
        return (f'    {{"{plugin_id}", {grant["bus"]}, {len(addresses)}, '
                f'{{{", ".join(f"0x{address:02x}" for address in addresses)}}}}},')
    if kind == "ble":
        return f'    {{"{plugin_id}", {json.dumps(grant["target"] + "/" + ",".join(grant["services"]))}}},'
    return f'    {{"{plugin_id}", {grant["port"]}, {grant["baud_max"]}, {grant["rx_ring"]}}},'


def granted_rows(kind, plugin, grant):
    """A manifest's `hardware.<kind>` as its grant rows: uart may grant a list of ports, each once. @req PLG-105"""
    if kind not in {need["cap"] for need in plugin.get("requires", [])}:
        raise Refused(f"{plugin['id']} declares hardware.{kind} and does not require the `{kind}` "
                      f"capability; add {{ \"cap\": \"{kind}\" }} to its requires.")
    if len(plugin["id"]) >= 32:
        raise Refused(f"{plugin['id']} declares hardware.{kind}, and a grant's owner holds 31 bytes of id. "
                      f"Fix: a shorter plugin id")
    grants = grant if isinstance(grant, list) else [grant]
    ports = [entry["port"] for entry in grants if kind == "uart"]
    if len(ports) != len(set(ports)):
        raise Refused(f"{plugin['id']} grants UART port {ports} twice; a port has one grant. Fix: one entry per port")
    return [hardware_grant(kind, plugin["id"], entry) for entry in grants]


def hardware_grants(plugins, components):
    """plugin_set.c's grant tables: what each plugin's manifest lets it open, compiled in so a plugin cannot widen it.
    A grant whose capability the plugin does not require is refused: nothing would enforce it. @req PLG-104 @req PLG-105"""
    lines = []
    for kind, (component, row_type, _) in HARDWARE_CAPS.items():
        rows = []
        for plugin in plugins:
            grant = (plugin.get("hardware") or {}).get(kind)
            if grant:
                rows += granted_rows(kind, plugin, grant)
        if rows and component not in components:
            raise Refused(f"hardware.{kind} is granted and this set composes no {component} to enforce it.")
        if rows:
            lines += ["", f'#include "{component}.h"', f"const {row_type} {kind}_grants[] = {{",
                      *rows, "};", f"const size_t {kind}_grant_count = {len(rows)};"]
    return lines


def owner_release(components):
    """plugin_set.c's plug_release_owner(): every composed capability that tracks handles by owner, closed for one.
    By component rather than by grant, since a BLE owner needs none. @req PLG-37"""
    composed = [(component, release) for component, _, release in HARDWARE_CAPS.values() if component in components]
    headers = [f'#include "{component}.h"' for component, _ in composed]
    calls = [f"    {release}(owner);" for _, release in composed]
    return ["", *headers, "void plug_release_owner(const char *owner)", "{",
            *(calls or ["    (void) owner;"]), "}"]


def link_components(directory, components):
    """A symlink in `directory` per composed component, and none left from an earlier composition. @req PLG-1"""
    # Symlinks rather than copies: a component's sources have exactly one home,
    # so an edit made while debugging a composed build is an edit to the plugin
    # and not to a throwaway.
    # Left alone when already right, and otherwise published with a rename:
    # unlink-then-symlink is a two-step edit of a shared path, and two
    # concurrent builds of one set raced it into FileExistsError
    # (a measured CI change).
    for name, record in components.items():
        link = directory / name
        target = str(record["dir"])
        if link.is_symlink() and os.readlink(link) == target:
            continue
        if link.is_dir() and not link.is_symlink():
            shutil.rmtree(link)
        tmp = link.with_name(f"{link.name}.{os.getpid()}.tmp")
        tmp.unlink(missing_ok=True)
        tmp.symlink_to(target)
        os.replace(tmp, link)
    # IDF builds every component under EXTRA_COMPONENT_DIRS, so a link an earlier composition left would build too (a
    # stale cap_ble without its NimBLE fragment fails the configure). A concurrent build's *.tmp link is left alone.
    for entry in directory.iterdir():
        if entry.is_symlink() and entry.name not in components and not entry.name.endswith(".tmp"):
            entry.unlink()


def generate(res, setdir, tgt):
    """Write the plugin_set component for this set - or refuse to - and link exactly its components. @req PLG-1"""
    refuse_unshippable(res)
    comp = setdir / "components" / "plugin_set"
    comp.mkdir(parents=True, exist_ok=True)

    plugs = sorted(res["plugins"].values(),
                   key=lambda p: (p["kind"] != "library", p["id"]))

    lines = [GEN_HEADER.format(canon=canonical(res, tgt)),
             '#include "plug.h"', ""]
    for p in plugs:
        lines.append(f'extern const plug_api_t {p["symbol"]};')
    def glyph(text):
        return "".join(ch if ch.isascii() else f"\\u{ord(ch):04X}" for ch in text or "")

    def said(entry, key):
        return f'"{entry[key]}"' if entry.get(key) else "0"

    for p in plugs:
        if p.get("tiles"):
            rows = "".join(f'{{ "{t["title"]}", "{glyph(t.get("icon"))}", {said(t, "line")}, {said(t, "line_de")} }}, ' for t in p["tiles"])
            lines.append(f'static const plug_tile_t {p["symbol"]}_tiles[] = {{ {rows}{{ 0 }} }};')
    lines += ["", "const plug_entry_t g_plug_set[] = {"]
    for p in plugs:
        kind = "PLUG_LIBRARY" if p["kind"] == "library" else "PLUG_APP"
        home = "true" if p.get("home") else "false"
        # The icon is emitted as \u-escapes rather than raw UTF-8: a glyph in
        # a generated C file is a byte sequence nobody reviewing the diff can
        # read, and one bad copy-paste away from a mojibake button.
        icon = glyph(p.get("icon"))
        tiles = f'{p["symbol"]}_tiles' if p.get("tiles") else "0"
        shape = (p.get("designed_for") or {}).get("shape", "any")
        lines.append(f'    {{ "{p["id"]}", "{p["version"]}", "{p["title"]}", {said(p, "title_de")}, '
                     f'"{icon}", "{shape}", {kind}, {home}, &{p["symbol"]}, {tiles} }},')
    lines += ["};", ""]
    lines.append(f"const size_t g_plug_count = {len(plugs)};")
    lines += hardware_grants(plugs, res["components"])
    lines += owner_release(res["components"])
    lines.append(f'const char g_plug_set_id[] = "{set_id(res, tgt)}";')
    lines.append(f'const char g_plug_set_canon[] = "{canonical(res, tgt)}";')
    _write_if_changed(comp / "plugin_set.c", "\n".join(lines) + "\n")

    requires = " ".join(["plug"] + sorted(res["components"]))
    _write_if_changed(
        comp / "CMakeLists.txt",
        "# Generated by plugin/plugc.py. Do not edit.\n"
        "idf_component_register(\n"
        '    SRCS "plugin_set.c"\n'
        f"    REQUIRES {requires}\n"
        ")\n")

    link_components(setdir / "components", res["components"])
    return comp


# --------------------------------------------------------------------------
# the toolchain
# --------------------------------------------------------------------------
#
# Every idf.py in this file runs through `bash -lc` and has to source ESP-IDF's
# export.sh first, because the profile that puts idf.py on a person's PATH is
# not what a subprocess inherits. Until 2026-09-06 all four sites wrote that as
#
#     source "$IDF_PATH/export.sh" >/dev/null 2>&1 && idf.py ...
#
# and with IDF_PATH unset the source failed, `&&` short-circuited, idf.py never
# ran at all, and build() reported "the build failed - ninja's output is just
# above" with nothing whatsoever above it. A missing toolchain and a compile
# error were the same message, so telling them apart was left to the reader,
# who could only do it by hand: 35 of 93 agents in one night's transcripts ran
# `echo $IDF_PATH`, `command -v idf.py` or `idf.py --version` to find out which
# one they were looking at - 189 calls, 84.2 minutes, the single largest
# re-derivation in that record (the verification overhead study). It
# also cost two OTA attempts that never had an image to push.
#
# So the environment is asked before anything is built, and the refusal names
# what is missing and says plainly that nothing was compiled. On the remaining
# path - export.sh is there and sourcing it fails anyway - the script's own
# diagnostics are printed rather than discarded. What stays is the redirect on
# the *success* path: export.sh's banner is stdout, and component_sizes() below
# parses that stdout as JSON.

# The status `bash -lc` exits with when sourcing export.sh failed. Distinct
# from anything idf.py itself returns, so "there is no toolchain" and "your
# code does not compile" stay two different answers.
IDF_EXIT = 97


def require_idf(what):
    """Refuse, naming what is missing, before anything is built.

    Returns the export.sh that was found, so a caller can name it too.
    """
    root = os.environ.get("IDF_PATH")
    if not root:
        raise Refused(
            f"IDF_PATH is not set, so ESP-IDF's export.sh cannot be sourced "
            f"and {what} was NOT attempted: no idf.py ran, so there is no tool "
            f"output above this to read. This is the environment, not the "
            f"tree. Source the toolchain in this shell first - "
            f"`. $IDF_PATH/export.sh` once IDF_PATH names an ESP-IDF checkout "
            f"- and run plugc again.")
    export = Path(root) / "export.sh"
    if not export.is_file():
        raise Refused(
            f"IDF_PATH is {root!r}, but {export} does not exist, so the "
            f"toolchain cannot be sourced and {what} was NOT attempted: no "
            f"idf.py ran. Either IDF_PATH names the wrong directory or that "
            f"ESP-IDF checkout is incomplete.")
    return export


def idf_prefix():
    """The `source export.sh` prefix for a `bash -lc` command line.

    Deliberately not `source ... >/dev/null 2>&1 &&`, which threw away the one
    thing worth having when it went wrong. What the old form was really for is
    keeping export.sh's banner off *stdout*, because component_sizes() parses
    that stdout as JSON - so the banner goes to stderr, where it is out of the
    way and still readable, and nothing is discarded. If sourcing fails the
    shell exits IDF_EXIT rather than falling through to a command that was
    never going to run.

    No temp file and no `mktemp`: a redirection into a file is one more thing
    that can fail for reasons that have nothing to do with the toolchain (a
    full or read-only /tmp), and it would then be reported as a toolchain
    fault - which is the exact confusion this whole change exists to end.
    """
    return ('if ! source "$IDF_PATH/export.sh" >&2; then '
            'echo "plugc: sourcing $IDF_PATH/export.sh failed; nothing was '
            'built. Its own output is above." >&2; '
            f'exit {IDF_EXIT}; fi; ')


def run_idf(cmd, env, export):
    """Run one prefixed idf.py line, and refuse with the reason it failed.

    Not capture_output: idf.py detects a non-interactive stdout (this is
    exactly that) and redirects ninja's real output to a log file under the
    build directory, printing only a pointer to it on failure - which the
    caller then had nothing to show but that pointer, in CI, where the file is
    gone with the runner by the time anyone could read it. Inheriting the
    parent's stdout/stderr instead makes idf.py treat this the way a terminal
    would: ninja's own output streams straight through, into the CI log
    directly above the failure this raises.

    Which is also why the two refusals below are worth telling apart. Both
    say "look just above"; only one of them has ninja up there.
    """
    r = subprocess.run(["bash", "-lc", cmd], cwd=str(HOST), env=env)
    # require_idf() ran before this, so export.sh exists and sourcing it still
    # failed - a broken or half-installed toolchain. Its own complaint is on
    # stderr just above; idf.py was never reached.
    if r.returncode == IDF_EXIT:
        raise Refused(f"{export} exists but sourcing it failed, so idf.py was "
                      f"never run and NOTHING was compiled - export.sh's own "
                      f"output is just above. This is the toolchain, not the "
                      f"code.")
    if r.returncode != 0:
        raise Refused("the build failed - ninja's output is just above")
    from labclean import prune_lvgl  # tools/ is on sys.path; the component manager has resolved by now
    prune_lvgl()


# --------------------------------------------------------------------------
# building
# --------------------------------------------------------------------------

# @req HW-18
#
# Which board tier an image is built for. An environment variable and a named
# sdkconfig fragment rather than a Kconfig option of our own: that is the
# choice panel/main/CMakeLists.txt already made for PANEL_SIM and the
# reasoning is unchanged - a composer that has to edit sdkconfig to choose a
# board is a composer that can corrupt the tree it is building from - and it
# is the only variant mechanism this tree has. It owns no Kconfig symbols;
# every CONFIG_ in panel/sdkconfig.defaults* is upstream ESP-IDF's, and
# PANEL_SIM and PLUG_LINK are both an env var selecting a fragment.
#
# The default is the target's own psram_bytes, so no existing invocation
# changes: esp32s3 is 8 MB and builds the PSRAM tier exactly as it did when
# the SPIRAM block lived in sdkconfig.defaults.esp32s3, esp32 and esp32c3 are
# 0 and build without it. What is new is that an esp32s3 can be told
# PANEL_PSRAM=0 and come out as the no-PSRAM tier - the configuration the
# two-tier decision of 2026-09-04 made a product, and which had no way to be
# built before.
#
# Forcing it ON where the target says 0 is refused rather than warned about,
# and the reason is in sdkconfig.psram's own header: on the classic esp32 that
# combination overflows iram0_0_seg by 5,620 bytes and cannot be linked at
# all, and on the esp32c3 CONFIG_SPIRAM_MODE_OCT is not a symbol, so the
# fragment would be half-applied in the "looks applied and is not" way this
# tree has already been bitten by twice. A target that grows PSRAM says so in
# targets.json, which is where every other property of a board's silicon is
# already stated.
PSRAM_ENV = "PANEL_PSRAM"
DEPTH_ENV = "PANEL_COLOR_DEPTH"
PROFILE_ENV = "PANEL_LVGL_PROFILE"   # a panel/sdkconfig.lvgl-<name> fragment: the LVGL capability flags it turns off (UI-180)
PSRAM_FRAGMENT = "sdkconfig.psram"
QUAD_FRAGMENT = "sdkconfig.psram.quad"     # PANEL_PSRAM=quad: QEMU's part, for s3 benches; octal only on glass
QEMU_ESP32S3_FRAGMENT = "sdkconfig.qemu-esp32s3"   # an esp32s3 bench (PANEL_SIM=1 or PANEL_PSRAM=quad): the image QEMU boots
SIGN_ENV = "PANEL_OTA_KEY"
EXPERIMENTAL_ENV = "PLUG_EXPERIMENTAL"   # 1: the class again with panel/sdkconfig.experimental, its own set id and update entry (HW-274)
EXPERIMENTAL_SUFFIX = "-exp"
EXPERIMENTAL_FRAGMENT = "sdkconfig.experimental"


def experimental(environment):
    """Whether this build is an experimental image; any value but 0 or 1 is refused. @req HW-274"""
    value = (environment.get(EXPERIMENTAL_ENV) or "0").strip()
    if value not in ("0", "1"):
        raise Refused(f"{EXPERIMENTAL_ENV}={value}: 1 builds the experimental image, 0 or unset the proven one")
    return value == "1"
SIGNED_FRAGMENT = "sdkconfig.signed"
SIGN_CHIPS = ("esp32s3", "esp32c3")        # esp32 has RSA app signing only from rev 3
SIG_SECTOR = 4096


DUMP_ENV = "PANEL_DEBUG_DUMP"
TREE_ENV = "PANEL_TREE_DUMP"
LAB_ENV = "LAB_NAME"   # set in every lab pod and nowhere else (CI runners, a laptop)
MODULES_ENV = "PANEL_DEBUG_MODULES"
COMPONENTS_VARIABLE = "PLUG_DEBUG_COMPONENTS"   # component dirs a debug module needs (tools/lumilangcompare/wrap swaps app_main)


def tree_switch(env):
    """PANEL_TREE_DUMP as "0" or "1": unset means on in a lab (LAB_NAME), off anywhere else, CI and release builds included. @req LAB-13"""
    tree = env.get(TREE_ENV, "")
    if tree not in ("", "0", "1"):
        raise Refused(f"{TREE_ENV}={tree!r}: 1 builds the tree dump (TREE) into the image, 0 or unset leaves it out")
    return tree or ("1" if env.get(LAB_ENV) else "0")


def dump_flag(spec, env):
    """-DPANEL_DEBUG_DUMP, -DPANEL_TREE_DUMP (ON|OFF) and PANEL_DEBUG_MODULES, always explicit so a reused build dir
    cannot keep them; the lumilang component builds the tree dump under either. @req UI-65 @req WEB-22 @req LAB-13"""
    dump, tree = env.get(DUMP_ENV, ""), tree_switch(env)
    if dump not in ("", "0", "1"):
        raise Refused(f"{DUMP_ENV}={dump!r}: 1 links tools/lumilangdump into the image, 0 or unset leaves it out")
    on = sim_build(spec, env) or dump == "1"   # the QEMU bench image always carries it
    modules = [str((ROOT / path).resolve()) for path in env.get(MODULES_ENV, "").split(os.pathsep) if path]
    if modules and not on:
        raise Refused(f"{MODULES_ENV} links internal-only modules, so only with {DUMP_ENV}=1 (or the QEMU image)")
    if missing := [module for module in modules if not Path(module).is_file()]:
        raise Refused(f"{MODULES_ENV}: no such file {', '.join(missing)}")
    return (f"-DPANEL_DEBUG_DUMP={'ON' if on else 'OFF'} -DPANEL_TREE_DUMP={'ON' if tree == '1' else 'OFF'} "
            f"-DPANEL_DEBUG_MODULES=\"{';'.join(modules)}\" ")


FRAMEBENCH_ENV = "PANEL_FRAMEBENCH"


def framebench_flag(env):
    """-DPANEL_FRAMEBENCH=<the lab modules' absolute paths, ;-joined>, always explicit and empty when unset so a reused build dir cannot keep it:
    the frame-timing verb and the render check are in a lab build and in no CI or release image. @req MEA-12"""
    paths = [path for path in env.get(FRAMEBENCH_ENV, "").split(os.pathsep) if path]
    modules = [str((ROOT / path).resolve()) for path in paths]
    if missing := [module for module in modules if not Path(module).is_file()]:
        raise Refused(f"{FRAMEBENCH_ENV}: no such file {', '.join(missing)}")
    return f'-DPANEL_FRAMEBENCH="{";".join(modules)}" '


def debug_components(environment):
    """;-joined absolute dirs of $PLUG_DEBUG_COMPONENTS for -DEXTRA_COMPONENT_DIRS, only beside PANEL_DEBUG_MODULES. @req MEA-3"""
    directories = [str((ROOT / path).resolve()) for path in environment.get(COMPONENTS_VARIABLE, "").split(os.pathsep) if path]
    if directories and not environment.get(MODULES_ENV):
        raise Refused(f"{COMPONENTS_VARIABLE} wraps a debug module's calls, so only beside {MODULES_ENV}")
    if missing := [directory for directory in directories if not Path(directory).is_dir()]:
        raise Refused(f"{COMPONENTS_VARIABLE}: no such directory {', '.join(missing)}")
    return "".join(";" + directory for directory in directories)


def signing_key(spec, env):
    """The PEM this build signs with, or None. @req DEV-14"""
    key = (env.get(SIGN_ENV) or "").strip()
    if not key:
        return None
    if spec["chip"] not in SIGN_CHIPS:
        print(f"plugc: {spec['chip']} builds unsigned - {SIGN_ENV} is ignored "
              f"for a chip that may lack RSA app signing", flush=True)
        return None
    if (env.get(PSRAM_ENV) or "").strip().lower() == "quad":
        print("plugc: a quad-PSRAM bench image builds unsigned, so no signed board takes it over the air", flush=True)
        return None
    return key


MANIFEST_ENV = "PANEL_OTA_MANIFEST"   # where a lab build reads the dev manifest's signer; a bench points it at its origin
VERIFY_KEY_ENV = "PANEL_OTA_VERIFY_KEY"


def embedded_signer(key, env):
    """The RSAPublicKey DER a signed build embeds instead of its key's: of the PEM PANEL_OTA_VERIFY_KEY names (CI-58), else
    the dev manifest's signer (DEV-58); None for neither."""
    path = (env.get(VERIFY_KEY_ENV) or "").strip()
    if not key or not path:
        return manifest_signer(key, env)
    made = subprocess.run(["openssl", "rsa", "-RSAPublicKey_in", "-in", str(ROOT / path), "-RSAPublicKey_out", "-outform", "DER"],
                          capture_output=True)
    if made.returncode:
        raise Refused(f"{VERIFY_KEY_ENV}={path}: openssl reads no RSA public key there (exit {made.returncode})")
    return made.stdout


def manifest_signer(key, env):
    """The RSAPublicKey DER of the dev manifest's signer, for a lab build signed with that manifest's dev key, so the
    image verifies the manifest it follows and confirms (OTA-4); None for any other build. @req DEV-58"""
    if not key or not env.get(LAB_ENV):
        return None
    import ota_signature
    url = env.get(MANIFEST_ENV) or env.get("PANEL_FIRMWARE_ORIGIN", "") + ota_signature.DEV_MANIFEST
    try:
        signer, dev_keys = ota_signature.manifest_signer(url)
        signed_with = ota_signature.pem_key_digest(key)
    except (OSError, ValueError) as why:
        print(f"plugc: no signer read from {url} ({why}); this image embeds its own key and cannot confirm on a "
              f"board following that manifest", flush=True)
        return None
    if signed_with not in dev_keys:
        return None
    print(f"plugc: signed with {url}'s dev key {signed_with}, so the image embeds that manifest's signer", flush=True)
    return signer


def verify_key_flag(setdir, key, signer=None):
    """-DPLUG_VERIFY_KEY_FILE=<RSAPublicKey DER of `signer`, else of `key`>, or empty so a reused build dir drops a stale
    key. @req PLG-108"""
    if not key:
        return "-DPLUG_VERIFY_KEY_FILE= "
    if not signer:
        made = subprocess.run(["openssl", "rsa", "-RSAPublicKey_out", "-outform", "DER"], input=(key + "\n").encode(), capture_output=True)
        if made.returncode:
            raise Refused(f"could not derive the store-row public key from {SIGN_ENV}: openssl exit {made.returncode}")
        signer = made.stdout
    path = setdir / "plug_verify_key.der"
    path.write_bytes(signer)
    return f"-DPLUG_VERIFY_KEY_FILE={path} "


def depth_fragments(environment):
    """The fragment of PANEL_COLOR_DEPTH=24|32, which no shipped image sets: 16, or nothing, is the default. @req CAP-11"""
    depth = (environment.get(DEPTH_ENV) or "16").strip()
    if depth not in ("16", "24", "32"):
        raise Refused(f"{DEPTH_ENV}={depth}: LVGL draws at 16, 24 or 32 bits here")
    return [] if depth == "16" else [f"sdkconfig.depth{depth}"]


def profile_fragments(environment):
    """The fragment of PANEL_LVGL_PROFILE: `default`, or nothing, turns no LVGL capability off. @req UI-180"""
    name = (environment.get(PROFILE_ENV) or "default").strip()
    if name == "default":
        return []
    fragment = f"sdkconfig.lvgl-{name}"
    if not (HOST / fragment).is_file():
        raise Refused(f"{PROFILE_ENV}={name}: no panel/{fragment}; the profiles are default and "
                      + ", ".join(sorted(path.name[len("sdkconfig.lvgl-"):] for path in HOST.glob("sdkconfig.lvgl-*"))))
    return [fragment]


def extra_fragments(target_record, environment, key, capability=()):
    """Fragments appended after the defaults: the PSRAM tier and the class's own mode (`psram_fragments`, HW-94),
    the QEMU bench's quad part and USB-less console, the colour depth, the composed capabilities' own (`capability_fragments`), then signing."""
    tier = psram_tier(target_record, environment)
    quad = tier and (environment.get(PSRAM_ENV) or "").strip().lower() == "quad"
    return ([PSRAM_FRAGMENT, *target_record.get("psram_fragments", [])] if tier else []) \
        + ([QUAD_FRAGMENT] if quad else []) + ([QEMU_ESP32S3_FRAGMENT] if target_record["chip"] == "esp32s3" and (quad or environment.get("PANEL_SIM") == "1") else []) \
        + depth_fragments(environment) + profile_fragments(environment) + list(capability) \
        + ([EXPERIMENTAL_FRAGMENT, *target_record.get("experimental_fragments", [])] if experimental(environment) else []) + ([SIGNED_FRAGMENT] if key else [])


def capability_fragments(resolved):
    """The sdkconfig fragment each composed firmware capability names (capability.json `sdkconfig`), relative to the
    panel project as SDKCONFIG_DEFAULTS reads it: a set without that capability never reads it. @req PLG-109"""
    return sorted(os.path.relpath(record["dir"] / record["sdkconfig"], HOST)
                  for record in resolved["caps"].values() if not record["owner"] and record.get("sdkconfig"))


def requiring(resolved, cap):
    """The ids of the set's plugins that require `cap`, sorted."""
    return sorted(pid for pid, plugin in resolved["plugins"].items()
                  if cap in {need["cap"] for need in plugin.get("requires", [])})


def on_chip(resolved, target_record, target_name):
    """`resolved`, refused when it composes a capability whose `chips` leave out this target's silicon (cap_ble on
    esp32p4, which has no radio of its own). The board's chip is target data, so no board is named here. @req PLG-109"""
    for cap, record in sorted(resolved["caps"].items()):
        if record.get("chips") and target_record["chip"] not in record["chips"]:
            needing = requiring(resolved, cap)
            raise Refused(f"{', '.join(needing) or 'this set'} requires the `{cap}` capability, which runs on "
                          f"{', '.join(record['chips'])} only (capability.json `chips`), and {target_name} is an "
                          f"{target_record['chip']}. Fix: build for a target with one of those chips, or leave "
                          f"{', '.join(needing) or 'it'} out.")
        refuse_unless_dram_left(cap, record, target_record, target_name, resolved)
    return resolved


def refuse_unless_dram_left(cap, record, target_record, target_name, resolved):
    """A capability whose `internal_dram` names this chip is refused before compiling when the target's held static
    DRAM plus its cost leaves less than PLG-73's floor; a target with no held figure is refused too. @req PLG-109"""
    cost = (record.get("internal_dram") or {}).get(target_record["chip"])
    if not cost:
        return
    held = json.loads(BUDGET.read_text())["figures"].get(f"{target_name}/dram_static", [None])[0]
    floor = ram_floor()
    free = None if held is None else cost["total_bytes"] - held - cost["cost_bytes"]
    if free is not None and free >= floor:
        return
    needing = ", ".join(requiring(resolved, cap)) or "this set"
    rows = [("internal DRAM on the chip", cost["total_bytes"]),
            (f"{target_name}'s held static DRAM", held if held is not None else "none held"),
            (f"`{cap}`'s cost", cost["cost_bytes"])]
    if free is not None:
        rows += [("left free", free), (f"{RAM_FLOOR_REQ}'s floor", floor), ("short by", floor - free)]
    psram = int(target_record.get("psram_bytes", 0))
    raise Refused(f"{needing} requires the `{cap}` capability, which {target_name} cannot take: on an "
                  f"{target_record['chip']} it costs {cost['cost_bytes']} bytes of internal DRAM at link time "
                  f"({record['dir'].name}/capability.json `internal_dram`; held figures: benchmarks/image-budget.json)."
                  + "".join(f"\n  {label:<38}{value:>10}{' bytes' * isinstance(value, int)}" for label, value in rows)
                  + f"\n  PSRAM fitted: {f'{psram} bytes' if psram else 'none'}; PSRAM would not lower this cost, "
                  f"which is static. {cost['why']} Fix: build for a target with more internal RAM, or leave "
                  f"{needing} out.")


def signed_image(blob):
    """True when an app image ends in a secure-boot-v2 signature sector."""
    return (len(blob) > SIG_SECTOR and len(blob) % SIG_SECTOR == 0
            and blob[-SIG_SECTOR] == 0xE7 and blob[-SIG_SECTOR + 1] in (2, 3))


FLOOR_VARIABLE = "PLUG_BUILD_FLOOR"     # the published update manifest a numbered signed build must outnumber


def published_build_number(manifest_url):
    """The highest build number in the app descriptions of the images the update manifest at `manifest_url` names;
    0 when the site answers 404, never having published one. Anything else unreadable is refused. @req OTA-2"""
    def fetch(url, size=-1):
        try:
            with urllib.request.urlopen(url, timeout=30) as reply:
                return reply.read(size)
        except urllib.error.HTTPError as error:
            if error.code == 404 and url == manifest_url:
                return None
            raise Refused(f"cannot read {url} for the build-number floor: {error}") from error
        except OSError as error:
            raise Refused(f"cannot read {url} for the build-number floor: {error}") from error
    body = fetch(manifest_url)
    if body is None:
        return 0
    try:
        manifest = json.JSONDecoder().raw_decode(body.decode())[0]   # the signature line follows the JSON
        urls = {urllib.parse.urljoin(manifest_url, entry["url"]) for entry in [manifest, *manifest.get("chips", {}).values()]}
    except (ValueError, KeyError, TypeError, AttributeError) as error:
        raise Refused(f"{manifest_url} is not an update manifest ({error!r}): the build-number floor cannot be read") from error
    numbers = []
    for url in sorted(urls):
        head = fetch(url, NUMBER_FIELD.stop)
        if len(head) < NUMBER_FIELD.stop or int.from_bytes(head[APP_DESC:APP_DESC + 4], "little") != APP_DESC_MAGIC:
            raise Refused(f"{url} is not an app image with its descriptor at {APP_DESC:#x}: its build number cannot be read")
        numbers.append(int.from_bytes(head[NUMBER_FIELD], "little"))
    return max(numbers)


def refuse_unless_above_published(number, environment):
    """A signed build numbered at or below the newest published image is refused: every panel that ran that image
    would refuse it, and renaming or re-creating the workflow restarts the run number. @req OTA-2"""
    url = (environment.get(FLOOR_VARIABLE) or "").strip()
    if not url:
        raise Refused(f"PLUG_BUILD_NUMBER={number} on a signed build needs {FLOOR_VARIABLE}, the published update manifest "
                      "whose images it must outnumber")
    published = published_build_number(url)
    if number <= published:
        raise Refused(f"build number {number} is not above {published}, the newest image {url} names: every panel "
                      f"that ran it would refuse this one. A renamed or re-created workflow restarts its run number; "
                      f"build with a PLUG_BUILD_NUMBER above {published}")
    print(f"plugc: build number {number} is above {published}, the newest published at {url}" if published
          else f"plugc: {url} has never been published, so build number {number} has no floor", flush=True)


def sign_both(setdir, key, environment, version):
    """`version` stamped into panel.bin, then panel.bin signed with `key`, and with PANEL_OTA_DEV_KEY its -dev twin;
    returns `version`. @req OTA-2 @req OTA-5"""
    refuse_if_emulator_dials_a_broker(app_bin(setdir), environment)   # before it is signed
    number = build_number()
    if key and number:
        refuse_unless_above_published(number, environment)
    build = build_id()
    stamp_version(app_bin(setdir), version, number, None if build == "dev" else commit_time(build))
    if key:
        sign(setdir, key)
        sign(setdir, (environment.get("PANEL_OTA_DEV_KEY") or "").strip(), f"{HOST.name}-dev.bin")
    return version


def sign(setdir, key, out_name=None):
    """Signs panel.bin (in place, or into `out_name`), dropping a signature an
    unchanged rebuild left. @req DEV-14"""
    if not key:
        return
    app = app_bin(setdir)
    blob = app.read_bytes()
    if signed_image(blob):
        blob = blob[:-SIG_SECTOR]
    src = app.with_name(app.stem + ".unsigned.bin")
    src.write_bytes(blob)
    fd, pem = tempfile.mkstemp(suffix=".pem")
    try:
        os.write(fd, (key + "\n").encode())
        os.close(fd)
        out = app.with_name(out_name or app.name)
        r = subprocess.run(
            ["bash", "-lc",
             f'{idf_prefix()}espsecure.py sign_data --version 2 --keyfile "{pem}" '
             f'--output "{out}" "{src}" && espsecure.py verify_signature '
             f'--version 2 --keyfile "{pem}" "{out}"'],
            capture_output=True, text=True)
        if r.returncode:
            raise Refused(f"could not sign {app}; an image built to check "
                          "signatures and not signed aborts at boot:\n"
                          + r.stdout + r.stderr)
    finally:
        os.unlink(pem)
        src.unlink()
    print(f"plugc: {out.name} signed", flush=True)


def tier_name(fragments, target_record):
    """The PSRAM tier a build's fragments make, as its log line names it."""
    if QUAD_FRAGMENT in fragments:
        return "quad-PSRAM (QEMU)"
    if PSRAM_FRAGMENT not in fragments:
        return "no-PSRAM"
    return "quad-PSRAM" if "quad" in target_record.get("psram_modes", []) else "PSRAM"


def psram_tier(spec, env):
    """True when this build is the PSRAM tier. Refuses a forced ON that the
    target cannot carry."""
    have = int(spec.get("psram_bytes", 0)) > 0
    raw = (env.get(PSRAM_ENV) or "").strip().lower()
    if raw == "":
        return have
    # A value this does not recognise is refused rather than read as "no":
    # PANEL_PSRAM=true and PANEL_PSRAM=ture would otherwise differ by a whole
    # board tier and by nothing visible in the build log.
    if raw not in ("1", "y", "yes", "on", "true", "quad",
                   "0", "n", "no", "off", "false"):
        raise Refused(
            f"{PSRAM_ENV}={raw!r} is not a value this understands. Use 1 or 0 "
            f"(y/n, on/off, yes/no, true/false), quad for a QEMU bench image, "
            f"or unset it and let the target's psram_bytes decide.")
    want = raw in ("1", "y", "yes", "on", "true", "quad")
    if want and not have:
        raise Refused(
            f"{PSRAM_ENV}={raw} was asked for on {spec['chip']}, whose "
            f"targets.json psram_bytes is 0. panel/{PSRAM_FRAGMENT} cannot be "
            f"applied there: on esp32 CONFIG_SPIRAM=y overflows iram0_0_seg "
            f"and the image does not link, and on esp32c3 "
            f"CONFIG_SPIRAM_MODE_OCT is not a symbol at all. State the part "
            f"in plugin/targets.json if a target really has one.")
    return want


# PLUG_TABLE: a board's partition table put back on the bench, after sdkconfig.qemu. @req OTA-11
SIM_TABLES = {"chain": ["sdkconfig.chain"]}


def fragments_digest(fragments, chip):
    """The SHA-256 of every sdkconfig fragment a build reads, by name and content: each one named, and the
    `<fragment>.<chip>` beside it that IDF reads too (tools/cmake/kconfig.cmake). @req HW-189"""
    digest = hashlib.sha256()
    for fragment in fragments:
        for read in (fragment, f"{fragment}.{chip}"):
            path = HOST / read
            digest.update(read.encode() + b"\0")
            if path.exists():
                digest.update(path.read_bytes())
            digest.update(b"\0")
    return digest.hexdigest()


def sdk_selection(spec, env, size_flags):
    """(env, size_flags, link_flags, frags_applied): which sdkconfig fragments and cmake
    defines this build is handed. frags_applied is exactly what -DSDKCONFIG_DEFAULTS
    names, in IDF's order, so the staleness digest cannot drift from what cmake sees.

    The bench target runs under QEMU: PANEL_SIM picks the board backend
    (panel/main/CMakeLists.txt) and sdkconfig.qemu the machine's geometry;
    without both, a set composed for esp32c3 would build for hardware that is
    not there and wedge on the first flush. @req HW-32: a board's fragments go
    before sdkconfig.qemu, so a board built for QEMU keeps the bench's flash
    layout and takes the board's RAM settings; PLUG_TABLE=chain puts the 4 MB
    chain-load table back on it (OTA-11)."""
    board_frags = spec.get("fragments", [])
    # PANEL_SHADOW, PANEL_OVERSCROLL, PANEL_EPAPER and CAP_PYTHON_SESSION are always explicit, so a reused build dir cannot keep a value
    # the target no longer names (UI-137, UI-96, PLG-134)
    defines = {"PANEL_SHADOW": 1, "PANEL_OVERSCROLL": 1, "PANEL_EPAPER": 1, "CAP_PYTHON_SESSION": 0, **(spec.get("defines") or {}),
               "PANEL_EXPERIMENTAL": int(experimental(env))}
    size_flags += "".join(f"-D{define}={value} " for define, value in defines.items())
    openeth = env.get("PLUG_LINK") == "openeth"
    if sim_build(spec, env):
        env = dict(env, PANEL_SIM="1")
        frags = ["sdkconfig.defaults", *board_frags, "sdkconfig.qemu"] + (["sdkconfig.openeth"] if openeth else []) \
            + SIM_TABLES.get(env.get("PLUG_TABLE", ""), [])
        geo = dict(spec.get("sim") or {})
        if "line_max" in geo:                    # a round page's LUMILANG line; bench .bss only, never on the board
            size_flags = re.sub(r"-DSIM_LINE_MAX=\d+ ", f"-DSIM_LINE_MAX={geo.pop('line_max')} ", size_flags)
        link = "".join(f"-DBOARD_{k.upper()}={v} " for k, v in geo.items())
    elif board_frags or openeth:
        if board_frags and env.get("PANEL_SIM") != "1":     # CMake tests DEFINED: PANEL_SIM=0 is still the bench
            env = dict(env)
            env.pop("PANEL_SIM", None)
        frags, link = ["sdkconfig.defaults", *board_frags] + (["sdkconfig.openeth"] if openeth else []), ""
    else:
        # No explicit -DSDKCONFIG_DEFAULTS: IDF applies sdkconfig.defaults plus sdkconfig.defaults.<chip>.
        return env, size_flags, "", ["sdkconfig.defaults", f"sdkconfig.defaults.{spec['chip']}"]
    if env.get("PANEL_DEBUG_LOGS") == "1":
        frags.append("sdkconfig.debug")
    link += ("-DCAP_TCP_LINK_OPENETH=1 " if openeth else "") + "-DSDKCONFIG_DEFAULTS='" + ";".join(frags) + "' "
    return env, size_flags, link, frags


def add_psram_plugins(resolved, target_record, target_name, environment):
    """The set with targets.json's `psram_plugins` resolved in when this is the target's PSRAM tier, said out
    loud either way; a no-PSRAM build leaves them out, so its image is what it was. @req PLG-102 @req PLG-103"""
    wanted = target_record.get("psram_plugins", [])
    if environment.get("PANEL_DEV_PYTHON", "") == "1":
        # @req DEV-49: the dev Python session, for a dev image only. A signing key means the image is published.
        if environment.get(SIGN_ENV):
            raise Refused("PANEL_DEV_PYTHON=1 with PANEL_OTA_KEY set: the dev Python session never goes into a "
                          "signed image (DEV-49); unset one of them")
        if not wanted or not psram_tier(target_record, environment):
            raise Refused(f"PANEL_DEV_PYTHON=1: {target_name} builds no PSRAM tier here, and the dev Python session "
                          f"needs one (DEV-49)")
        wanted = list(wanted) + ["dev-python"]
    if not wanted or set(wanted) <= set(resolved["requested"]):
        return resolved
    if not psram_tier(target_record, environment):
        print(f"plugc: {target_name} leaves out {', '.join(wanted)}: PSRAM-tier plugins, "
              f"and this is the no-PSRAM tier", flush=True)
        return resolved
    print(f"plugc: {target_name} composes {', '.join(wanted)} (targets.json psram_plugins)", flush=True)
    return resolve(sorted(set(resolved["requested"]) | set(wanted)))


def resolve_for_target(ids, target_name, environment=None):
    """The set as `target_name` builds it: resolve(), plus the target's PSRAM-tier plugins. What a set id, a
    version or a store channel names must come from here, or it names an image nobody built. @req PLG-103"""
    target_record = target(target_name)
    environment = os.environ if environment is None else environment
    return on_chip(add_psram_plugins(resolve(ids), target_record, target_name, environment), target_record, target_name)


def python_apps():
    """Every python app (PLG-103), {id: manifest}: a LumiLang document a panel announcing `python` is pushed,
    never a member of a set."""
    apps = {}
    for path in sorted(PLUGINS.glob("*/plugin.json")):
        manifest = json.loads(path.read_text())
        if manifest.get("kind") == "python":
            apps[manifest["id"]] = dict(manifest, dir=path.parent)
    return apps


def network_granted(manifest):
    """Whether `manifest` is a Python app granted the network, which runs only where the session worker is. @req PLG-124"""
    return manifest.get("kind") == "python" and bool((manifest.get("hardware") or {}).get("network"))


def gives_filter(nodes):
    """Whether one of `nodes` is a `.stream` that may be given a jq filter: any but xml's and one called with a list as it stands.
    @req PLG-193"""
    lists = {node.func for node in nodes if isinstance(node, ast.Call) and node.args and isinstance(node.args[0], (ast.List, ast.Tuple))}
    return any(isinstance(node, ast.Attribute) and node.attr == "stream" and node not in lists
               and "xml" not in (getattr(node.value, "attr", ""), getattr(node.value, "id", "")) for node in nodes)


NEWER_NAMES = {"storage", "raise_for_status", "casefold"}   # of PLG-205 to PLG-207, which came with `python-async`


def imports_newer(nodes):
    """Whether a script's syntax tree imports or names what came with `python-async`."""
    froms = [node for node in nodes if isinstance(node, ast.ImportFrom)]
    imported = {alias.name for node in nodes if isinstance(node, ast.Import) for alias in node.names} | {node.module for node in froms}
    named = {getattr(node, "attr", "") for node in nodes} | {alias.name for node in froms for alias in node.names}
    return bool(imported & {"asyncio", "time", "calendar", "datetime"} or named & NEWER_NAMES)


def needs_async(manifest):
    """Whether `manifest` is a Python app whose script has a coroutine, imports asyncio, time, calendar or datetime, gives
    json.stream() a filter, or names a part an older panel lacks (NEWER_NAMES): it also needs `python-async`, so that such
    a panel refuses the install by name. @req PLG-191 @req PLG-206"""
    if manifest.get("kind") != "python":
        return False
    nodes = list(ast.walk(ast.parse(((manifest.get("dir") or PLUGINS / manifest["id"]) / manifest["script"]).read_text())))
    waits = any(isinstance(node, (ast.AsyncFunctionDef, ast.Await, ast.AsyncFor, ast.AsyncWith)) for node in nodes)
    return waits or gives_filter(nodes) or imports_newer(nodes)


def python_app_parts(pid):
    """(manifest, document, script) of python app `pid`: the document led by the manifest's network grant,
    `{"hardware":{"network":"<sha256 of the script>"}}`; one that already holds `script` or `hardware` is refused.
    @req PLG-124"""
    app = python_apps().get(pid)
    if not app:
        raise Refused(f"no python app {pid!r} in plugin/plugins/")
    hardware = app.get("hardware") or {}
    other = sorted(set(hardware) - {"network"})
    if other:
        raise Refused(f"python app {pid!r} declares hardware {', '.join(other)}: a script reaches only the network")
    document = json.loads((app["dir"] / app["document"]).read_text())
    if "script" in document:
        raise Refused(f"python app {pid!r}: {app['document']} holds `script`, which is joined from {app['script']}")
    if "hardware" in document:
        raise Refused(f"python app {pid!r}: its document has a `hardware` member; the grant is the manifest's")
    script = (app["dir"] / app["script"]).read_text()
    if hardware.get("network"):   # python-host lends the grant led by this member, so it leads the stored document
        document = {"hardware": {"network": hashlib.sha256(script.encode()).hexdigest()}, **document}
    return app, document, script


def compact_json(value):
    """JSON with no spaces and UTF-8 kept: the bytes plug_bundle_join() reproduces on the panel. @req PLG-126"""
    return json.dumps(value, separators=(",", ":"), ensure_ascii=False).encode()


def python_app_bytes(pid):
    """What a panel is lent for python app `pid`: its document with its script as the top-level `script`,
    compact. @req PLG-103"""
    _, document, script = python_app_parts(pid)
    return compact_json({**document, "script": script})


def python_app_files(pid):
    """(role, name, bytes) of each file python app `pid`'s bundle holds, under the plugin's file names. @req PLG-126"""
    app, document, script = python_app_parts(pid)
    return [("manifest", "plugin.json", compact_json(json.loads((app["dir"] / "plugin.json").read_text()))),
            ("document", app["document"], compact_json(document)), ("script", app["script"], script.encode())]


def python_app_bundle(pid):
    """What the store sends and a panel stores for python app `pid`: an FMT-14 bundle of python_app_files(), each
    deflated where that is smaller. @req PLG-126"""
    if str(LUMILANGPACK) not in sys.path:
        sys.path.insert(0, str(LUMILANGPACK))
    import lumilangpack
    import lumibundle
    return lumibundle.pack([lumibundle.Entry(name, role, data, lumilangpack.codec_for(role, data, "auto"))
                         for role, name, data in python_app_files(pid)])


# @req CI-23 - PLUGC_LUMILANG_OBJECTS=1 makes `build` configure the set and compile only the `lumilang` component's own objects, for
# lvbase's chip figures and the panel job's 32-bit compile check. No image results.
LUMILANG_OBJECTS = "PLUGC_LUMILANG_OBJECTS"
LUMILANG_OBJECTS_TAIL = ("reconfigure && ninja -C {build} $(ninja -C {build} -t targets all"
                      " | grep -o '^esp-idf/lumilang/CMakeFiles/__idf_lumilang.dir/[^:]*[.]obj')")


def address_flags(board_target, environment, resolved=None):
    """(the SSDP and mDNS address flags, the size flags the board and set decide) of one build, as -D options for idf.py."""
    ssdp_flags = ""
    # SSDP_TARGET and MDNS_TARGET (host:port) move discovery to a unicast address the emulator's network reaches. @req PROV-2
    for variable, address, port_name, default_port in (("SSDP_TARGET", "CAP_SSDP_ADDR", "CAP_SSDP_PORT", 1900),
                                                       ("MDNS_TARGET", "MQTT_LINK_MDNS_ADDRESS", "MQTT_LINK_MDNS_PORT", 5353)):
        host, _, port = environment.get(variable, "").partition(":")
        if host:
            # SSDP takes a C string, so its quotes must survive the shell: -DCAP_SSDP_ADDR='"10.0.2.2"'; mDNS a number in host order.
            value = ("'" + '"' + host + '"' + "'" if variable == "SSDP_TARGET"
                     else f"0x{int.from_bytes(socket.inet_aton(host), 'big'):08X}u")
            ssdp_flags += f"-D{address}={value} -D{port_name}={port or default_port} "
    # Two sizes the board decides, passed on every build because both are
    # properties of the device rather than of whatever set is being composed:
    # how long a control line may be, and how much one frame carries.
    io_cap = board_target.get("agent_io_bytes", 2048)
    line_max = max(6144, ((io_cap + 2) // 3) * 4 + 64)
    size_flags = (f"-DNET_AGENT_IO_CAP={io_cap} "
                  f"-DSIM_LINE_MAX={line_max} ")
    if resolved is not None:
        size_flags += f"-DMQTT_LINK_VERB_STACK={control_stack(resolved['plugins'].values(), board_target['chip'])} "
    return ssdp_flags, size_flags


# @req DEV-54: mqtt-link's task on a plaintext broker, measured 2,752 B on esp32s3 glass, with DEV-21's 25 % margin;
# a chip it was not measured on keeps the size every verb fitted.
CONTROL_STACK_FLOOR = {"esp32s3": 6144}
CONTROL_STACK_UNMEASURED = 12288
VERB_CALL = re.compile(r"\bcap_control_register\s*\(")
SOURCE_COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)


def control_stack(plugins, chip):
    """The stack mqtt-link's task needs for the set's control verbs; refuses a verb-registering plugin that states none."""
    need = CONTROL_STACK_FLOOR.get(chip, CONTROL_STACK_UNMEASURED)
    for plugin in plugins:
        sources = [source for source in Path(plugin["dir"]).glob("*.c") if not source.name.startswith("test_")]
        if "control_stack" not in plugin and any(VERB_CALL.search(SOURCE_COMMENT.sub("", source.read_text(errors="replace"))) for source in sources):
            raise Refused(f"{plugin['id']} registers a control verb but its plugin.json states no control_stack (DEV-54)")
        need = max(need, plugin.get("control_stack", 0))
    return need


def build(res, name, tgt):
    """Resolve, generate, compile — and refuse an image that cannot be flashed.

    The budget check is the same idea as the dependency check one step later:
    a set that does not fit the target's app slot fails here, on a machine with
    a screen and a person in front of it, rather than as an OTA that a panel
    downloads and then cannot write. It runs twice — once from recorded costs
    before spending four minutes on a compile, and once against the linked
    image, because a prediction is not a measurement. The first check falls back to the
    target's own base-image floor (budget_floor) when nothing has been measured, so a target
    nobody ran `plugc measure` on still gets caught before the compile rather than after it.
    """
    spec = target(tgt)
    # Asked before a single file is generated, so an absent toolchain costs a
    # sentence rather than a set directory and a mystery. See "the toolchain".
    export = require_idf(f"the {tgt}/{name} build")
    size, how = budget_floor(res, tgt, spec)
    if size is not None:
        refuse_if_over(size, spec, tgt, how)

    setdir = SETS / tgt / name
    res = on_chip(add_psram_plugins(res, spec, tgt, os.environ), spec, tgt)   # namecheck: ok build()'s own parameter
    generate(res, setdir, tgt)

    version = restamp_if_stale(setdir, configured_version(res, tgt))
    env = dict(os.environ, PLUG_SET_VERSION=version)
    # Where SSDP discovery is meant to land. Unset it and a set searches the
    # real multicast group, which is right everywhere except the emulator,
    # where nothing carries multicast. The lab's responders used to listen on
    # SLIRP's host address as `espsim ssdp`; that tool and its fixtures were
    # deleted on 2026-09-04 (LAB-11 is `next`), so setting this today aims a
    # search at an address with nothing behind it. The knob stays because the
    # build-time choice is the mechanism and is worth keeping composable.
    ssdp_flags, size_flags = address_flags(spec, env, res)
    # Which link the set gets. On silicon that is the application's business
    # and this stays unset; in the emulator the OpenCores MAC is the only link
    # there is, and it costs a driver and an sdkconfig fragment that a set with
    # no networking plugins should not carry.
    env, size_flags, link_flags, frags_applied = sdk_selection(spec, env, size_flags)

    # @req HW-18 - the PSRAM tier, then signing, appended last so they win; only ever appended, so an
    # image's tier is read off the files it was handed. kconfgen fails on a missing name, hence the filter.
    key = signing_key(spec, env)
    extra = extra_fragments(spec, env, key, capability_fragments(res))
    if extra:
        frags_applied = [f for f in frags_applied if (HOST / f).exists()] + extra
        link_flags = re.sub(r"-DSDKCONFIG_DEFAULTS='[^']*' ", "", link_flags)
        link_flags += "-DSDKCONFIG_DEFAULTS='" + ";".join(frags_applied) + "' "
    # Said out loud on every build, because "which tier is this image" is a
    # question the artefact itself answers only in a post-build sdkconfig, and
    # the wrong answer is silent in both directions.
    print(f"plugc: {spec['chip']}/{name} builds the "
          f"{tier_name(frags_applied, spec)} tier "
          f"({PSRAM_ENV}={env.get(PSRAM_ENV) or 'unset, so psram_bytes decides'}"
          f"); sdkconfig fragments: {' '.join(frags_applied)}", flush=True)

    # A set keeps its own sdkconfig, and IDF only reads the defaults fragments
    # when it generates that file: once it exists, a value changed in
    # sdkconfig.defaults never reaches a set that was composed before the
    # change - confirmed against the ESP-IDF docs, not assumed: SDKCONFIG_DEFAULTS
    # "will be used when creating a new config from scratch, or when any new
    # config value hasn't yet been set" - never to update a value already
    # present. That is how a CONFIG_SPIRAM=n passed through SDKCONFIG_DEFAULTS lost outright to an
    # existing sdkconfig (MEA-1). So a set's sdkconfig is thrown away and
    # regenerated whenever the fragments it was built from have changed since -
    # which used to be decided by mtime and no longer is. mtime does not
    # survive a checkout reliably: `git checkout` stamps every file it writes
    # with the moment of checkout, and that stamp can land equal to or behind
    # an existing build directory's files depending on filesystem timestamp
    # resolution (ties are common on 1s-resolution filesystems - NFS, some
    # overlayfs configs) and clock skew on whatever machine is building - and a
    # strict mtime `>` compare reads a tie or a skew-inverted pair as "not
    # newer," silently keeping a stale sdkconfig with nothing in the build log
    # to say so. A content hash has no clock in it: it is stale only when the
    # fragments actually differ from what was last built, checkout timing and
    # filesystem resolution notwithstanding. Hashed over frags_applied, not
    # every fragment file that happens to exist on disk: setdir is reused for
    # a given <target>/<name>, and hashing a fixed universe regardless of
    # which subset this build actually selects would read two builds with a
    # different -DSDKCONFIG_DEFAULTS (PLUG_LINK=openeth toggled, say) as
    # identical whenever no file's own contents changed, and keep a stale
    # sdkconfig built under the other selection.
    sdk = setdir / "sdkconfig"
    stamp = setdir / ".sdkconfig.fragments.sha256"
    digest = fragments_digest(frags_applied, spec["chip"])
    if sdk.exists():
        old = stamp.read_text().strip() if stamp.exists() else None
        if old != digest:
            sdk.unlink()

    # -C names the project explicitly, and it is not decoration. These run
    # through `bash -lc`, and a login shell sources /etc/profile.d - which in
    # every lab cd's to the workspace root. That happens after
    # subprocess's cwd= has been applied and silently discards it, so idf.py
    # looked for a project in the repository root and refused with
    # "CMakeLists.txt not found in project directory", which reads as a broken
    # checkout rather than as a shell that moved. Naming the directory means
    # the build does not depend on where a profile decided to leave us.
    cmd = (f'{idf_prefix()}'
           f'idf.py -C {HOST} -B {setdir}/build '
           f'{ssdp_flags}'
           f'{size_flags}'
           f'{link_flags}{dump_flag(spec, env)}{framebench_flag(env)}{verify_key_flag(setdir, key, embedded_signer(key, env))}'
           f'-DIDF_TARGET={spec["chip"]} '
           f'-DEXTRA_COMPONENT_DIRS="{setdir}/components{debug_components(env)}" '
           f'-DSDKCONFIG={setdir}/sdkconfig '
           f'{LUMILANG_OBJECTS_TAIL.format(build=setdir / "build") if env.get(LUMILANG_OBJECTS) else "build"}')
    run_idf(cmd, env, export)
    if env.get(LUMILANG_OBJECTS):
        return setdir, version   # configured, and only the LumiLang component's objects compiled: nothing to sign or merge

    # The sdkconfig this build just produced (freshly generated, or kept
    # because the fragments above still hash the same) is now current. Record
    # what it was built from so the next build in this setdir can tell.
    stamp.write_text(digest)
    version = sign_both(setdir, key, env, image_version(res, tgt))
    refuse_if_over(app_bin(setdir).stat().st_size, spec, tgt, "linked")
    refuse_if_ram_under(setdir, tgt, spec, env)
    refuse_if_pool_in_dram(setdir, PSRAM_FRAGMENT in frags_applied)
    merge(setdir, spec["chip"])
    return setdir, version



def refuse_if_over(size, spec, tgt, how):
    # `size` is the whole image - the panel with the set linked in - both
    # when predicted (base archives plus the plugins' plus the overhead) and
    # when measured from the linked binary. So it is held against the slot,
    # not against the slot less the base: the base is already inside it.
    # Subtracting it again refused a 1.6 MB image from a 3 MB slot on
    # esp32s3, and would have refused every image on esp32. base_app_bytes
    # is still shown, as the part of the image that is not the set.
    budget = spec["app_slot_bytes"]
    if size <= budget:
        return
    raise Refused(
        f"this set does not fit {tgt}.\n"
        f"  app slot          {spec['app_slot_bytes']:>9}\n"
        f"  of which the panel alone is about {spec.get('base_app_bytes', 0)}\n"
        f"  this set ({how}) {size:>9}\n"
        f"  over by           {size - budget:>9}\n"
        f"  A set is one image. Drop a plugin, or build it for a bigger board.")


def merge(setdir, chip):
    """Bootloader + partition table + app as one raw flash image.

    QEMU wants a single backing file for the emulated SPI flash, not the three
    binaries `idf.py flash` writes at their offsets. tools/espsim.py does this
    for a project built in the ordinary place; a composed set is built into its
    own directory, so it does it here instead and espsim is left alone. Every
    firmware in this repo is driven by one harness and that is worth keeping.
    """
    require_idf("the flash image merge")
    build_dir = setdir / "build"
    # esptool v4 called it merge_bin; v5 renamed it merge-bin.
    for sub in ("merge_bin", "merge-bin"):
        cmd = (f"python -m esptool --chip {chip} {sub} --format raw "
               f"-o {build_dir}/flash_image.bin --flash_mode dio "
               f"--flash_size 4MB --flash_freq 80m --fill-flash-size 4MB "
               f"@flash_args")
        # The cd is in the command rather than in cwd= for the same reason
        # -C is passed to idf.py above: `bash -lc` sources the profile, the
        # lab profiles cd to the workspace root, and that lands after cwd= has
        # been applied. @flash_args is relative to the build directory, so a
        # shell that moved turns into "No such file or directory: flash_args"
        # at the very end of a four-minute build.
        r = subprocess.run(
            ["bash", "-lc",
             f'{idf_prefix()}cd "{build_dir}" && {cmd}'],
            cwd=str(build_dir), capture_output=True, text=True)
        if r.returncode == 0:
            return
        if r.returncode == IDF_EXIT:
            raise Refused("the toolchain could not be sourced, so esptool was "
                          "never run and no flash image was merged. export.sh "
                          "said:\n" + r.stdout + r.stderr)
    raise Refused("could not merge the flash image:\n" + r.stdout + r.stderr)


def app_bin(setdir):
    return setdir / "build" / f"{HOST.name}.bin"


def cmd_targets(a):
    for name, spec in sorted(targets().items()):
        # What the plugins may add on top of the panel; the image itself is
        # held against the slot (refuse_if_over).
        budget = spec["app_slot_bytes"] - spec.get("base_app_bytes", 0)
        print(f"{name:<9} flash {spec['flash_bytes']:>9}  "
              f"app slot {spec['app_slot_bytes']:>8} x{spec['slots']}  "
              f"base app {spec.get('base_app_bytes', 0):>8}  "
              f"room for plugins {budget:>8}  psram {spec['psram_bytes']}")
        print(f"          {spec['note']}")
    return 0


def activate(tgt, name):
    """Point panel/build at this set's build directory.

    tools/espsim.py looks for build/flash_image.bin in the project and knows
    nothing about sets. A symlink is cheaper than teaching it, and it keeps one
    harness across every firmware in this repo.
    """
    link = HOST / "build"
    if link.is_symlink():
        link.unlink()
    elif link.exists():
        shutil.rmtree(link)
    link.symlink_to(SETS / tgt / name / "build")


# --------------------------------------------------------------------------
# trust
# --------------------------------------------------------------------------
# @req PLG-34
#
# Two questions a person is entitled to ask before installing something, and
# they sit on different axes:
#
#   can it reach my network?      derived here, from `requires`
#   is something wrong with it?   declared in the manifest's `defects`
#
# The first is derived on purpose and the manifest schema refuses to let it be
# written. `requires` is already the composer's input, already resolved below,
# and already held against a plugin's own #includes by
# plugin/test/test_boundaries.py - so a tag computed from it moves when the
# code moves. It cannot be omitted on the plugin that gained a socket, left
# behind on the plugin that lost one, or set to the flattering value by whoever
# would rather not carry it. A security tag that can be wrong in the reassuring
# direction is worse than no tag, because it is believed.
#
# REACH is the one judgement nothing can derive: what a capability lets a
# plugin address. It is a decision about the fleet's trust model rather than a
# fact about any plugin, it is made once per capability, and it is kept on one
# screen - rather than a `reach` field spread over ten capability.json files -
# because the ten answers are only defensible next to each other. Whether
# `store` is safer than `https` is a comparison, and a comparison wants one
# page. test_boundaries.py refuses a capability that is not classified here, so
# a new one costs a decision rather than a default.

REACH = {
    # @req PLG-104 @req PLG-105
    "i2c":     ("none",
                "The parts wired to a bus the board file lends plugins, at the "
                "addresses the manifest's `hardware` grant names - which the "
                "store shows beside this. No socket, no host, no network."),
    "uart":    ("none",
                "The UARTs the board file lends plugins, at a granted baud. "
                "No socket and no host; whatever is wired to it is the board "
                "owner's, and the manifest's `hardware` grant says so on install."),
    # @req PLG-184
    "reading": ("none",
                "Hands a sensor reading to the panel, which sends it to its own "
                "server on up/env beside the board's sensors. It opens nothing "
                "and names no host."),
    "control": ("none",
                "Answers verbs the panel's own control channel delivers and "
                "writes to the console strip. It opens nothing and names no "
                "host: the channel already exists and this is a handler on it."),
    "keep":    ("none",
                "A key/value namespace in flash, derived from the plugin's id. "
                "Storage, not a socket."),
    # @req SEC-67
    "secret":  ("none",
                "What a person stored for one Python app to sign in with, kept "
                "in flash. It opens nothing: `python` sends it, to the one "
                "address the person named."),
    # @req PLG-109 @req PLG-110
    "ble":     ("lan",
                "Listens for BLE advertisements within radio range for at most "
                "30 s a scan, which lists the phones, wearables and sensors "
                "around the panel, the neighbours' included: the claim `ssdp` "
                "makes about the house, made about the room. It connects only to "
                "the device and services the manifest's `hardware` grant names, "
                "reads and writes them, and never pairs."),
    # @req NET-6
    "network": ("none",
                "The panel's own address, subnet mask and gateway, read from its "
                "own interface. It opens no socket and sends nothing."),
    # @req NET-8
    "neighbours": ("lan",
                   "An ARP request to each address of the panel's own subnet (a /24 at widest), then a connect-and-close "
                   "of eight fixed ports on the hosts that answered: it lists the devices in somebody's home with "
                   "their MAC addresses, the claim `ssdp` makes about what announces itself, made about what "
                   "does not. It takes no target and no port, cannot leave the segment (ARP does not route), "
                   "reads and writes no byte, and is bounded in hosts, time and count. Kept apart from `network`, "
                   "which sends nothing."),
    "ident":   ("none",
                "The panel's own key and certificate in NVS. It opens no socket; "
                "the one hook hands both to a transport that already exists."),
    "time":    ("fixed",
                "The wall clock and whether it can be trusted. One UDP "
                "exchange with a server compiled into the image, started by "
                "the panel; a plugin names no host and gets no socket, and "
                "the only thing it can cause is a request the panel would "
                "have made anyway. `fixed` and not `none` because a request "
                "does leave the board - the same line `store` is on, and for "
                "the same reason: a capability that addresses one fixed thing "
                "is not a way onto somebody's network, but it is not nothing "
                "either."),
    "python":  ("none",
                "Runs a document's script against that document's own state. "
                "It imports nothing but `lumilang` and `math`, opens no file or "
                "socket, and its one way out is an emit the document could "
                "already send."),
    "plugins": ("fixed",
                "Lists, removes, and asks for the plugin modules on this "
                "board's own persistent storage. Two of the three never leave "
                "the device at all; the ask publishes one line on this board's "
                "own up/ topic, on the broker compiled into the image - a "
                "plugin names no host and gets no socket, exactly the line "
                "`store` and `time` sit on. What it *can* do to the device is "
                "larger than either, and that is a different question from "
                "reach: removing a plugin is destructive and asking for one "
                "invites unsigned code, which is why the removal is bounded to "
                "what an approved push put there and the push that answers an "
                "ask is refused by DEV-14's own per-board approval, unchanged."),
    "store":   ("fixed",
                "Reads and changes which set this panel follows. The origin is "
                "compiled into the image (panel/main/store_url.h) and this "
                "capability downloads nothing - it cannot be pointed at an "
                "arbitrary host, which is exactly the line: a capability that "
                "addresses one fixed thing is not a way onto somebody's "
                "network."),
    "ssdp":    ("lan",
                "M-SEARCH on the local segment. Multicast to 239.255.255.250, "
                "which a router does not forward - so it sees the house and "
                "cannot leave it. That is a smaller claim than `any` and a "
                "real one: it enumerates the devices in somebody's home."),
    "wol":     ("lan",
                "One magic packet as a UDP broadcast to the segment. Nothing "
                "is received and nothing is read back, but a broadcast is "
                "still traffic on the user's own network."),
    "tcp":     ("any",
                "Outbound stream sockets and a reachability probe, to whatever "
                "host and port the plugin names. The television in the room "
                "and a server in another country are the same call."),
    "tls":     ("any",
                "The same sockets with the bundled root store in front of "
                "them. Authentication is not containment: it says who "
                "answered, not who may be asked."),
    "https":   ("any",
                "A request to a caller-supplied URL. This is the judgement "
                "call in the table and it was made deliberately: the plugin "
                "manager uses it to fetch the store and a remote may "
                "use it against a television in the room, and one capability "
                "cannot tell those apart. So the tag follows what the "
                "capability *permits*, not what today's callers happen to do - "
                "and the app that installs other apps carrying the tag is the "
                "honest outcome rather than the awkward one."),
    "websocket": ("any",
                  "A socket held open against a caller-supplied URL. Same "
                  "reach as https, for longer."),
}

# Ordered weakest to strongest. A plugin's reach is the strongest of its
# capabilities', because that is the one that decides what it can do.
REACH_RANK = ["none", "fixed", "lan", "any"]

# Where "untrusted" begins. `lan` and `any` are both untrusted and they are not
# the same fear - "it can reach the devices in my home" and "it can reach
# anything it names" are different sentences to a person, and the store says
# whichever is true. That is why reach is a class of four and not a boolean:
# one tag, and the reason travels with it.
UNTRUSTED_FROM = "lan"


def worse(a, b):
    return a if REACH_RANK.index(a) >= REACH_RANK.index(b) else b


def cap_reach(cap, index, plugins, seen=None):
    """What one capability lets a plugin address, and why.

    A capability published by a *plugin* is not in REACH and must not be: its
    reach is whatever its owner's own capabilities reach, so upnp.av is `any`
    because upnp-av holds ssdp and https - and it would stop being so the day
    that plugin stopped. Deriving it keeps the two from disagreeing, and keeps
    a plugin from grading the capability it publishes.
    """
    if cap in REACH:
        return REACH[cap]
    seen = seen or set()
    if cap in seen:
        return ("none", "")
    seen.add(cap)
    for o in index.get(cap, []):
        owner = o.get("owner")
        if owner and owner in plugins:
            r = "none"
            for req in plugins[owner].get("requires", []):
                r2, w2 = cap_reach(req["cap"], index, plugins, seen)
                if worse(r, r2) == r2 and r2 != r:
                    r = r2
            held = ", ".join(sorted(q["cap"]
                                    for q in plugins[owner].get("requires", [])))
            if r != "none":
                return (r, f"published by {owner}, which holds {held}.")
            return (r, f"published by {owner}, which asks for nothing that reaches.")
    return ("none", "")


def plugin_reach(pid, plugins, index):
    """{cap: (reach, why)} over this plugin's capability closure.

    The closure and not the direct list: under PLG-1 everything in a set is
    linked into one address space, so a plugin that pulls in upnp-av has
    ssdp and https in its image whether or not it names them. What a person is
    being told is what the thing they install can do.
    """
    out, todo, seen = {}, list(plugins[pid].get("requires", [])), set()
    while todo:
        req = todo.pop()
        cap = req["cap"]
        if cap in seen:
            continue
        seen.add(cap)
        out[cap] = cap_reach(cap, index, plugins, set())
        for o in index.get(cap, []):
            if o.get("owner") and o["owner"] in plugins:
                todo += plugins[o["owner"]].get("requires", [])
    return out


def untrusted(pid, plugins, index):
    """The capabilities that make this plugin untrusted, strongest first.

    An empty list is the whole statement: this plugin cannot open anything.
    """
    floor = REACH_RANK.index(UNTRUSTED_FROM)
    rs = plugin_reach(pid, plugins, index)
    hits = [(c, r, w) for c, (r, w) in rs.items() if REACH_RANK.index(r) >= floor]
    return sorted(hits, key=lambda h: (-REACH_RANK.index(h[1]), h[0]))


def defects(p, severity=None):
    ds = p.get("defects", [])
    return [d for d in ds if severity is None or d["severity"] == severity]


def tags(pid, plugins, index):
    """The store's tags for one plugin, derived from everything above.

    Nothing here is read from a field of the same name; see the manifest
    schema's `untrusted` property for why that is the point.
    """
    p, out = plugins[pid], []
    if defects(p, "blocks"):
        out.append("broken")
    elif defects(p, "degrades"):
        out.append("flawed")
    if untrusted(pid, plugins, index):
        out.append("untrusted")
    return out


def set_trust(ids, plugins, index):
    """A set's tags, and which member earned each one.

    The unit a person installs is a set, not a plugin (PLG-1), so the set shows
    the worst of what it contains and names the plugin responsible. A set
    containing one broken plugin is not a clean set, and saying so before the
    OTA is cheaper than after it.
    """
    broken, flawed, reach = [], [], {}
    for pid in sorted(ids):
        p = plugins[pid]
        for d in defects(p, "blocks"):
            broken.append((pid, d))
        for d in defects(p, "degrades"):
            flawed.append((pid, d))
        for cap, r, why in untrusted(pid, plugins, index):
            reach.setdefault(cap, (r, why))
    t = []
    if broken:
        t.append("broken")
    elif flawed:
        t.append("flawed")
    if reach:
        t.append("untrusted")
    return {"tags": t, "broken": broken, "flawed": flawed,
            "reach": dict(sorted(reach.items(),
                                 key=lambda kv: (-REACH_RANK.index(kv[1][0]), kv[0])))}


def unclassified(index, plugins):
    """Capabilities REACH does not answer for and cannot derive.

    The check that keeps the table from silently defaulting: a capability
    nobody classified would otherwise read as `none`, which is the answer that
    needs the least thought and is wrong most expensively.
    """
    out = []
    for cap in sorted(index):
        if cap in REACH:
            continue
        if any(o.get("owner") for o in index[cap]):
            continue        # published by a plugin: derived from its owner
        out.append(cap)
    return out


def trust_rows(plugins, index):
    return [(pid, tags(pid, plugins, index),
             untrusted(pid, plugins, index), plugins[pid].get("defects", []))
            for pid in sorted(plugins)]


def cmd_trust(a):
    """Print what every plugin can reach and what is knowingly wrong with it.

    The last two lines are the ones CI exists to print. A budget nobody prints
    is a budget nobody defends (PLAB-4), and the same is true of a count of
    known defects: printed on every run it can only fall deliberately, and a
    diff that raises it has to say so.
    """
    caps, plugins, index = load()

    if a.reach:
        # The judgements, on one page, which is the reason they live in one
        # dict rather than in ten capability.json files. Arguing that `store`
        # is safer than `https` is a comparison, and a comparison wants to be
        # read side by side.
        for cap in sorted(REACH, key=lambda c: (REACH_RANK.index(REACH[c][0]), c)):
            r, why = REACH[cap]
            print(f"{cap:<11} {r:<6} {why}")
        derived = [c for c in sorted(index) if c not in REACH]
        for cap in derived:
            r, why = cap_reach(cap, index, plugins)
            print(f"{cap:<11} {r:<6} derived - {why}")
        return 0

    missing = unclassified(index, plugins)
    if missing:
        print("refused: no reach is classified for " + ", ".join(missing)
              + " (plugin/plugc.py REACH)", file=sys.stderr)
        return 2

    if a.ids:
        res = resolve(a.ids)
        st = set_trust(res["plugins"], plugins, index)
        print("set      " + " ".join(sorted(a.ids)))
        print("tags     " + (", ".join(st["tags"]) or "none"))
        for cap, (r, _) in st["reach"].items():
            print(f"  reach  {cap:<10} {r}")
        if st["reach"]:
            worst = max(st["reach"].values(),
                        key=lambda rw: REACH_RANK.index(rw[0]))[0]
            caps = ", ".join(st["reach"])
            print("  says   " + ("Can open connections to any host it names, "
                                 f"on your network or off it ({caps})."
                                 if worst == "any" else
                                 f"Can reach devices on your local network "
                                 f"({caps})."))
        for pid, d in st["broken"] + st["flawed"]:
            print(f"  {d['severity']:<8} {pid:<15} {d['rule']}: {d['what']} "
                  f"(#{d['issue']}, {d['since']})")
        # The exclusions, explaining themselves. The shipped set stays a list
        # somebody chose - see the note under `plugc trust` in plugin/DESIGN
        # terms and issue #51's argument for the four - but a list nobody
        # holds against the tree drifts from it, and the comment that used to
        # carry the reasoning could not be run. This prints every app plugin
        # the set does not carry beside what is known about it, so a plugin
        # that is out for a reason and a plugin that is out by oversight look
        # different.
        out = [pid for pid in sorted(plugins)
               if plugins[pid]["kind"] == "app" and pid not in res["plugins"]]
        if out:
            print("not in this set")
            for pid in out:
                t = ", ".join(tags(pid, plugins, index)) or "-"
                d = plugins[pid].get("defects") or [{}]
                print(f"  {pid:<16} {t:<22} "
                      + (f"{d[0]['rule']}: {d[0]['what'][:60]}"
                         if d[0] else "nothing declared - out by choice"))
        return 2 if "broken" in st["tags"] else 0

    for pid, t, u, ds in trust_rows(plugins, index):
        print(f"  {pid:<16} {', '.join(t) or '-':<22} "
              + (", ".join(f"{c}:{r}" for c, r, _ in u) or "reaches nothing"))
        for d in ds:
            print(f"        {d['severity']:<9} {d['rule']}: {d['what']} "
                  f"(#{d['issue']}, {d['since']}, check {d['check']})")

    # The totals first, and unconditionally. A run that fails is exactly the
    # run whose count somebody wants to see, so printing it after a `return 1`
    # would hide it on the day it mattered.
    blocks = sum(len(defects(p, "blocks")) for p in plugins.values())
    degrades = sum(len(defects(p, "degrades")) for p in plugins.values())
    n_un = sum(1 for pid in plugins if untrusted(pid, plugins, index))
    print(f"\ndefects: {blocks + degrades} declared in {len(plugins)} plugins "
          f"- {blocks} blocking, {degrades} degrading")
    print(f"untrusted: {n_un} of {len(plugins)} plugins can reach a network")

    if a.issue_states:
        stale = check_issue_states(plugins, json.loads(
            Path(a.issue_states).read_text()))
        for line in stale:
            print("\nFAIL " + line)
        if stale:
            return 1
    return 0


def check_issue_states(plugins, states):
    """Every declared defect's issue is still open, or the entry is stale.

    The staleness oracle for a `manual` entry, which by definition nothing here
    can re-run. It is what makes the required issue number load-bearing rather
    than decorative: closing the issue is how a person retires the entry, and
    forgetting to retire it fails the next run.

    `states` is {"59": "open", ...}. CI produces it with one API call; a file
    rather than a fetch so this stays runnable, and testable, offline.
    """
    bad = []
    for pid in sorted(plugins):
        for d in plugins[pid].get("defects", []):
            s = states.get(str(d["issue"]))
            if s is None:
                bad.append(f"{pid} declares a defect against #{d['issue']}, "
                           f"which is not an issue in this repository.")
            elif s != "open":
                bad.append(f"{pid} declares a defect against #{d['issue']}, "
                           f"which is {s}. Either the defect is fixed and the "
                           f"entry goes, or the issue was closed too early.")
    return bad


# --------------------------------------------------------------------------
# commands
# --------------------------------------------------------------------------

# --------------------------------------------------------------------------
# cost
# --------------------------------------------------------------------------
#
# A budget you can only check after a four-minute link is not a budget, it is a
# post-mortem. So every build records what it cost, per component archive, and
# a set is predicted by taking the *union* of the archives its plugins pull in
# rather than the sum of their totals. The union is the whole point: mbedTLS
# appears in that set once no matter how many plugins asked for TLS, which is
# the sharing claim expressed as arithmetic instead of as a hope.


def costs():
    return json.loads(COSTS.read_text()) if COSTS.exists() else {}


def component_sizes(setdir):
    """Per-archive flash bytes, from the linker's own accounting."""
    require_idf("the per-archive size report")
    cmd = (f'{idf_prefix()}'
           f'idf.py -C {HOST} -B {setdir}/build size-components --format json')
    r = subprocess.run(["bash", "-lc", cmd], cwd=str(HOST),
                       capture_output=True, text=True)
    # An unreadable report is {} - a build directory that was never built is a
    # real and expected answer here. A toolchain that could not be sourced is
    # not: it would report every archive as absent and every cost as zero,
    # which is a comfortable number of no origin at all.
    if r.returncode == IDF_EXIT:
        raise Refused("the toolchain could not be sourced, so idf.py never "
                      "ran and there is no size report to read - not an empty "
                      "one. export.sh said:\n" + r.stderr)
    body = r.stdout[r.stdout.index("{"):] if "{" in r.stdout else "{}"
    try:
        raw = json.loads(body)
    except ValueError:
        return {}
    return {k: v.get("flash_total", 0) for k, v in raw.items()
            if isinstance(v, dict)}


# --------------------------------------------------------------------------
# internal RAM, per archive
# --------------------------------------------------------------------------
#
# @req MEA-1
#
# Flash is spacious (16 MB on esp32s3); the internal D/IRAM a real target
# links against is not - CLAUDE.md's "Internal RAM is scarce" and
# RAM-MEASURING.md are the doctrine and the worked methodology this
# function and `plugc ram` automate the first (static) leg of. It exists
# because three separate investigation agents independently re-derived the
# same `idf.py size-components` reading-off-a-link-map technique from
# scratch in one night (the MQTT memory-fit study), each at the cost of
# a real lab session - the same shape of waste PLG-1's per-archive flash
# table already exists to avoid for flash.
#
# `component_sizes()` above reads `--format json`, which v6.1's `idf_size`
# rejects outright (`Invalid value for '--format': 'json' is not one of
# 'default', 'text', 'csv', 'json2', 'tree', 'raw'`) - a toolchain-shaped
# tool breakage in the same family as the four CLAUDE.md already names, just
# never exercised by anything that runs in CI, so nothing caught it. `json2`
# is the replacement and is richer: it carries a `memory_types` breakdown
# per archive rather than one flash total, which is what this needs and
# `component_sizes()` does not. Kept separate rather than folded into that
# function so a caller that only ever wanted flash keeps the cheaper, older
# path IDF's own default report still is.
def _idf_size_report(setdir, subcmd, what):
    """Run `idf.py <subcmd> --format json2` against a build directory and
    return the parsed report, or None if there was nothing to parse.

    Shared by component_diram() (subcmd `size-components`, per-archive) and
    whole_image_diram_free() (subcmd `size`, whole-image), below and near
    ceilings() respectively - same subprocess/toolchain/JSON-extraction
    shape, differing only in which idf.py subcommand produces the report.
    What "nothing to parse" means is left to the caller: component_diram()
    treats a build that never happened as {} (a real, expected answer, not
    a refusal); whole_image_diram_free() is only ever called after a real
    build already exists, so it raises on None instead.
    """
    require_idf(what)
    cmd = (f'{idf_prefix()}'
           f'idf.py -C {HOST} -B {setdir}/build {subcmd} --format json2')
    r = subprocess.run(["bash", "-lc", cmd], cwd=str(HOST),
                       capture_output=True, text=True)
    if r.returncode == IDF_EXIT:
        raise Refused("the toolchain could not be sourced, so idf.py never "
                      f"ran and there is no {what} to read - not an empty "
                      "one. export.sh said:\n" + r.stderr)
    i = r.stdout.find("{")
    if i < 0:
        return None
    try:
        raw, _end = json.JSONDecoder().raw_decode(r.stdout[i:])
    except ValueError:
        return None
    return raw


def component_diram(setdir):
    """Per-archive internal-RAM bytes (`.dram0.bss` + `.dram0.data`, IDF's
    own `DIRAM` memory type), from a real build's link map.

    This is exactly the pool `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)`
    draws from, before a single dynamic allocation happens - PSRAM is a
    disjoint memory type nothing in this tree places static data in (HW-14),
    so DIRAM here never silently includes it. Keyed by the archive's path
    exactly as `idf_size` reports it (relative to the build directory for
    most components, absolute for a few prebuilt ones) rather than by its
    bare filename: two different archives can share one (`libmbedtls.a`
    links once from `esp-idf/mbedtls/` and once from the vendored
    `esp-idf/mbedtls/mbedtls/library/` tree), and collapsing them by name
    would silently sum the wrong two rows into one.
    """
    # Same distinction as component_sizes(): no build is {}, no toolchain is a
    # refusal. A DIRAM delta of zero because nothing could be measured reads
    # exactly like a DIRAM delta of zero because nothing moved.
    raw = _idf_size_report(setdir, "size-components",
                           "the per-archive internal-RAM report")
    if raw is None:
        return {}
    out = {}
    for path, v in raw.items():
        if not isinstance(v, dict):
            continue
        out[path] = v.get("memory_types", {}).get("DIRAM", {}).get("size", 0)
    return out


def predict(res, tgt):
    """Predicted image size, or None if nothing has been measured yet."""
    c = costs().get(tgt)
    # "archives" and not merely "base": plugc closure records a base image
    # size without the per-archive breakdown, because it measures whole images
    # rather than running size-components on each. A prediction needs the
    # breakdown, and half of one is worse than none.
    if not c or "archives" not in c.get("base", {}):
        return None
    archives = dict(c["base"]["archives"])
    for pid in res["plugins"]:
        for name, size in c.get("plugins", {}).get(pid, {}).get("archives", {}).items():
            archives[name] = size
    overhead = c["base"]["image_bytes"] - sum(c["base"]["archives"].values())
    return sum(archives.values()) + overhead


def budget_floor(resolved_set, target_id, target_entry):
    """The pre-compile size to hold against the app slot, and why. @req PLG-4
    PLG-4 promises that refusal before anything is built, on every target, not only a measured one.

    A real prediction when `plugc measure` has run for this target; otherwise the target's own
    base-image floor (plugins only add bytes, so a base that already overflows means every set
    does too) - the one figure a target always carries, measured or not. (None, None) when
    neither exists.
    """
    predicted = predict(resolved_set, target_id)
    if predicted is not None:
        return predicted, "predicted from measured costs"
    if target_entry.get("base_app_bytes"):
        return target_entry["base_app_bytes"], "the base image alone, no plugins, last measured"
    return None, None


def record(tgt, base_setdir, base_size, per_plugin):
    """Write measured costs back into the manifests and into costs.json.

    Two audiences. costs.json carries archive-level detail because that is what
    the prediction arithmetic needs; the manifest carries the two numbers a
    person asks for — what this plugin's own code costs, and what it costs
    including everything it drags in. Both are generated. Neither is a hand
    estimate, because a hand estimate of flash is always wrong and always low.
    """
    c = costs()
    base_archives = component_sizes(base_setdir)
    entry = c.setdefault(tgt, {})
    entry["base"] = {"image_bytes": base_size, "archives": base_archives}
    entry.setdefault("plugins", {})

    for pid, (setdir, size) in per_plugin.items():
        arch = component_sizes(setdir)
        added = {k: v for k, v in arch.items()
                 if k not in base_archives or v != base_archives.get(k)}
        entry["plugins"][pid] = {"closure_bytes": size - base_size,
                                 "archives": added}
        manifest = PLUGINS / pid / "plugin.json"
        m = json.loads(manifest.read_text())
        own = arch.get(f"lib{m['component']}.a", 0)
        cost = m.setdefault("cost", {})
        cost[tgt] = {"own_bytes": own, "closure_bytes": size - base_size,
                     "measured": "idf.py size-components"}
        manifest.write_text(json.dumps(m, indent=2) + "\n")

    COSTS.write_text(json.dumps(c, indent=2, sort_keys=True) + "\n")


def cmd_list(a):
    caps, plugins, index = load()
    print("capabilities")
    for cap in sorted(index):
        for o in index[cap]:
            src = f"plugin {o['owner']}" if o["owner"] else "firmware"
            print(f"  {cap:<10} {o['version']:<8} {src:<20} "
                  f"{len(o['exposes'])} function(s)")
    print("\nplugins")
    for pid in sorted(plugins):
        p = plugins[pid]
        needs = ", ".join(f"{r['cap']} {r['range']}" for r in p.get("requires", [])) or "-"
        # Derived on the spot rather than read from a field, which is the
        # whole of PLG-34: `plugc list` and the store cannot disagree because
        # neither of them is holding a copy. `plugc trust` says why.
        t = ", ".join(tags(pid, plugins, index))
        print(f"  {pid:<15} {p['version']:<8} {p['kind']:<8} "
              f"{('[' + t + ']') if t else '':<22} needs {needs}")
    return 0


def cmd_resolve(a):
    try:
        res = resolve_for_target(a.ids, a.target)
        spec = target(a.target)
    except Refused as e:
        print(f"refused: {e}", file=sys.stderr)
        return 2
    print(f"target   {a.target}  ({spec['chip']}, app slot {spec['app_slot_bytes']} bytes)")
    print(f"set      {set_id(res, a.target)}")
    print(f"canon    {canonical(res, a.target)}")
    print(f"version  {image_version(res, a.target)}")
    print("plugins")
    for p in sorted(res["plugins"].values(), key=lambda p: (p["kind"] != "library", p["id"])):
        why = "requested" if p["id"] in res["requested"] else "pulled in"
        print(f"  {p['id']:<15} {p['version']:<8} {p['kind']:<8} {why}")
    print("capabilities")
    for cap, o in sorted(res["caps"].items()):
        src = f"plugin {o['owner']}" if o["owner"] else "firmware"
        print(f"  {cap:<10} {o['version']:<8} {o['component']:<12} {src}")
    print("components  " + " ".join(res["order"]))
    # @req PLG-34 - a resolution that says which components link but not that
    # one of them is known not to work is a resolution missing the useful half.
    _, plugins, index = load()
    st = set_trust(res["plugins"], plugins, index)
    print("tags        " + (", ".join(st["tags"]) or "none"))
    for cap, (r, _why) in st["reach"].items():
        print(f"  reach     {cap:<10} {r}")
    for pid, d in st["broken"] + st["flawed"]:
        print(f"  {d['severity']:<9} {pid:<15} {d['rule']}: {d['what']} "
              f"(#{d['issue']}, {d['since']})")
    return cmd_budget(a, res)


def cmd_budget(a, res=None):
    try:
        res = res or resolve(a.ids)
        spec = target(a.target)
    except Refused as e:
        print(f"refused: {e}", file=sys.stderr)
        return 2
    p = predict(res, a.target)
    # The prediction is a whole image (see refuse_if_over), so the slot is
    # what it is held against.
    budget = spec["app_slot_bytes"]
    if p is None:
        print(f"budget   {budget} bytes on {a.target}; nothing measured yet "
              f"(run `plugc measure --target {a.target}`)")
        return 0
    print(f"budget   {p} predicted of {budget} available on {a.target} "
          f"({'fits' if p <= budget else 'DOES NOT FIT'})")
    return 0 if p <= budget else 2


def cmd_build(a):
    from labcpu import warning  # past the lab's daily CPU budget: say so, refuse nothing
    over = warning()
    if over:
        print(over, file=sys.stderr)
    try:
        res = resolve_for_target(a.ids, a.target)
        # @req PLG-34
        # The declaration is what makes this possible: a plugin nobody has
        # looked at builds, and a plugin somebody has decided is broken does
        # not - which is the opposite of the usual arrangement, and is the
        # point. Shipping a tile that does nothing is worse than shipping one
        # fewer tile (#51), and this is that judgement enforced rather than
        # kept in a workflow comment. --allow-broken exists so that a person
        # can still build one to work on it.
        blocked = [(p["id"], d) for p in sorted(res["plugins"].values(),
                                                key=lambda p: p["id"])
                   for d in defects(p, "blocks")]
        if blocked and not a.allow_broken:
            raise Refused(
                "; ".join(f"{pid} is broken - {d['rule']}: {d['what']} "
                          f"(#{d['issue']}, since {d['since']})"
                          for pid, d in blocked)
                + ". Build it anyway with --allow-broken.")
        name = a.name or set_id(res, a.target)
        setdir, version = build(res, name, a.target)
    except Refused as e:
        print(f"refused: {e}", file=sys.stderr)
        return 2
    if os.environ.get(LUMILANG_OBJECTS):
        print(f"compiled the LumiLang objects for {a.target}: {setdir / 'build'}")
        return 0
    size = app_bin(setdir).stat().st_size
    if a.target == DEFAULT_TARGET:
        activate(a.target, name)
    from labclean import trim_sets  # one set built: older sets build/ trees are regenerable disk
    trim_sets()
    print(f"built {name} for {a.target}: {version}  {size} bytes  -> {app_bin(setdir)}")
    return 0


# The sets the size table in plugin/DESIGN.md is made of. Kept here rather than
# in a shell script so the numbers can be regenerated by one command.
MEASURE = [
    ("base", []),
    ("sonos", ["sonos-remote"]),
    ("dlna", ["dlna-renderer"]),
    ("pair", ["sonos-remote", "dlna-renderer"]),
]


def cmd_measure(a):
    sizes, dirs = {}, {}
    for name, ids in MEASURE:
        res = resolve(ids)
        setdir, version = build(res, name, a.target)
        sizes[name] = app_bin(setdir).stat().st_size
        dirs[name] = setdir
        print(f"{name:<8} {version:<20} {sizes[name]:>9} bytes  "
              f"{' '.join(ids) or '(no plugins)'}")

    base, a_, b_, ab = (sizes["base"], sizes["sonos"], sizes["dlna"], sizes["pair"])
    spec = target(a.target)
    budget = spec["app_slot_bytes"] - spec.get("base_app_bytes", 0)
    print()
    print(f"{'sonos-remote alone costs':<34} {a_ - base:>9}")
    print(f"{'dlna-renderer alone costs':<34} {b_ - base:>9}")
    print(f"{'both, if nothing were shared':<34} {(a_ - base) + (b_ - base):>9}")
    print(f"{'both, sharing':<34} {ab - base:>9}")
    print(f"{'saved by sharing':<34} {(a_ - base) + (b_ - base) - (ab - base):>9}")
    print(f"{'marginal cost of the 2nd plugin':<34} {ab - a_:>9}")
    print(f"{'plugin budget on ' + a.target:<34} {budget:>9}")
    print(f"{'  unshared pair would need':<34} {(a_ - base) + (b_ - base):>9}"
          f"   {'fits' if (a_ - base) + (b_ - base) <= budget else 'DOES NOT FIT'}")
    print(f"{'  shared pair needs':<34} {ab - base:>9}"
          f"   {'fits' if ab - base <= budget else 'DOES NOT FIT'}")

    if a.record:
        record(a.target, dirs["base"], base,
               {"sonos-remote": (dirs["sonos"], a_),
                "dlna-renderer": (dirs["dlna"], b_)})
        print("\nrecorded costs into the manifests and plugin/costs.json")
    return 0


def cmd_ram(a):
    """What a set costs in internal RAM, and what one addition costs.

    `plugc measure`'s method (two real links, differenced) turned into a
    one-command answer for "what does adding plugin X cost in DIRAM" -
    RAM-MEASURING.md's method 2, and the reason it exists rather than being
    left as a manual `idf.py size-components` reading each time is that
    three separate agents already paid for that manual reading once each,
    in one night, on the same question. This is the *static* half of the
    answer only: what the linker commits before a single task runs. It
    cannot see a task stack's `xTaskCreate` request, WiFi's dynamic RX/TX
    buffers, or a retained JSON parse tree - RAM-MEASURING.md's other three
    methods are for those, and this command's own footer says so every time
    it runs rather than only in a doc someone has to go find.
    """
    try:
        base_res = resolve(a.baseline)
        comp_res = resolve(a.ids)
    except Refused as e:
        print(f"refused: {e}", file=sys.stderr)
        return 2

    base_name = a.baseline_name or "ram_base_" + (set_id(base_res, a.target)
                                                    if a.baseline else "none")
    comp_name = a.name or "ram_" + set_id(comp_res, a.target)

    print(f"building baseline ({' '.join(a.baseline) or '(no plugins)'}) "
          f"-> {base_name}")
    base_dir, _v = build(base_res, base_name, a.target)
    print(f"building composed ({' '.join(a.ids) or '(no plugins)'}) "
          f"-> {comp_name}")
    comp_dir, _v = build(comp_res, comp_name, a.target)

    base_diram = component_diram(base_dir)
    comp_diram = component_diram(comp_dir)
    base_total, comp_total = sum(base_diram.values()), sum(comp_diram.values())

    rows = []
    for k in set(base_diram) | set(comp_diram):
        b, c = base_diram.get(k, 0), comp_diram.get(k, 0)
        if b != c:
            rows.append((c - b, k, b, c))
    rows.sort(reverse=True)

    print(f"\n{'archive':<64} {'baseline':>10} {'composed':>10} {'delta':>8}")
    for delta, k, b, c in rows:
        print(f"{k:<64} {b:>10} {c:>10} {delta:>+8}")
    if not rows:
        print("(no archive's DIRAM differs between the two sets)")
    print(f"{'-' * 64} {'-' * 10} {'-' * 10} {'-' * 8}")
    print(f"{'DIRAM total (own archives, not the whole image)':<64} "
          f"{base_total:>10} {comp_total:>10} {comp_total - base_total:>+8}")
    print(f"\nStatic only - RAM-MEASURING.md's method 1: whole-image DIRAM "
          f"used/free at link time (`idf.py -C {HOST} -B <setdir>/build "
          f"size`); method 3 for a task stack or WiFi's dynamic buffers, "
          f"which this cannot see; method 4 for a retained JSON parse tree.")
    return 0


# --------------------------------------------------------------------------
# size, without a build
# --------------------------------------------------------------------------
#
# `plugc measure` links four images to fill in the table in plugin/DESIGN.md,
# and for what it is measuring it has to: a *closure* — what a plugin drags
# into an image behind it — is a property of the link, and nothing short of a
# linker knows it.
#
# A plugin's own archive is not like that. It is the sum of the sections of
# its own objects, and an object needs a compiler and nothing else: no CMake
# configure, no IDF build system, no link, no image. That is the difference
# between minutes and under a second, and it is the number a person actually
# looks at while editing a plugin, because "did what I just wrote cost
# anything" is a question about the plugin's own code and not about mbedTLS.
#
# The flags are not invented. They are the flags this component was last
# compiled with, read out of a real build's compile_commands.json: -Os,
# -ffunction-sections, the whole include path and the section layout are all
# inputs to the answer, and a hand-written approximation of them would produce
# a number that is confidently wrong. A plugin that has never been composed
# has no flags of its own and borrows another plugin's, with its own include
# directories appended — which the output says out loud, because it is the one
# case where the number can be wrong for a reason other than the code.

SECT_FLASH_TEXT = (".text", ".literal", ".iram0.text")
SECT_FLASH_RODATA = (".rodata", ".srodata")
SECT_DATA = (".data", ".sdata")


def cc_index(tgt):
    """Every component source ever compiled for this target, with the newest
    command line seen for it."""
    best = {}
    for cc in sorted((SETS / tgt).glob("*/build/compile_commands.json"),
                     key=lambda p: -p.stat().st_mtime):
        try:
            entries = json.loads(cc.read_text())
        except (ValueError, OSError):
            continue
        for e in entries:
            parts = Path(e["file"]).parts
            if "components" not in parts:
                continue
            key = (parts[parts.index("components") + 1], Path(e["file"]).name)
            best.setdefault(key, e)
    return best


def adapt_command(argv, src, out, extra_incs):
    """Turn a recorded compile command into one that compiles `src` to `out`."""
    argv = list(argv)
    for flag in ("-o", "-c"):
        while flag in argv:
            i = argv.index(flag)
            del argv[i:i + 2]
    argv = [a for a in argv if not a.startswith(("-MF", "-MD", "-MMD"))]
    return argv + ["-I" + str(p) for p in extra_incs] + ["-c", str(src),
                                                         "-o", str(out)]


def object_sections(objdump, obj):
    r = subprocess.run([objdump, "-h", str(obj)], capture_output=True, text=True)
    if r.returncode != 0:
        raise Refused("could not read the sections of " + str(obj) + ":\n"
                      + r.stderr)
    text = rodata = data = bss = 0
    for line in r.stdout.splitlines():
        m = re.match(r"\s*\d+\s+(\S+)\s+([0-9a-f]+)", line)
        if not m:
            continue
        name, size = m.group(1), int(m.group(2), 16)
        if name.startswith(SECT_FLASH_TEXT):
            text += size
        elif name.startswith(SECT_FLASH_RODATA):
            rodata += size
        elif name.startswith(SECT_DATA):
            data += size
        elif name.startswith((".bss", ".sbss")):
            bss += size
    return text, rodata, data, bss


def embedded_bytes(d):
    """What an EMBED_TXTFILES/EMBED_FILES declaration adds to the archive.

    IDF turns each embedded file into an object of its own, so it is part of
    the plugin's own archive. Leaving it out would understate a
    document-heavy plugin by an order of magnitude: the calculator's keypad is
    6.6 KB of the 7.3 KB that plugin costs, and the C is the other 600 bytes.
    """
    text = (d / "CMakeLists.txt").read_text()
    total, names = 0, []
    for rx, terminator in ((r'EMBED_TXTFILES\s+((?:"[^"]+"\s*)+)', 1),
                           (r'EMBED_FILES\s+((?:"[^"]+"\s*)+)', 0)):
        m = re.search(rx, text)
        if not m:
            continue
        for name in re.findall(r'"([^"]+)"', m.group(1)):
            f = d / name
            if f.exists():
                total += f.stat().st_size + terminator
                names.append(name)
    for name in packdocument.named(text):
        total += len(packdocument.packed(d / name))   # every chip's screens: an upper bound where some are left out
        names.append(name)
    return total, names


def plugin_own_size(pid, tgt, index=None):
    """One plugin's own archive in bytes, from objects. No link, no IDF."""
    _, plugins, _ = load()
    if pid not in plugins:
        raise Refused("no such plugin: " + pid)
    p = plugins[pid]
    d = Path(p["dir"])
    cml = cmake_text(d, pid)
    m = re.search(r'SRCS\s+((?:"[^"]+"\s*)+)', cml)
    srcs = [d / s for s in re.findall(r'"([^"]+)"', m.group(1))] if m else []
    if not srcs:
        raise Refused(pid + " declares no SRCS in its CMakeLists.txt")
    unresolved = [s for s in srcs if "${" in str(s) or not s.exists()]
    if unresolved:
        # CMake is not interpreted here, on purpose: reading SRCS is a regex
        # over one line, and evaluating variables would make this a small
        # broken CMake instead. A component that needs one - cap-contract
        # resolves a path through a symlink to share the harness's contract
        # file - simply cannot be sized without a build, and says so.
        raise Refused(
            pid + ": its CMakeLists names sources this cannot resolve without\n"
            "  running CMake: " + ", ".join(str(s.name) for s in unresolved)
            + "\n  A component whose SRCS depend on a CMake variable is sized "
            "by a build\n  or not at all. Everything else in the tree is "
            "sized here in under a second.")

    index = cc_index(tgt) if index is None else index
    mine = [k for k in index if k[0] == p["component"]]
    borrowed = None
    if not mine:
        components = {q["component"] for q in plugins.values()}
        candidates = sorted(k for k in index if k[0] in components)
        if not candidates:
            raise Refused(
                "no plugin in this tree has ever been compiled for " + tgt
                + ", so there are no real flags to measure with.\n"
                "  Compose any set once and this becomes a sub-second "
                "question from then on:\n"
                "  python3 plugin/plugc.py build " + pid + " --name sizeflags")
        borrowed = candidates[0][0]

    # Where this plugin's headers come from, asked of the resolver rather
    # than reconstructed. A capability can be published by a library plugin
    # as easily as by plugin/caps/ - that indistinguishability is the whole
    # architecture - so anything that walked only the capabilities would
    # compile some plugins and not others, which is exactly what happened.
    extra = [d / "include", *sorted((HOST / "components").glob("*/include"))]
    for _, rec in sorted(resolve([pid])["components"].items()):
        extra.append(Path(rec["dir"]) / "include")
    req = re.search(r"REQUIRES\s+([^)]*)\)", cml)
    if req:
        idf = Path(os.environ.get("IDF_PATH", "/opt/esp/idf")) / "components"
        for tok in req.group(1).split():
            if (idf / tok / "include").is_dir():
                extra.append(idf / tok / "include")
            if tok == "json":
                extra.append(idf / "json" / "cJSON")
    extra = [e for e in extra if e.exists()]

    tmp = Path(tempfile.mkdtemp(prefix="plugc-size-"))
    text = rodata = data = bss = 0
    widened = False
    try:
        for s in srcs:
            entry = index.get((p["component"], s.name))
            if entry is None:
                # This source has never been compiled even though the
                # component has: a plugin that gained a second file since the
                # last build. Its sibling's flags are the right ones - they
                # are the same component's - and borrowing from another
                # plugin is the last resort rather than the first.
                siblings = sorted(k for k in index if k[0] == p["component"])
                pool = siblings or sorted(k for k in index if k[0] == borrowed)
                if not pool:
                    raise Refused(
                        pid + ": nothing in this tree has been compiled for "
                        + tgt + ", so there are no real flags to measure "
                        "with.\n  Compose any set once: python3 "
                        "plugin/plugc.py build " + pid + " --name sizeflags")
                entry = index[pool[0]]
            argv = shlex.split(entry["command"])
            objdump = argv[0].rsplit("-", 1)[0] + "-objdump"
            out = tmp / (s.stem + ".o")
            r = subprocess.run(adapt_command(argv, s, out, extra),
                               cwd=entry["directory"], capture_output=True,
                               text=True)
            if r.returncode != 0 and not widened:
                # A plugin that reaches ESP-IDF directly - net-agent includes
                # esp_netif.h and esp_wifi.h - drags in headers of components
                # its own CMakeLists never names, because IDF resolves those
                # transitively and this does not. Rather than reimplement IDF's
                # dependency closure, widen the include path to every IDF
                # component and say so in the output. Header names are unique
                # across IDF, so the object is the same one; what is lost is
                # the guarantee that the *path* matched the real build.
                idf = Path(os.environ.get("IDF_PATH", "/opt/esp/idf"))
                # Not `linux`: that component is IDF's own host port and its
                # sys/cdefs.h shadows newlib's, so adding it makes every
                # target compile fail. Widening the path is already a
                # concession; widening it onto a different target would be a
                # mistake.
                # Two levels, because a vendored library keeps its headers a
                # directory deeper: mbedtls lives at
                # components/mbedtls/mbedtls/include.
                extra = extra + [d for d in sorted(idf.glob("components/*/include"))
                                 + sorted(idf.glob("components/*/*/include"))
                                 if "linux" not in d.parts]
                widened = True
                r = subprocess.run(adapt_command(argv, s, out, extra),
                                   cwd=entry["directory"], capture_output=True,
                                   text=True)
            if r.returncode != 0:
                raise Refused(
                    pid + ": " + s.name + " did not cross-compile.\n  "
                    + "\n  ".join(r.stderr.strip().splitlines()[-12:]))
            t, ro, da, bs = object_sections(objdump, out)
            text += t
            rodata += ro
            data += da
            bss += bs
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    emb, emb_names = embedded_bytes(d)
    return {"id": pid, "text": text, "rodata": rodata + emb, "data": data,
            "bss": bss, "embedded": emb, "embedded_files": emb_names,
            "flash_total": text + rodata + emb + data,
            "borrowed_flags_from": borrowed, "widened": widened,
            "sources": len(srcs)}


def cmd_size(a):
    _, plugins, _ = load()
    ids = a.ids or sorted(plugins)
    index = cc_index(a.target)
    recorded = costs().get(a.target, {}).get("plugins", {})

    print("{:<16} {:>8} {:>7} {:>8} {:>6} {:>7}  {:>10}".format(
        "plugin", "own", "text", "rodata", "data", "bss", "closure"))
    for pid in ids:
        try:
            r = plugin_own_size(pid, a.target, index)
        except Refused as e:
            # A plugin whose set cannot be resolved has no include path and so
            # no size. legacy-cast is deliberately in that state - it asks for
            # a capability version the tree does not publish - and asking for
            # every plugin's size should report that, not stop at it.
            print("{:<16} could not be measured:".format(pid))
            for line in str(e).splitlines():
                print("    " + line)
            continue
        rec = recorded.get(pid, {})
        closure = rec.get("closure_bytes")
        note = ""
        if r["borrowed_flags_from"]:
            note = "  (flags borrowed from " + r["borrowed_flags_from"] + ")"
        if r["widened"]:
            note += "  (include path widened to all of IDF: this plugin "\
                    "includes IDF headers its CMakeLists does not require)"
        if closure is not None and rec.get("cap_closure") != cap_closure(pid):
            note += "  (closure stale: capabilities changed)"
        print("{:<16} {:>8} {:>7} {:>8} {:>6} {:>7}  {:>10}{}".format(
            r["id"], r["flash_total"], r["text"], r["rodata"], r["data"],
            r["bss"], closure if closure is not None else "not linked", note))
    print()
    print("own      this plugin's own archive: the flash sections of its own "
          "objects,")
    print("         embedded files included. Cross-compiled here, now. No link.")
    print("closure  what it adds to a whole image, which only a linker knows. "
          "Recorded")
    print("         by `plugc closure` from images already built, or by "
          "`plugc measure`.")
    return 0



def real_archives(tgt):
    """Every plugin archive an IDF build has actually produced, newest first.

    These are the check on the arithmetic above. `plugc size --verify`
    compares what this file computes from freshly made objects against what
    ninja put in the archive, and the two should agree to within section
    alignment.
    """
    _, plugins, _ = load()
    by_component = {p["component"]: pid for pid, p in plugins.items()}
    found = {}
    for a in sorted((SETS / tgt).glob("*/build/esp-idf/*/lib*.a"),
                    key=lambda p: -p.stat().st_mtime):
        name = a.stem[3:]
        if name in by_component:
            found.setdefault(by_component[name], a)
    return found


def archive_sections(size_tool, archive):
    r = subprocess.run([size_tool, "-A", str(archive)],
                       capture_output=True, text=True)
    text = rodata = data = 0
    for line in r.stdout.splitlines():
        m = re.match(r"^(\.\S+)\s+(\d+)", line)
        if not m:
            continue
        name, n = m.group(1), int(m.group(2))
        if name.startswith(SECT_FLASH_TEXT):
            text += n
        elif name.startswith(SECT_FLASH_RODATA):
            rodata += n
        elif name.startswith(SECT_DATA):
            data += n
    return text, rodata, data


def cmd_size_verify(a):
    """Check the shortcut against the thing it is a shortcut for."""
    index = cc_index(a.target)
    archives = real_archives(a.target)
    if not archives:
        raise Refused(
            "no plugin archive has been built for " + a.target + " yet, so "
            "there is nothing to check against.\n"
            "  python3 plugin/plugc.py build calculator --name verify")
    size_tool = None
    for k in index:
        size_tool = shlex.split(index[k]["command"])[0].rsplit("-", 1)[0] + "-size"
        break
    print("{:<16} {:>10} {:>10} {:>8}   {}".format(
        "plugin", "archive", "computed", "delta", "archive"))
    worst = 0
    for pid, archive in sorted(archives.items()):
        t, ro, da = archive_sections(size_tool, archive)
        try:
            f = plugin_own_size(pid, a.target, index)
        except Refused as e:
            print("{:<16} {}".format(pid, str(e).splitlines()[0]))
            continue
        real = t + ro + da
        delta = f["flash_total"] - real
        worst = max(worst, abs(delta))
        print("{:<16} {:>10} {:>10} {:>8}   {}".format(
            pid, real, f["flash_total"], delta,
            archive.relative_to(ROOT)))
    print("\nlargest disagreement: " + str(worst) + " bytes. What is left is "
          "section alignment inside")
    print("the archive, which the linker applies and a sum of object sections "
          "does not.")
    print()
    print("Note what this is not compared against. `idf.py size-components` "
          "reports a")
    print("smaller rodata figure for the same archive - 20 bytes for "
          "plugin-manager against")
    print("1287 here - because it reads the link map, and a string literal "
          "lands in a")
    print("mergeable .rodata.<fn>.str1.4 section that the linker folds "
          "together across the")
    print("whole image and the map cannot attribute back. The two numbers "
          "answer different")
    print("questions: this one is what the plugin's own code weighs, that one "
          "is what the")
    print("image grew by. For a plugin that is mostly strings the gap is most "
          "of the plugin.")
    return 0


# --------------------------------------------------------------------------
# budget figures, from the register
# --------------------------------------------------------------------------
#
# PLG-14 states what a plugin may spend and PLG-73 (below) what a build must
# leave free; both are the source of truth for their own number, so it is
# read out of the register rather than copied here - a figure that lives in
# two files is one that gets changed in only one of them.
#
# Parsed rather than loaded, for the same reason tools/reqtrace.py hand-parses
# the register: one less thing to install in every environment that has to
# check a build.

REQUIREMENTS = ROOT / "requirements.yml"
CEILING_REQ = "PLG-14"
RAM_FLOOR_REQ = "PLG-73"


def register_costs(req_id):
    """The `costs:` map a requirements.yml entry states, as {key: int}.

    Shared by ceilings() and ram_floor() below: both need the same three
    steps to get a number out of the register - find the entry, slice to
    its own block so a sibling entry's costs can never bleed in, and pull
    the inline dict out of its `costs:` line - and a second copy of that
    parsing is exactly the kind of drift CLAUDE.md's tools section already
    names as a real, previously-hit failure mode.
    """
    text = REQUIREMENTS.read_text()
    start = text.find("  - id: " + req_id + "\n")
    if start < 0:
        raise Refused(req_id + " is not in requirements.yml, so there is "
                      "no stated figure to check a build against.")
    end = text.find("\n  - id: ", start + 1)
    block = text[start:end if end > 0 else len(text)]
    m = re.search(r"^    costs:\s*\{(.*?)\}\s*$", block, re.M | re.S)
    if not m:
        raise Refused(req_id + " carries no `costs:` map, so its figures "
                      "are prose rather than numbers a build can check "
                      "itself against.")
    return {k: int(v) for k, v in re.findall(r"([a-z_]+)\s*:\s*(\d+)",
                                              m.group(1))}


def ceilings():
    out = register_costs(CEILING_REQ)
    for need in ("app_own_ceiling_bytes", "capability_closure_ceiling_bytes"):
        if need not in out:
            raise Refused(
                CEILING_REQ + " does not state " + need + ".\n"
                "  Its accepts say an app plugin's own archive is at most\n"
                "  32 KiB and a capability's closure at most 256 KiB; add them\n"
                "  to its `costs:` map so a build can check them.")
    return out


# --------------------------------------------------------------------------
# internal RAM, mechanical floor
# --------------------------------------------------------------------------
#
# @req PLG-73
#
# PLG-14's flash budget already fails build() mechanically the moment a
# linked image does not fit its app slot (refuse_if_over, in build() above).
# Internal RAM had RAM-MEASURING.md and `plugc ram` - a real method, real
# figures - and still no gate: a number nobody is refused for crossing is a
# discipline resting on somebody remembering to read it, and CLAUDE.md's
# "Internal RAM is scarce" section records a real board crash at 28,550
# bytes free (mqtt-link's task stack, TCPOPEN, 2026-09-03) that happened with
# every one of those measurement tools already sitting in the tree. This
# closes the gap the same way PLG-14's did, at the same call site in
# build(): refuse rather than warn.
#
# Read straight off idf.py size's own whole-image accounting rather than
# summing component_diram()'s per-archive figures - RAM-MEASURING.md names
# that archive-sum-vs-whole-image gap explicitly (9 bytes for one pair
# measured there, ~50 KB for the WAMR pair MEASURING.md cites) and idf_size
# already computes the whole-image total/used/free triple with no linker
# overhead left to approximate.


@functools.lru_cache(maxsize=1)
def ram_floor():
    """The free-internal-RAM floor PLG-73 states, in bytes.

    Cached: build() calls this once per link and cmd_measure()/
    cmd_closure_link() call build() in a loop over several sets in one
    process, and the register does not change between them - re-reading
    and re-regexing requirements.yml on every one of those calls would be
    the same answer, paid for again each time.
    """
    out = register_costs(RAM_FLOOR_REQ)
    if "diram_free_floor_bytes" not in out:
        raise Refused(RAM_FLOOR_REQ + " does not state "
                      "diram_free_floor_bytes in its costs map.")
    return out["diram_free_floor_bytes"]


def whole_image_diram_free(setdir):
    """Free internal RAM (DIRAM) at link time, read from idf.py size's own
    whole-image summary - RAM-MEASURING.md method 1, the whole-image figure
    rather than an archive sum. `--format json2` with no `--archives`
    produces one `layout` list of memory types, each already carrying its
    own total/used/free - the same v6.1 `json2` requirement component_diram()
    documents (bare `json` is rejected outright)."""
    raw = _idf_size_report(setdir, "size", "the whole-image internal-RAM report")
    if raw is None:
        raise Refused("idf.py size produced no JSON to read a whole-image "
                      "DIRAM figure from.")
    for entry in raw.get("layout", []):
        if entry.get("name") in ("DIRAM", "DRAM"):   # an esp32c3's one region is reported as DRAM (HW-32)
            return entry["free"]
    raise Refused("idf.py size's report has no DIRAM entry, so there is no "
                  "free-internal-RAM figure to check.")


def bench_target(spec):
    """targets.json's own words for the esp32c3: "not a board anyone ships",
    so a rule about what ships does not hold it. A class target (`publish`,
    HW-54) is shipped, whatever its chip."""
    return spec["chip"] == "esp32c3" and not spec.get("publish")


def sim_build(spec, env):
    """Built for QEMU: the bench always; a board's own esp32c3 target when
    PANEL_SIM=1 asks for its RAM settings under the emulator. @req HW-32"""
    return bench_target(spec) or (spec["chip"] == "esp32c3" and env.get("PANEL_SIM") == "1")


def shipped_set_requires():
    """The plugins every published image carries, as plugin/flashable.json
    declares them - read there, not written here, for the reason that file
    gives about the flashable floor. @req PLG-100"""
    return json.loads(FLASHABLE.read_text()).get("shipped_set", {}).get("plugins", [])


def missing_from_shipped(ids):
    """Which of the plugins a shipped image must carry `ids` lacks. @req PLG-100"""
    return sorted(set(shipped_set_requires()) - set(ids))


def refuse_unshippable(res):
    """A build stamp marks the image CI publishes - anything without one is
    `.dev` (OTA-5) and the store never replaces a panel with it - and a
    published image without lumilang-remote is a panel no server can drive.
    Held here so it fails a build, not a wall. @req PLG-100"""
    if build_id() == "dev":
        return
    missing = missing_from_shipped(res["plugins"])
    if missing:
        raise Refused(
            f"a published image carries {', '.join(shipped_set_requires())} "
            f"(plugin/flashable.json's shipped_set, PLG-100), and this set "
            f"lacks {', '.join(missing)}.\n  Add it to the set, or unset "
            f"PLUG_BUILD to compose a `.dev` image the store never replaces "
            f"a panel with.")


def refuse_if_ram_under(setdir, tgt, spec, env=None):
    """The RAM-side twin of refuse_if_over: a linked image that leaves less
    than PLG-73's floor free is refused, naming the measured figure and the
    floor, rather than merely reported.

    Skips esp32c3: targets.json states outright that this is "the bench
    target... not a board anyone ships", and QEMU/lab test scripts
    routinely compose sets meant only to exercise a code path under the
    emulator, with no claim about what a shipped device would have free.
    PLG-73 is a shipping concern; holding the bench chip to it would fail
    a test harness for a reason that has nothing to do with the product.
    """
    if sim_build(spec, env or {}):
        return
    floor = ram_floor()
    free = whole_image_diram_free(setdir)
    if free >= floor:
        return
    raise Refused(
        f"this set leaves too little internal RAM free on {tgt}.\n"
        f"  free internal DRAM at link time   {free:>9} bytes\n"
        f"  {RAM_FLOOR_REQ}'s floor           {floor:>9} bytes\n"
        f"  short by                          {floor - free:>9} bytes\n"
        f"  A static, link-time reading (RAM-MEASURING.md method 1) - it "
        f"does not see a task stack's xTaskCreate request or a buffer "
        f"allocated after boot, so the real margin is this figure or less. "
        f"A board has crashed at 28,550 bytes free (mqtt-link's task stack "
        f"at TCPOPEN, 2026-09-03). Drop a plugin, shrink a static buffer or "
        f"the LVGL pool, or build for a bigger board.")


# @req HW-28
POOL_IN_DRAM = re.compile(r"^ \.bss\.work_mem_int\S*\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)", re.M)


def pool_bytes_in_dram(map_text):
    """Size of LVGL's static pool array placed in the link map (0 when it is not there).

    Sections the linker discarded are listed at address 0 and do not count."""
    return sum(int(m[1], 16) for m in POOL_IN_DRAM.findall(map_text) if int(m[0], 16))


# A host, with or without user and port, after the scheme: format strings and scheme tests in the code carry none.
BROKER_ADDRESS = re.compile(rb"(?=(mqtts?://(?:[^\0/@%\s]+@)?[0-9A-Za-z\[][^\0]*))")


def is_text(found):
    """False for a scheme that stands without its zero right before other data, whose first byte happens to be a letter."""
    try:
        return found.decode().isprintable()
    except UnicodeDecodeError:
        return False


def refuse_if_emulator_dials_a_broker(image, environment):
    """An emulator image names no broker unless PANEL_SIM_BROKER=1 asked for it. @req DEV-13"""
    if environment.get("PANEL_SIM") is None or environment.get("PANEL_SIM_BROKER") == "1":
        return
    if any(map(is_text, BROKER_ADDRESS.findall(image.read_bytes()))):   # the address stays unprinted: a build log is read by others
        raise Refused(f"{image.name} is an emulator image and carries a broker address, so a run with a network would "
                      f"connect to it. PANEL_SIM_BROKER=1 builds a broker in on purpose; tools/emulator_broker.cmake "
                      f"leaves it out otherwise.")


def refuse_if_pool_in_dram(setdir, psram_tier):
    """HW-28: a PSRAM-tier image whose LVGL pool is still a .dram0.bss array is refused."""
    if not psram_tier:
        return
    n = pool_bytes_in_dram((setdir / "build" / "panel.map").read_text())
    if n:
        raise Refused(
            f"this PSRAM-tier image still links the LVGL pool as a {n}-byte internal .bss array "
            f"(work_mem_int in panel.map). panel/main/lvhook/lv_pool.cmake sets LV_MEM_POOL_ALLOC when "
            f"CONFIG_SPIRAM is on; HW-28.")


def cmd_size_check(a):
    """Is every plugin inside the ceiling PLG-14 states?

    The whole point is when this is answerable. `plugc measure` needs four
    links; this needs a compiler and the register, and answers in about a
    second - which is the difference between a budget and a post-mortem.
    """
    lim = ceilings()
    _, plugins, _ = load()
    ids = a.ids or sorted(plugins)
    index = cc_index(a.target)
    recorded = costs().get(a.target, {}).get("plugins", {})
    own_max = lim["app_own_ceiling_bytes"]
    clo_max = lim["capability_closure_ceiling_bytes"]

    print("ceilings from " + CEILING_REQ + " on " + a.target
          + ": an app's own archive " + str(own_max)
          + " bytes, a closure " + str(clo_max) + " bytes\n")
    print("{:<16} {:<8} {:>9} {:>9}  {:<9} {:>9}  {}".format(
        "plugin", "kind", "own", "headroom", "verdict", "closure", "verdict"))
    over = 0
    unmeasured = []
    for pid in ids:
        p = plugins[pid]
        try:
            r = plugin_own_size(pid, a.target, index)
        except Refused as e:
            unmeasured.append((pid, str(e).splitlines()[0]))
            continue
        own = r["flash_total"]
        # The ceiling is stated for an app. A library plugin publishes a
        # capability and is charged as part of whatever closure pulls it in,
        # so holding it to an app's ceiling would be inventing a rule the
        # register does not make.
        if p["kind"] == "app":
            verdict = "over" if own > own_max else "ok"
            head = own_max - own
        else:
            verdict = "n/a"
            head = 0
        rec = recorded.get(pid, {})
        closure = rec.get("closure_bytes")
        if closure is None:
            cverdict, cshown = "not linked", "-"
        else:
            cverdict = "over" if closure > clo_max else "ok"
            cshown = str(closure)
        if verdict == "over" or cverdict == "over":
            over += 1
        print("{:<16} {:<8} {:>9} {:>9}  {:<9} {:>9}  {}".format(
            pid, p["kind"], own, head if p["kind"] == "app" else 0,
            verdict, cshown, cverdict))

    for pid, why in unmeasured:
        print("{:<16} {}".format(pid, why))

    print()
    if over:
        print(str(over) + " plugin(s) over a stated ceiling.")
    else:
        print("every measured plugin is inside its ceiling.")
    print()
    print("A caveat worth reading before acting on the closure column. "
          + CEILING_REQ + " states")
    print("the closure ceiling per *capability*, and what is measured here is "
          "per *plugin* -")
    print("everything one plugin drags in, which for anything that talks to a "
          "network is the")
    print("whole of tcp, tls and https at once. Nothing in this tree measures "
          "one capability's")
    print("closure on its own, and a plugin over the line in this column may "
          "be carrying a")
    print("shared cost rather than spending one. That is a gap in the "
          "requirement's wording")
    print("as much as in the tooling.")
    return 1 if over else 0

# --------------------------------------------------------------------------
# closure, from images that already exist
# --------------------------------------------------------------------------
#
# The closure needs a link. What it does not need is a link *per edit*: it is
# a function of which capability components the plugin drags in, and editing
# the body of a function does not change that. So it is cached, keyed on the
# capability closure rather than on a source hash, and `plugc size` says
# "stale" only when the capabilities themselves have moved.
#
# And the first fill of that cache need not cost a build at all. Every set
# that has ever been composed left a linked image behind, and the difference
# between an image with one plugin and an image with none is exactly the
# number wanted. The only care needed is not to difference two images that
# were composed with different options, which build_signature() below is for.


def build_signature(setdir):
    """What makes two sets incomparable.

    Two images can differ by much more than the plugins in them: a store
    origin compiled in, an SSDP target, the openeth link driver, a different
    sdkconfig. Differencing two images built differently is how a "closure"
    ends up being a measurement of something else entirely, and the numbers
    look plausible while being wrong by a factor of four - which is what
    happened here on the first attempt, with launcher coming out at both 1632
    and 14992 bytes depending on which pair was subtracted.

    So the signature is everything about the build except the plugins: the
    sdkconfig, and every compile command for the application and the core,
    with the set's own path taken out. A set is only differenced against
    another set that agrees on all of it.
    """
    cc = setdir / "build" / "compile_commands.json"
    sdk = setdir / "sdkconfig"
    if not cc.exists() or not sdk.exists():
        return None
    try:
        entries = json.loads(cc.read_text())
    except (ValueError, OSError):
        return None
    h = hashlib.sha256()
    for line in sorted(sdk.read_text().splitlines()):
        if line and not line.startswith("#"):
            h.update(line.encode() + b"\n")
    cmds = []
    for e in entries:
        f = e["file"]
        if "/panel/main/" not in f and "/panel/components/" not in f and "/lumilang/engine/" not in f:
            continue
        cmds.append(re.sub(r"/sets/[^/ ]+/[^/ \"]+", "/sets/<SET>", e["command"]))
    for c in sorted(cmds):
        h.update(c.encode() + b"\n")
    return h.hexdigest()[:12]


def set_members(setdir):
    gen = setdir / "components" / "plugin_set" / "plugin_set.c"
    if not gen.exists():
        return None
    return sorted(re.findall(r'^    \{ "([a-z0-9-]+)",', gen.read_text(), re.M))


def cap_closure(pid):
    """The capability components a plugin drags in, as a sorted key.

    This is what a plugin's closure cost actually depends on. Editing the body
    of a function does not change it; asking for `tls` does. Keying the cache
    on this rather than on a hash of the sources is the difference between
    relinking on every save and relinking when the dependencies move.
    """
    res = resolve([pid])
    return ",".join(sorted(n for n, rec in res["components"].items()
                           if Path(rec["dir"]).parent == CAPS))


def cmd_closure(a):
    groups = {}
    for d in sorted((SETS / a.target).glob("*")):
        members = set_members(d)
        image = d / "build" / (HOST.name + ".bin")
        sig = build_signature(d) if members is not None else None
        if members is None or not image.exists() or not sig:
            continue
        groups.setdefault(sig, []).append((d.name, image.stat().st_size, members))

    c = costs()
    plugs = c.setdefault(a.target, {}).setdefault("plugins", {})
    found, skipped = 0, []
    for sig, rows in sorted(groups.items()):
        # A build in which two sets with the same plugins produced different
        # images is a build whose signature is not capturing everything that
        # differs. Refusing is the only honest response: the alternative is a
        # closure that is confidently wrong.
        by_members = {}
        for _name, size, members in rows:
            by_members.setdefault(tuple(members), set()).add(size)
        inconsistent = [m for m, sizes in by_members.items() if len(sizes) > 1]
        if inconsistent:
            skipped.append((sig, [r[0] for r in rows],
                            "two sets with the same plugins "
                            + repr(sorted(inconsistent[0]) or "(none)")
                            + " came out different sizes, so something other "
                              "than the plugins differs and nothing here can "
                              "be subtracted"))
            continue
        empty = [r for r in rows if not r[2]]
        if not empty:
            skipped.append((sig, [r[0] for r in rows],
                            "no set in this build carries no plugins, so "
                            "there is nothing to subtract"))
            continue
        base = min(empty, key=lambda r: r[1])
        print("\nbuild " + sig + ": base " + base[0] + " = "
              + str(base[1]) + " bytes")
        for name, size, members in sorted(rows, key=lambda r: r[1]):
            if len(members) != 1:
                continue
            pid = members[0]
            key = cap_closure(pid)
            plugs.setdefault(pid, {}).update({
                "closure_bytes": size - base[1],
                "cap_closure": key,
                "measured": "linked images: " + name + " minus " + base[0],
            })
            found += 1
            print("  {:<16} {:>8} bytes   caps [{}]   from {}".format(
                pid, size - base[1], key or "none", name))
    for sig, names, why in skipped:
        print("\nbuild " + sig + ": " + why + " (" + ", ".join(names) + ")")
    if a.record:
        COSTS.write_text(json.dumps(c, indent=2, sort_keys=True) + "\n")
        print("\nrecorded " + str(found) + " closure(s) into "
              + str(COSTS.relative_to(ROOT)))
    else:
        print("\n" + str(found) + " closure(s); --record to write them to "
              + str(COSTS.relative_to(ROOT)))
    return 0


# One directory, reused. `plugc measure` gives each of its four sets its own
# build tree, which is four configures and four copies of every object in the
# system; the sets differ by one component each. Composing into the same
# directory in turn leaves ninja and the compile cache holding almost
# everything, so the second and later links are a fraction of the first.
CLOSURE_SET = "closure"


def cmd_closure_link(a):
    """Link a base image and one image per plugin, in one build directory.

    This is the part of a size measurement that genuinely cannot be shortcut:
    what a plugin drags in behind it is a property of the link. What *can* be
    cut is how often it is paid. A closure is a function of the capability
    components a plugin pulls in, not of its source, so it is cached under
    that key and a day of editing a plugin's body costs no links at all.
    """
    ids = a.ids or []
    target(a.target)   # refuses an unknown target here, not ten steps in
    setdir = SETS / a.target / CLOSURE_SET
    results, timings = {}, {}

    for label, members in [("base", [])] + [(pid, [pid]) for pid in ids]:
        res = resolve(members)
        t0 = time.time()
        _, version = build(res, CLOSURE_SET, a.target)
        size = app_bin(setdir).stat().st_size
        timings[label] = time.time() - t0
        results[label] = size
        print("{:<16} {:>9} bytes   {:>6.1f}s   {}".format(
            label, size, timings[label], version))

    c = costs()
    entry = c.setdefault(a.target, {})
    # Deliberately not `base`: that key is `plugc measure`'s, and carries the
    # per-archive breakdown predict() needs. This one is an image size and
    # nothing more, and saying so in the name keeps the two apart.
    entry["closure_base"] = {
        "image_bytes": results["base"],
        "measured": "linked in one shared build directory",
    }
    plugs = entry.setdefault("plugins", {})
    print()
    for pid in ids:
        key = cap_closure(pid)
        closure = results[pid] - results["base"]
        plugs.setdefault(pid, {}).update({
            "closure_bytes": closure,
            "cap_closure": key,
            "measured": "linked: " + CLOSURE_SET + " with and without it",
        })
        own = plugin_own_size(pid, a.target)["flash_total"]
        print("{:<16} own {:>8}   closure {:>8}   dragged in {:>8}   "
              "caps [{}]".format(pid, own, closure, closure - own,
                                 key or "none"))
    if a.record:
        COSTS.write_text(json.dumps(c, indent=2, sort_keys=True) + "\n")
        print("\nrecorded into " + str(COSTS.relative_to(ROOT)))
    print("\ntotal " + "{:.1f}".format(sum(timings.values())) + "s for "
          + str(len(timings)) + " links in one build directory ("
          + ", ".join(k + " " + "{:.1f}".format(v) + "s"
                      for k, v in timings.items()) + ")")
    return 0

def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    ap.add_argument("--target", default=DEFAULT_TARGET,
                    help="board to compose for (plugin/targets.json)")
    sub = ap.add_subparsers(required=True)

    sub.add_parser("list", help="every capability and plugin in the tree").set_defaults(fn=cmd_list)
    sub.add_parser("targets", help="the boards and their budgets").set_defaults(fn=cmd_targets)

    s = sub.add_parser("resolve", help="close a set over its dependencies")
    s.add_argument("ids", nargs="*")
    s.set_defaults(fn=cmd_resolve)

    s = sub.add_parser("budget", help="does this set fit the target?")
    s.add_argument("ids", nargs="*")
    s.set_defaults(fn=lambda a: cmd_budget(a))

    s = sub.add_parser("build", help="resolve, generate, and build an image")
    s.add_argument("ids", nargs="*")
    s.add_argument("--name", help="set directory name (default: the set id)")
    s.add_argument("--allow-broken", action="store_true",
                   help="build a set containing a plugin declared broken")
    s.set_defaults(fn=cmd_build)

    s = sub.add_parser("trust", help="what each plugin can reach, and what is "
                                     "knowingly wrong with it")
    s.add_argument("ids", nargs="*",
                   help="grade this set rather than the whole tree; exits "
                        "non-zero if it contains a plugin declared broken")
    s.add_argument("--reach", action="store_true",
                   help="the REACH table itself: what each capability lets a "
                        "plugin address, and the argument for it")
    s.add_argument("--issue-states", metavar="FILE",
                   help="{\"59\": \"open\", ...}: fail any declared defect "
                        "whose issue has been closed or does not exist")
    s.set_defaults(fn=cmd_trust)

    s = sub.add_parser("size", help="a plugin's own archive, from its objects, without a build")
    s.add_argument("ids", nargs="*")
    s.add_argument("--verify", action="store_true",
                   help="check the computed figures against archives a real "
                        "build produced")
    s.add_argument("--check", action="store_true",
                   help="check every plugin against the ceiling PLG-14 states")
    s.set_defaults(fn=lambda a: cmd_size_verify(a) if a.verify
                   else (cmd_size_check(a) if a.check else cmd_size(a)))

    s = sub.add_parser("closure", help="what each plugin adds to an image")
    s.add_argument("ids", nargs="*",
                   help="link these plugins, one image each, in one shared "
                        "build directory. With none, derive what can be "
                        "derived from images already built.")
    s.add_argument("--record", action="store_true",
                   help="write the result into plugin/costs.json")
    s.set_defaults(fn=lambda a: cmd_closure_link(a) if a.ids else cmd_closure(a))

    s = sub.add_parser("measure", help="build the size table in plugin/DESIGN.md")
    s.add_argument("--record", action="store_true",
                   help="write measured costs back into the manifests")
    s.set_defaults(fn=cmd_measure)

    s = sub.add_parser("ram", help="internal-RAM (DIRAM) delta between a "
                                   "composed set and a baseline - "
                                   "RAM-MEASURING.md method 2")
    s.add_argument("ids", nargs="*", help="the composed set")
    s.add_argument("--baseline", nargs="*", default=[],
                   help="the set to compare against (default: no plugins "
                        "at all); e.g. --baseline launcher to isolate what "
                        "the rest of `ids` costs on top of it")
    s.add_argument("--name", help="composed set's directory name "
                                  "(default: the set id)")
    s.add_argument("--baseline-name", help="baseline set's directory name "
                                           "(default: derived from its id)")
    s.set_defaults(fn=cmd_ram)

    a = ap.parse_args()
    a.target = target_name(a.target)
    try:
        return a.fn(a)
    except Refused as e:
        # Every refusal in this file is written to be read by a person. A
        # traceback on top of one is noise that hides it.
        print("refused: " + str(e), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
