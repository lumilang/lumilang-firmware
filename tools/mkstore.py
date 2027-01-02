#!/usr/bin/env python3
"""
Generate the plugin store: a catalogue, a page nobody links to, and one
channel per composed set.

What a store is, in a world where a plugin is linked rather than loaded
--------------------------------------------------------------------

PLG-1 says a plugin set is composed into an image. Nothing is downloaded and
nothing is run, so "install" cannot mean here what it means on a phone, and a
store that pretended otherwise would be describing software that does not
exist. What is actually on offer is a choice of images.

So a store is two catalogues and one act.

  the plugins      what exists, what it costs, where it came from, and - the
                   part a phone store never has to say - what it is not
                   bounded by (BIZ-10)
  the sets         the combinations somebody has composed, each one a set
                   identifier computed by plugc, which is the same identifier
                   PLG-5 puts in the app version string and PLG-10 keys the
                   image cache on
  following        installing is switching which manifest a panel tracks.
                   Each published set has a channel - a firmware.json in
                   exactly the shape panel/main/panel_ota.c already fetches
                   once a minute - and a panel that follows it receives the
                   image down the update path it already had, with OTA-2's
                   signing and probation and OTA-4's recoverability, because
                   it *is* that path. There is no second update mechanism
                   here, and adding one would be the mistake.

That is the whole design, and almost all of it already existed. What is new is
the catalogue, the channels, and the one console verb that points a panel at a
different one.

Why this is its own tool and its own output directory
-----------------------------------------------------

tools/imagefacts.py generates the flashing page and is a large file with its own
concerns; the store follows WEB-1's pattern (unguessable slug, robots
disallow, noindex, a root that gives nothing away) rather than inventing a
second one, but it does not share its code today. Both write into the same
site tree when CI runs them one after the other, which is what makes the store
publish alongside the firmware it points at.

    python3 tools/mkstore.py                 # -> store-site/, for looking at
    python3 tools/mkstore.py site            # -> into the published tree
    python3 tools/mkstore.py site --images artifacts
    python3 tools/mkstore.py site --images artifacts --require-set 6ba3d071
    PANEL_OTA_KEY=<pem> python3 tools/mkstore.py site   # also signs native rows (PLG-108); without it nothing is signed

Nothing is published unverified
-------------------------------

Every run ends by reading the tree it just wrote back off the disk and
refusing it if a panel could not use it - see verify(). That is not belt and
braces, it is the difference between the two failure modes:

    an empty store        the panel says "the store lists no published set".
                          Useless, and honest, and recoverable by publishing.
    a store naming an
    image that is not
    there                 the panel *follows* it, and fails an OTA against a
                          404 on a device somebody has already put on a wall.

The second is strictly worse, so assembling one is a build failure here rather
than a discovery in the field. The version a channel names is checked against
the esp_app_desc_t inside the image it points at, by tools/imagefacts.py's reader
- code that shares nothing with the code that wrote the manifest, which is the
only kind of check worth calling one.
"""
# @req PLG-1
# @req PLG-5
# @req PLG-10
# @req WEB-1
# @req OTA-3
import argparse
import hashlib
import html
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "plugin"))
sys.path.insert(0, str(ROOT / "tools"))
import plugc  # noqa: E402  - the composer is the authority on what a set is
import imagefacts  # noqa: E402  - reads images and writes and signs manifests for both sites
sys.path.insert(0, str(plugc.LUMILANGPACK))
import lumibundle  # noqa: E402  - the bundle format a python app ships in (PLG-126)

STORE = ROOT / "plugin" / "store" / "store.json"

# Where a panel looks: the build setting PANEL_STORE_ORIGIN, which panel/main/CMakeLists.txt compiles into every
# image, so publisher and panels read one setting; unset, main() refuses. A panel cannot learn that the store moved,
# so a disagreement silences the fleet with ESP_ERR_HTTP_CONNECT (#60). The slug differs from tools/imagefacts.py's so
# either publication can be withdrawn alone (BIZ-11); it ships in every image and only keeps crawlers off.
# @req WEB-1
# @req OTA-3
TEST_STORE_ORIGIN = "https://origin.example.invalid/q3wnp/"   # store_url.h's host-build address
BENCH_HOSTS = ("http://10.0.2.2:", "http://127.0.0.1:")      # a store served next to QEMU or on the lab itself


def firmware_origin(environment=None):
    """The store origin panels follow: PANEL_STORE_ORIGIN, else the host builds' test address. With the slug."""
    url = (os.environ if environment is None else environment).get("PANEL_STORE_ORIGIN", "") or TEST_STORE_ORIGIN
    if not (url.startswith("https://") or url.startswith(BENCH_HOSTS)) or not url.endswith("/"):
        raise SystemExit(
            f"refused: PANEL_STORE_ORIGIN is {url!r}.\n"
            "  A store origin has to be an https:// URL ending in '/': store_url_ok()\n"
            "  refuses anything else, so a panel could not follow a channel under it.")
    slug = url.rstrip("/").rsplit("/", 1)[-1]
    if not re.fullmatch(r"[A-Za-z0-9._-]+", slug):
        raise SystemExit(f"refused: {slug!r}, the last path segment of {url!r}, is not a usable directory name.")
    return url, slug


ORIGIN, SLUG = firmware_origin()

# What a panel is holding when it reads device.json, and how many rows it can
# show. Both are in plugin/plugins/plugin-manager/plugin_manager.c - CAT_MAX
# and SETS_MAX - and both are hard limits rather than preferences:
# cap_https_get refuses a response that does not fit rather than truncating
# it, because truncated JSON parses to nonsense and nobody notices for a week.
# A catalogue this tool writes over that size is a catalogue no panel can
# read, which is not a thing to find out from the field.
PANEL_CAT_MAX = 2048
PANEL_SETS_MAX = 8

# @req PLG-108 - what a row's signature covers, as panel/main/plug_verify.c hashes it; url is deliberately not in it.
SIGNED_FIELDS = ("id", "kind", "version", "bytes", "sha256", "targets", "requires")
LIST_LINE_NAME = {"targets": "target", "requires": "requires"}
SIGNATURE_PATTERN = re.compile(r"[0-9a-f]{768}")   # RSA-3072, the OTA key type, as lowercase hex


def canonical_row(row):
    """The bytes a row's signature covers: a magic line, then one name=value line per field and per list item."""
    lines = ["plug-row-v1"]
    for field in SIGNED_FIELDS:
        values = row[field] if field in LIST_LINE_NAME else [row[field]]
        lines += [f"{LIST_LINE_NAME.get(field, field)}={value}" for value in values]
    if any("\n" in line for line in lines[1:]):
        raise ValueError("a signed field holds a newline")
    return ("\n".join(lines) + "\n").encode()


def sign_row(row, pem):
    """Hex RSA PKCS#1 v1.5 / SHA-256 signature of the row, made with the OTA key. @req PLG-108"""
    made = imagefacts.openssl_with_key(["dgst", "-sha256", "-sign", "{key}"], pem, canonical_row(row))
    if made.returncode:
        raise plugc.Refused(f"could not sign the store row {row['id']}: openssl exit {made.returncode}")
    return made.stdout.hex()


def row_signature_verifies(row, pem):
    """True when `row`'s sig verifies against the public half of the private key `pem`. @req PLG-108"""
    public = imagefacts.openssl_with_key(["pkey", "-in", "{key}", "-pubout"], pem, b"")
    if public.returncode:
        raise Broken("could not derive the public key from the signing key.")
    with tempfile.TemporaryDirectory() as scratch:
        signature = Path(scratch) / "sig"
        signature.write_bytes(bytes.fromhex(row["sig"]))
        return imagefacts.openssl_with_key(["dgst", "-sha256", "-verify", "{key}", "-signature", str(signature)],
                                public.stdout.decode().strip(), canonical_row(row)).returncode == 0


def signing_key():
    return imagefacts.signing_key()

# Capabilities that put a socket on the network the panel is sitting on.
#
# `control` is the device's own console, `keep` is a corner of NVS, `wasm` is
# an interpreter with no I/O of its own, and `store` reaches this origin and
# nothing else - store_url_ok() refuses the rest. None of those four is a way
# onto somebody's LAN. The six below are.
NETWORK_CAPS = {"https", "ssdp", "tcp", "tls", "websocket", "wol"}


def commit():
    try:
        r = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--short", "HEAD"],
                           capture_output=True, text=True, timeout=10)
        return r.stdout.strip() or "unknown"
    except (OSError, subprocess.SubprocessError):
        return "unknown"


# ------------------------------------------------------------------ the tags
#
# Nothing is excluded from the catalogue. #73 is adding a per-plugin
# declaration of what a plugin breaks and why; the store's job is to carry it,
# not to act on it. A store that quietly drops what it disapproves of is a
# store that cannot answer "where did it go" - which is BIZ-11, and the reason
# `withdrawn` is a list here rather than a deletion.
#
# Two tags, arrived at two different ways on purpose.
#
#   broken     DECLARED. Somebody looked at this plugin and wrote down that it
#              does not work. No generator can derive that and none should
#              try. #73's shape is a list of entries naming the rule broken,
#              why it is tolerated, the issue and the date; a bare `true` is
#              accepted too, so that whichever lands is carried without a
#              second change here. Absent today, which is why nothing in this
#              tree is tagged broken yet and no plugin.json was touched to
#              make that so.
#
#   untrusted  DERIVED, from what the plugin resolves to require. It says the
#              image containing this plugin can open connections on the
#              network the panel is sitting on. That is not a defect and not a
#              judgement - net-scan is a scanner and is supposed to - it is
#              the fact BIZ-10 asks to be stated. Derived rather than declared
#              exactly so it cannot be forgotten: a plugin acquires the tag by
#              asking for the capability, in the same commit, with no second
#              file to remember and nothing to keep in step.
#
# Transitively, because that is what an image contains: dlna-renderer asks
# only for upnp.av, and upnp.av is ssdp and https. A tag computed from the
# manifest's own `requires` would call it harmless and be wrong about a
# plugin that speaks to everything on the segment.


def plugin_tags(pid, plugins):
    """`broken` if the manifest says so, `untrusted` if it can reach a LAN."""
    out = []
    p = plugins.get(pid) or {}
    if p.get("broken"):
        out.append("broken")
    try:
        caps = set(plugc.resolve([pid])["caps"])
    except (plugc.Refused, KeyError):
        # It does not compose, so what it would have linked is a guess. Fall
        # back to what it asks for directly and say nothing more than that.
        caps = {r["cap"] for r in p.get("requires", [])}
    if caps & NETWORK_CAPS:
        out.append("untrusted")
    return out


def set_tags(rows):
    """A set shows the worst of what it contains.

    Not the average and not the first: a plugin in an image is linked, not
    loaded (PLG-8), so it holds the whole address space and every capability
    the set carries. One broken plugin is a broken image to whoever flashes
    it, and one plugin that can reach the LAN makes the image one that can.
    """
    seen = set()
    for r in rows:
        seen.update(r.get("tags", []))
    return [t for t in ("broken", "untrusted") if t in seen]


# --------------------------------------------------------------- the plugins


def hardware_text(hardware):
    """A manifest's `hardware` grant in words, or None when it opens no port. @req PLG-104 @req PLG-105 @req PLG-110 @req PLG-124"""
    parts = []
    if (hardware or {}).get("i2c"):
        i2c = hardware["i2c"]
        parts.append(f"I2C bus {i2c['bus']} at {', '.join(i2c['addresses'])}")
    uarts = (hardware or {}).get("uart") or []
    for uart in uarts if isinstance(uarts, list) else [uarts]:
        parts.append(f"UART {uart['port']} up to {uart['baud_max']} baud, a {uart['rx_ring']}-byte receive ring")
    if (hardware or {}).get("ble"):
        ble = hardware["ble"]
        parts.append(f"BLE device {ble['target']}, services {', '.join(ble['services'])}")
    if (hardware or {}).get("network"):   # @req PLG-124
        parts.append("the network: devices on the local network and the internet")
    return "; ".join(parts) or None


def plugin_entry(pid, plugins, withdrawn):
    """One catalogue row, including the rows that say no.

    A store that only lists what works is a store that cannot answer "where did
    it go", which is the question BIZ-11 exists for. So a plugin that has been
    withdrawn, and a plugin that no longer composes, both appear - with the
    reason.
    """
    if pid in withdrawn:
        w = withdrawn[pid]
        return {"id": pid, "state": "withdrawn", "title": pid,
                "version": w.get("version", "?"), "reason": w["reason"],
                "since": w.get("since"), "reaches": w.get("reaches")}

    if pid not in plugins:
        return {"id": pid, "state": "missing", "title": pid, "version": "?",
                "reason": "named in the store's admission list, and not in the "
                          "tree. Either it was deleted without being withdrawn, "
                          "or the list is ahead of the code."}

    p = plugins[pid]
    row = {
        "id": pid,
        "state": "listed",
        "title": p.get("title", pid),
        "version": p["version"],
        "kind": p["kind"],
        "summary": p.get("summary", ""),
        "requires": row_requires(p),
        # carried from the manifest, where it was recorded when
        # the plugin was created, rather than assembled here from the file's
        # location.
        "provenance": p.get("provenance"),
        # stated, even though the honest answer is "nothing".
        "runtime_bounds": p.get("runtime_bounds"),
        # @req PLG-104 @req PLG-105 - what it may open on the board, read before it is installed.
        "hardware": hardware_text(p.get("hardware")),
        "cost": p.get("cost", {}),
        "tags": plugin_tags(pid, plugins),
    }
    if p["kind"] == "python":   # @req PLG-103
        row["tags"] = sorted(set(row["tags"]) | {"experimental"})
        row["install"] = "pushed"
        row["runs_on"] = python_runs_on(p)
        former, bundle = plugc.python_app_bytes(pid), plugc.python_app_bundle(pid)
        row["bytes"] = len(former)
        row["sha256"] = hashlib.sha256(former).hexdigest()
        row["bundle"] = {"bytes": len(bundle), "sha256": hashlib.sha256(bundle).hexdigest()}   # @req PLG-126
    if not row["provenance"]:
        row["state"] = "unlisted"
        row["reason"] = ("no provenance is recorded in its manifest. BIZ-9 "
                         "wants that written when the artefact is created, so "
                         "a catalogue entry cannot invent one here; the plugin "
                         "is admitted to the store when its manifest says "
                         "where it came from.")
    return row


# ------------------------------------------------------------------ the sets


def set_entry(spec, images, plugins):
    """One composed set: its identity, what it resolved to, and its channel."""
    entry = {
        "name": spec["name"],
        "title": spec.get("title", spec["name"]),
        "summary": spec.get("summary", ""),
        "plugins": sorted(spec["plugins"]),
        "target": spec["target"],
        "app": spec.get("app", "panel"),
    }
    try:
        res = plugc.resolve_for_target(spec["plugins"], spec["target"], {})
        tgt = plugc.target(spec["target"])
    except plugc.Refused as e:
        entry["state"] = "refused"
        entry["reason"] = str(e)
        # No set_id: the identifier is computed from what the set resolved to,
        # and this one did not resolve. Everything downstream reads it with
        # .get() for that reason - it used to be a subscript, and one
        # unresolvable set in store.json crashed the whole publish.
        return entry

    sid = plugc.set_id(res, spec["target"])
    entry["set_id"] = sid
    entry["canonical"] = plugc.canonical(res, spec["target"])
    entry["version"] = f"{plugc.base_version()}+{sid}"
    entry["resolved"] = {
        # the image names the exact revisions it was built from,
        # and so does the catalogue entry that offers it.
        "plugins": sorted(f"{p['id']}@{p['version']}"
                          for p in res["plugins"].values()),
        "capabilities": sorted(
            f"{cap}@{o['version']}"
            + (f" (from {o['owner']})" if o["owner"] else " (firmware)")
            for cap, o in res["caps"].items()),
        "components": res["order"],
    }
    # @req PLG-103 - the python apps a panel following this set can be given; a set without python names none.
    apps = sorted(pid for pid, app in plugc.python_apps().items()
                  if not app.get("android_only") and {need["cap"] for need in app.get("requires", [])} <= set(res["caps"]))
    if apps:
        entry["apps"] = apps
    budget = tgt["app_slot_bytes"] - tgt.get("base_app_bytes", 0)
    predicted = plugc.predict(res, spec["target"])
    entry["budget"] = {"bytes": budget, "predicted": predicted,
                       "fits": None if predicted is None else predicted <= budget}

    entry["tags"] = set_tags(
        [{"tags": plugin_tags(p, plugins)} for p in spec["plugins"]])

    img = images.get(sid)
    if img is None:
        entry["state"] = "not-built"
        entry["reason"] = ("no image for this set has been published yet. "
                           "PLG-10 says a request for an unbuilt set is "
                           "answered with a build - there is no build service "
                           "here, so what the store can offer is the sets CI "
                           "composed.")
        return entry

    entry["state"] = "published"
    # The version a channel names is read out of the image it ships, not
    # recomputed beside it: since OTA-5 the image carries the build after the
    # set, and panel_ota.c strcmps the channel against the image once a
    # minute. A channel that named the arithmetic version would differ from
    # every CI-published image, forever. verify() below reads it back a
    # second time with the same reader, which is the whole point of having
    # one. @req OTA-5
    entry["version"] = imagefacts.image_facts(img)["version"]
    entry["image"] = {"name": f"{sid}.bin", "bytes": img.stat().st_size}
    entry["channel"] = f"sets/{sid}/firmware.json"
    entry["follow"] = ORIGIN + entry["channel"]
    return entry


def channel(entry):
    """The manifest a panel following this set fetches.

    Byte for byte the shape panel/main/panel_ota.c already parses - version,
    url, notes - with two fields added. `app` is which application this image
    is, and the panel refuses an image belonging to a different one. `target`
    is which chip it was composed for (PLG-1): esp_https_ota checks image
    format, not chip identity, so a panel that downloaded and wrote an image
    for the wrong chip would only find out from the bootloader, after the
    write - silently, to a device on a wall. Neither is a new update path; the
    existing one now also declines to turn a panel into something else, or
    onto a chip it is not.
    """
    table = imagefacts.table_name(entry["target"])
    return {
        "version": entry["version"],
        "url": f"../../img/{entry['set_id']}.bin",
        "app": entry["app"],
        "target": entry["target"],
        "set": entry["set_id"],
        "plugins": entry["resolved"]["plugins"],
        "notes": f"{entry['title']} - {entry['canonical']}",
        **({"table": table} if table else {}),
    }


# ------------------------------------------------------------------ the page


def esc(x):
    return html.escape(str(x), quote=True)


# What each tag means, said once, on the page, next to the thing it is about.
# A one-word badge with no sentence behind it is a badge people invent a
# meaning for.
TAG_WHY = {
    "broken": "known not to work, and shipped anyway rather than hidden - "
              "the reason is recorded in the plugin's own manifest",
    "untrusted": "this image can open connections on the network the panel is "
                 "on. Not a defect: it is what the plugin asked for, and a "
                 "plugin in an image is linked rather than sandboxed",
    "experimental": "runs on an experimental capability, whose bounds may still move (PLG-102)",
}


def row_requires(manifest):
    """A manifest's requires as `cap range`; a network-granted python app also needs `python-net`, which only a panel
    carrying the session worker announces, and one that uses asyncio `python-async`, which no panel older than it does.
    @req PLG-124 @req PLG-191"""
    out = [f"{need['cap']} {need['range']}" for need in manifest.get("requires", [])]
    if plugc.network_granted(manifest):
        out += [f"python-net {need['range']}" for need in manifest["requires"] if need["cap"] == "python"]
    if plugc.needs_async(manifest):
        out += [f"python-async {need['range']}" for need in manifest["requires"] if need["cap"] == "python"]
    return out


def python_runs_on(app):
    """The targets whose PSRAM tier composes every capability python app `app` requires, and for a network-granted
    or async app the session worker (targets.json `CAP_PYTHON_SESSION`). @req PLG-103 @req PLG-134"""
    wanted = {need["cap"] for need in app.get("requires", [])}
    out = []
    for name, record in sorted(plugc.targets().items()):
        extra = record.get("psram_plugins", [])
        session = (record.get("defines") or {}).get("CAP_PYTHON_SESSION") == 1
        if extra and record.get("psram_bytes", 0) > 0 and wanted <= set(plugc.resolve(extra)["caps"]) \
                and (session or not (plugc.network_granted(app) or plugc.needs_async(app))):
            out.append(name)
    return out


def tag_badges(tags):
    return "".join(f'<span class="tag t-{esc(t)}" title="{esc(TAG_WHY[t])}">'
                   f'{esc(t)}</span> ' for t in tags if t in TAG_WHY)


def plugin_card(p):
    if p["state"] != "listed":
        return (f'<article class="p gone"><h3>{esc(p["title"])} '
                f'<span class="tag">{esc(p["state"])}</span></h3>'
                f'<p class="why">{esc(p.get("reason", ""))}</p>'
                + (f'<p class="why">What this does not reach: '
                   f'{esc(p["reaches"])}</p>' if p.get("reaches") else "")
                + '</article>')
    prov = p.get("provenance") or {}
    needs = ", ".join(p["requires"]) or "nothing"
    return (
        '<article class="p"><h3><label>'
        + ('' if p.get("install") == "pushed" else f'<input type="checkbox" data-plugin="{esc(p["id"])}"> ')
        + f'{esc(p["title"])}</label> '
        f'{tag_badges(p.get("tags", []))}'
        f'<span class="ver">{esc(p["version"])}</span></h3>'
        f'<p>{esc(p["summary"])}</p>'
        f'<dl><dt>needs</dt><dd>{esc(needs)}</dd>'
        + (f'<dt>installs</dt><dd>'
           f'Install from the panel\'s plugin-manager; {esc(p["bytes"])} bytes; '
           f'sha256 {esc(p["sha256"])}; panels: {esc(", ".join(p["runs_on"]) or "none yet")}</dd>'
           if p.get("install") == "pushed" else "") +
        f'<dt>came from</dt><dd>{esc(prov.get("origin", "?"))} &mdash; '
        f'{esc(prov.get("request", ""))}</dd>'
        + (f'<dt>hardware</dt><dd class="warn">{esc(p["hardware"])}</dd>' if p.get("hardware") else "")
        + f'<dt>bounded at runtime by</dt><dd class="warn">'
        f'{esc(p.get("runtime_bounds") or "unstated")}</dd></dl></article>')


def set_card(s):
    if s["state"] != "published":
        return (f'<article class="s gone"><h3>{esc(s["title"])} '
                f'{tag_badges(s.get("tags", []))}'
                f'<span class="tag">{esc(s["state"])}</span></h3>'
                f'<p>{esc(s["summary"])}</p>'
                f'<p class="why">{esc(s.get("reason", ""))}</p></article>')
    return (
        f'<article class="s" data-set="{esc(s["set_id"])}">'
        f'<h3>{esc(s["title"])} {tag_badges(s.get("tags", []))}'
        f'<span class="ver">{esc(s["set_id"])}</span></h3>'
        f'<p>{esc(s["summary"])}</p>'
        f'<dl><dt>plugins</dt><dd>{esc(", ".join(s["resolved"]["plugins"]))}</dd>'
        f'<dt>capabilities</dt><dd>{esc(", ".join(s["resolved"]["capabilities"]))}</dd>'
        + (f'<dt>python apps</dt><dd>{esc(", ".join(s["apps"]))}, pushed after flashing</dd>' if s.get("apps") else "")
        + f'<dt>version</dt><dd>{esc(s["version"])}</dd>'
        f'<dt>image</dt><dd>{s["image"]["bytes"]} bytes of a '
        f'{s["budget"]["bytes"]} byte budget on {esc(s["target"])}</dd>'
        f'<dt>channel</dt><dd class="url">{esc(s["follow"])}</dd></dl>'
        f'</article>')


PAGE = """<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<!-- @req WEB-1 -->
<meta name="robots" content="noindex,nofollow">
<title>{title}</title>
<style>
:root{{color-scheme:dark}}
body{{background:#0e1218;color:#c9d4e2;font:15px/1.55 system-ui,sans-serif;
     margin:0 auto;max-width:60rem;padding:2rem 1.2rem 5rem}}
h1{{font-size:1.4rem;margin:0 0 .2rem}}
h2{{font-size:1.05rem;margin:2.2rem 0 .6rem;color:#7f8ea3;
   text-transform:uppercase;letter-spacing:.08em}}
h3{{font-size:1rem;margin:0 0 .4rem}}
p{{margin:.35rem 0}}
article{{background:#151b23;border:1px solid #222c38;border-radius:8px;
        padding:.9rem 1rem;margin:.6rem 0}}
article.gone{{opacity:.6;border-style:dashed}}
.tag{{background:#3a2020;color:#e2a0a0;border-radius:4px;padding:.05rem .4rem;
     font-size:.75rem;text-transform:uppercase;letter-spacing:.05em;
     cursor:help}}
.t-untrusted{{background:#2f2a17;color:#e0c070}}
.t-broken{{background:#3a1c1c;color:#f0a0a0}}
.ver{{color:#6f7f93;font-size:.8rem}}
.why{{color:#9aa8ba}}
.warn{{color:#e0b070}}
dl{{display:grid;grid-template-columns:11rem 1fr;gap:.15rem .8rem;margin:.5rem 0 0;
   font-size:.85rem}}
dt{{color:#6f7f93}}
dd{{margin:0}}
.url{{font-family:ui-monospace,monospace;word-break:break-all;color:#8fd0a8}}
#sel{{position:sticky;bottom:0;background:#111821;border-top:1px solid #26313f;
     padding:.9rem 1rem;margin-top:2rem}}
button{{background:#1d5f3f;color:#eaf6ef;border:0;border-radius:6px;
       padding:.5rem 1rem;font:inherit;cursor:pointer}}
button[disabled]{{background:#2a323c;color:#6f7f93;cursor:default}}
#log{{font-family:ui-monospace,monospace;font-size:.8rem;color:#8fa0b4;
     white-space:pre-wrap;margin-top:.6rem}}
</style>
</head><body>
<h1>{title}</h1>
<p class="why">{note}</p>

<h2>What installing means here</h2>
<article>
<p>A plugin is compiled into a firmware image, not loaded into one
(<b>PLG-1</b>). So there is nothing to download onto a panel and nothing to run
on it: what this store offers is <em>images</em>, one per composed set, each
identified by the same set hash the composer computes and the firmware reports
in its version string (<b>PLG-5</b>).</p>
<p>Choosing a set changes which manifest a panel follows. From there the panel
does what it already did once a minute: fetch the manifest, notice the version
is not the one it is running, and install it &mdash; signed, on probation,
rolled back if it cannot prove it still works (<b>OTA-2</b>, <b>OTA-3</b>,
<b>OTA-4</b>). There is no second update path, and this store did not add
one.</p>
<p class="warn">A plugin in an image is not sandboxed. It is linked, so it has
the whole address space and every capability the set carries (<b>BIZ-10</b>).
What is admitted here is admitted at build time and nowhere else
(<b>PLG-8</b>) &mdash; which is worth reading twice before following a set
containing a network scanner.</p>
</article>

<h2>What the badges mean</h2>
<article>
<p><span class="tag t-untrusted">untrusted</span> the image can open
connections on the network the panel is sitting on, because something in it
asked for that capability. It is derived from the plugins, not declared, so it
cannot be forgotten - and it is a statement, not a warning: a network scanner
is supposed to scan. <b>BIZ-10</b>.</p>
<p><span class="tag t-broken">broken</span> somebody looked at this and wrote
down that it does not work, in the plugin's own manifest, with the reason.</p>
<p class="why">Neither one hides anything. A store that quietly drops what it
disapproves of cannot answer &ldquo;where did it go&rdquo;, which is what
<b>BIZ-11</b> is for, and a set shows the worst of what it contains because a
plugin in an image is linked, not sandboxed.</p>
</article>

<h2>Plugins</h2>
{plugins}

<h2>Composed sets</h2>
{sets}

<h2>Withdrawn</h2>
<article class="gone"><p class="why">{withdrawn_note}</p></article>
{withdrawn}

<div id="sel">
  <div id="chosen">Nothing chosen.</div>
  <div id="channel" class="url"></div>
  <p><button id="follow" disabled>Point a connected board at this set</button>
  <span class="why">&mdash; over the console, the same door the bring-up page
  uses. It writes one line: <code>follow &lt;url&gt;</code>.</span></p>
  <div id="log"></div>
</div>

<script>
{js}
</script>
</body></html>
"""

# The page's script. Kept as one string with no imports so that
# tools/test_store_page.js can pull it out of the generated file and run the
# real thing rather than a copy - the same bargain tools/test_page.js makes
# with the bring-up page.
JS = r"""
'use strict';
const CATALOGUE = __DATA__;

// Which sets exist for a chosen collection of plugins. A store cannot offer an
// arbitrary combination: the image has to have been composed, so an
// unrecognised selection is a real answer and the page says so rather than
// pretending a build is a click away.
function match(ids) {
  const want = ids.slice().sort().join('+');
  return CATALOGUE.sets.filter(s =>
    s.state === 'published' && s.plugins.slice().sort().join('+') === want);
}

const state = {chosen: [], set: null};

function chosen(id, on) {
  const i = state.chosen.indexOf(id);
  if (on && i < 0) state.chosen.push(id);
  if (!on && i >= 0) state.chosen.splice(i, 1);
  render();
}

function render() {
  const found = match(state.chosen);
  state.set = found.length ? found[0] : null;
  const chosenEl = document.getElementById('chosen');
  const chanEl = document.getElementById('channel');
  const btn = document.getElementById('follow');
  if (!state.chosen.length) {
    chosenEl.textContent = 'Nothing chosen.';
    chanEl.textContent = '';
    btn.disabled = true;
    return;
  }
  if (!state.set) {
    chosenEl.textContent = state.chosen.join(' + ')
      + ' — no image has been composed for that combination. The store '
      + 'offers the sets somebody built; a new one costs a build (PLG-10).';
    chanEl.textContent = '';
    btn.disabled = true;
    return;
  }
  chosenEl.textContent = state.set.title + ' — set ' + state.set.set_id
    + ', version ' + state.set.version + '. Following this channel is what '
    + 'installs it: the panel fetches it on its next check and updates itself.';
  chanEl.textContent = state.set.follow;
  btn.disabled = false;
}

function say(msg) {
  const el = document.getElementById('log');
  el.textContent = (el.textContent ? el.textContent + '\n' : '') + msg;
}

// One line down the console the bring-up page already talks to. Not a second
// update path: it tells the panel which manifest to track, and the panel's own
// once-a-minute check does the rest.
async function follow(serial) {
  if (!state.set) return false;
  const url = state.set.follow;
  if (!serial) {
    say('This browser has no Web Serial. Send this to the board yourself:');
    say('  follow ' + url);
    return false;
  }
  let port;
  try {
    port = await serial.requestPort();
    await port.open({baudRate: 115200});
  } catch (e) {
    say('No board: ' + (e && e.message || e));
    return false;
  }
  const enc = new TextEncoder();
  const w = port.writable.getWriter();
  await w.write(enc.encode('follow ' + url + '\n'));
  w.releaseLock();
  say('sent: follow ' + url);

  const r = port.readable.getReader();
  const dec = new TextDecoder();
  let buf = '', answered = false;
  for (let i = 0; i < 40 && !answered; i++) {
    const {value, done} = await r.read();
    if (done) break;
    buf += dec.decode(value);
    let nl;
    while ((nl = buf.indexOf('\n')) >= 0) {
      const line = buf.slice(0, nl).trim();
      buf = buf.slice(nl + 1);
      if (!line) continue;
      say(line);
      if (line.indexOf('"t":"store"') >= 0) answered = true;
    }
  }
  r.releaseLock();
  return answered;
}

function wire() {
  const boxes = document.querySelectorAll('input[data-plugin]');
  for (const box of boxes) {
    box.addEventListener('change', () =>
      chosen(box.getAttribute('data-plugin'), box.checked));
  }
  document.getElementById('follow').addEventListener('click', () =>
    follow(typeof navigator !== 'undefined' ? navigator.serial : null));
  render();
}

if (typeof window !== 'undefined') {
  window.__store = {match, chosen, follow, render, state, CATALOGUE, wire};
  if (typeof document !== 'undefined' && document.readyState !== 'loading') wire();
  else if (typeof document !== 'undefined')
    document.addEventListener('DOMContentLoaded', wire);
}
"""


def check_sets_admitted(spec, withdrawn):
    """Refuse a set that composes a plugin `listed`/`withdrawn` says nothing
    about.

    A set's own `plugins` and the admission list are two separate lists in
    store.json, and nothing before this checked them against each other -
    the same drift `shipped`'s own summary already names for the other
    direction (a set naming a plugin build.yml does not compose; samsung-tv,
    #423, --require-set is that guard). This is a plugin build.yml *does*
    compose, that nothing told this catalogue about: plugin_entry() never
    emits a row for it, so the human-facing store says nothing about a
    plugin it ships. mqtt-link was exactly this, caught by reading the sets
    by hand rather than by anything refusing the build.
    """
    admitted = set(spec.get("listed", [])) | set(withdrawn)
    for s in spec.get("sets", []):
        missing = sorted(p for p in s["plugins"] if p not in admitted)
        if missing:
            raise Broken(
                f"set {s['name']!r} composes {', '.join(missing)}, not in "
                "plugin/store/store.json's own `listed` or `withdrawn` - "
                "so it would ship with no catalogue row of its own.")


def check_sets_shippable(spec):
    """Refuse a set for a shipping target that lacks what every published
    image carries (plugin/flashable.json's shipped_set). @req PLG-100

    The bench target's rows are held to no shipping rule by the composer
    either (plugc.refuse_if_ram_under says why), so not to this one. A
    target plugc does not know is left for set_entry() to record as refused.
    """
    lacking = []
    for s in spec.get("sets", []):
        try:
            bench = plugc.bench_target(plugc.target(s["target"]))
        except plugc.Refused:
            continue
        missing = [] if bench else plugc.missing_from_shipped(s["plugins"])
        if missing:
            lacking.append(f"{s['target']} set {s['name']!r} lacks "
                           + ", ".join(missing))
    if lacking:
        why = ("every image the store offers carries it (PLG-100), so a panel "
               "following the set would lose the screen a server drives")
        raise Broken("; ".join(lacking) + f" - {why}.")


def set_images(images_dir):
    """set-<sid>.bin by set id; a -dev twin rides beside its set, never as one."""
    if not images_dir:
        return {}
    return {f.stem[len("set-"):]: f
            for f in sorted(Path(images_dir).rglob("set-*.bin"))
            if not f.stem.endswith("-dev")}


def publish_channel(hidden, d, s, img):
    """A set's image, its -dev twin if built, and a channel naming each key's. @req OTA-2"""
    sid = s["set_id"]
    named = {"release": (f"../../img/{sid}.bin", img.read_bytes())}
    dev = img.with_name(img.stem + "-dev.bin")
    if dev.exists():
        named["dev"] = (f"../../img/{sid}-dev.bin", dev.read_bytes())
    for url, blob in named.values():
        (hidden / "img" / Path(url).name).write_bytes(blob)
    man = channel(s)
    keyed = imagefacts.key_images(named)
    if keyed:
        man["images"] = keyed
    imagefacts.write_manifest(d / "firmware.json", man, bool(keyed))


def app_entry(app, key=None):
    """One apps.json row, `id` first (PLG-79). Python rows stay unsigned: DEC-163 trusts tap and sha256 there. @req PLG-108"""
    entry = {"id": app["id"], "kind": app["kind"], "version": app["version"], "requires": app["requires"], "url": f"apps/{app['id']}.json",
             "bytes": app["bytes"], "sha256": app["sha256"], "targets": app["runs_on"]}
    if "bundle" in app:   # @req PLG-126: what a panel announcing `bundle` takes instead
        entry["bundle"] = {"url": f"apps/{app['id']}.fbnd", **app["bundle"]}
    if key and entry["kind"] != "python":
        entry["sig"] = sign_row(entry, key)
    return entry


def write_apps(hidden, catalogue, key=None):
    """@req PLG-79 - apps.json and one bundle per python app (PLG-126); additive, so a panel that never reads it is unchanged."""
    apps = [row for row in catalogue["plugins"] if row["state"] == "listed" and row.get("kind") == "python"]
    (hidden / "apps").mkdir(exist_ok=True)
    for app in apps:
        (hidden / "apps" / f"{app['id']}.json").write_bytes(plugc.python_app_bytes(app["id"]))
        (hidden / "apps" / f"{app['id']}.fbnd").write_bytes(plugc.python_app_bundle(app["id"]))
    (hidden / "apps.json").write_text(json.dumps({"apps": [app_entry(app, key) for app in apps]}, separators=(",", ":")) + "\n")


def build(out, images_dir=None):
    """Write the whole store into `out`. Returns the catalogue."""
    spec = json.loads(STORE.read_text())
    _, plugins, _ = plugc.load()
    plugins = {**plugins, **plugc.python_apps()}
    withdrawn = {w["plugin"]: w for w in spec.get("withdrawn", [])}
    check_sets_admitted(spec, withdrawn)
    check_sets_shippable(spec)

    images = set_images(images_dir)

    cat = {
        "catalogue": 1,
        "title": spec.get("title", "Plugin store"),
        "origin": ORIGIN,
        "generated": {"commit": commit(), "base": plugc.base_version()},
        "note": ("A catalogue of plugins and of the images composed from them. "
                 "Following a set's channel is what installs it; the image "
                 "arrives down the update path the panel already has."),
        "plugins": [plugin_entry(p, plugins, withdrawn)
                    for p in spec.get("listed", [])],
        "sets": [set_entry(s, images, plugins) for s in spec.get("sets", [])],
        "withdrawn": [plugin_entry(p, plugins, withdrawn) for p in withdrawn],
    }

    hidden = out / SLUG
    (hidden / "sets").mkdir(parents=True, exist_ok=True)
    (hidden / "img").mkdir(parents=True, exist_ok=True)

    (hidden / "catalogue.json").write_text(json.dumps(cat, indent=2) + "\n")

    # @req PLG-1
    # The same catalogue, for the thing that has 96 KB of heap.
    #
    # A panel needs the sets it could follow and their names. It does not need
    # provenance, withdrawal reasons or a summary written for a person - and
    # the difference is not marginal: the human catalogue is an order of
    # magnitude larger, and the first panel to fetch it refused it for being
    # over its buffer. Both are written here, in one pass from one structure,
    # so a set cannot appear in one and not the other.
    device = {
        "catalogue": 1,
        "origin": ORIGIN,
        "generated": cat["generated"],
        # A set that did not resolve has no identifier, because the identifier
        # is computed from what it resolved to. There is nothing a panel could
        # be told about it that it could act on, and catalogue.json keeps it
        # with its reason for the person who wants to know why.
        "sets": [{"id": s["set_id"],
                  "name": s["name"],
                  "title": s.get("title", s["name"]),
                  "state": s["state"],
                  "app": s.get("app", "panel"),
                  "target": s.get("target", ""),
                  **({"tags": s["tags"]} if s.get("tags") else {})}
                 for s in cat["sets"] if s.get("set_id")],
    }
    (hidden / "device.json").write_text(
        json.dumps(device, separators=(",", ":")) + "\n")

    write_apps(hidden, cat, signing_key())

    for s in cat["sets"]:
        if s["state"] != "published":
            continue
        d = hidden / "sets" / s["set_id"]
        d.mkdir(parents=True, exist_ok=True)
        publish_channel(hidden, d, s, images[s["set_id"]])

    (hidden / "index.html").write_text(PAGE.format(
        title=esc(cat["title"]),
        note=esc(cat["note"]),
        plugins="\n".join(plugin_card(p) for p in cat["plugins"]),
        sets="\n".join(set_card(s) for s in cat["sets"]),
        withdrawn_note=esc(
            "A removal reaches what we hold and no further (BIZ-11). Taking a "
            "plugin out of this store is a composition without it and a "
            "publish down the update path - an ordinary image, signed and on "
            "probation like any other. It does not reach a panel that is off, "
            "or one whose owner does not follow a channel we publish."),
        withdrawn="\n".join(plugin_card(p) for p in cat["withdrawn"]),
        js=JS.replace("__DATA__", json.dumps(cat)),
    ))

    # @req WEB-1
    # The root gives nothing away and crawlers are told to leave. Written only
    # if absent: when CI runs this into the same tree as tools/imagefacts.py, that
    # file has already written its own and overwriting it would be one tool
    # quietly undoing another.
    for name, body in (("robots.txt", "User-agent: *\nDisallow: /\n"),
                       (".nojekyll", ""),
                       ("index.html", '<!doctype html>\n<html lang="en"><head>'
                        '<meta charset="utf-8">\n<meta name="robots" '
                        'content="noindex,nofollow">\n<title></title>\n'
                        '</head><body></body></html>\n')):
        f = out / name
        if not f.exists():
            f.write_text(body)
    return cat


# ---------------------------------------------------------------- verifying


class Broken(Exception):
    """The assembled store is one no panel should be given."""


def check_apps(out, hidden):
    """@req PLG-79 - every apps.json entry starts with its id and its file has the bytes and sha256 it names."""
    path = hidden / "apps.json"
    if not path.exists():
        raise Broken(f"{path.relative_to(out)} was not written; a panel's Install has nothing to read.")
    try:
        apps = json.loads(path.read_bytes())["apps"]
    except (json.JSONDecodeError, KeyError) as error:
        raise Broken(f"apps.json does not parse as an apps list: {error!r}") from error
    for app in apps:
        if next(iter(app), None) != "id":
            raise Broken(f"apps.json entry {app.get('id')!r} does not start with its id; a panel starts a row there.")
        missing = [field for field in ("id", "kind", "version", "requires", "url", "bytes", "sha256", "targets") if field not in app]
        if missing:
            raise Broken(f"apps.json entry {app.get('id')!r} has no {', '.join(missing)}.")
        data = checked_file(hidden, app["id"], app)
        if app["kind"] == "python":
            check_python_files(hidden, app, data)
        if "sig" in app:
            check_row_signature(app)


def checked_file(hidden, app_id, file):
    """The bytes of the store file `file` names, once they match its bytes and sha256 and it lies inside the store."""
    module = (hidden / file["url"]).resolve()
    if not module.is_relative_to(hidden) or not module.is_file():
        raise Broken(f"app {app_id}: {file['url']} is not a file inside the store.")
    data = module.read_bytes()
    if len(data) != file["bytes"]:
        raise Broken(f"app {app_id}: apps.json says {file['bytes']} bytes, the file has {len(data)}.")
    if hashlib.sha256(data).hexdigest() != file["sha256"]:
        raise Broken(f"app {app_id}: the file does not match the sha256 in apps.json.")
    return data


def check_python_files(hidden, app, former):
    """@req PLG-126 - a python row's file is the app's former form, and its `bundle` names the app's bundle."""
    if former != plugc.python_app_bytes(app["id"]):
        raise Broken(f"app {app['id']}: {app['url']} is not the app's document with its script.")
    if not isinstance(app.get("bundle"), dict) or {"url", "bytes", "sha256"} - set(app["bundle"]):
        raise Broken(f"app {app['id']}: its entry has no bundle with url, bytes and sha256 (PLG-126).")
    check_app_bundle(app["id"], checked_file(hidden, app["id"], app["bundle"]))


def check_app_bundle(app_id, data):
    """@req PLG-126 - the bundle reads back, every entry checked, to the plugin's own manifest, document and script."""
    try:
        _, entries = lumibundle.read(data)
    except lumibundle.BundleError as error:
        raise Broken(f"app {app_id}: its bundle does not read back ({error}).") from error
    want = {name: data for _, name, data in plugc.python_app_files(app_id)}
    got = {entry.name: body for entry, body in entries}
    if got != want:
        raise Broken(f"app {app_id}: its bundle holds {sorted(got)}, not the plugin's {sorted(want)} as they are on disk.")


def check_row_signature(app):
    """@req PLG-108 - a present sig has the shape of an RSA-3072 signature, covers the listed fields, and verifies when the key is at hand."""
    if not isinstance(app["sig"], str) or not SIGNATURE_PATTERN.fullmatch(app["sig"]):
        raise Broken(f"app {app['id']}: sig is not 768 lowercase hex characters.")
    try:
        canonical_row(app)
    except (KeyError, TypeError, ValueError) as error:
        raise Broken(f"app {app['id']}: the signed fields {', '.join(SIGNED_FIELDS)} are not all present and plain: {error!r}") from error
    key = signing_key()
    if key and not row_signature_verifies(app, key):
        raise Broken(f"app {app['id']}: sig does not verify against the signing key.")


def verify(out, require_sets=()):
    """Read the tree back off the disk and refuse a store a panel cannot use.

    @req OTA-3
    @req PLG-5

    Written as a reader, not as a second copy of the writer's beliefs: it opens
    the files that are about to be pushed, and the version a channel names is
    checked against the esp_app_desc_t inside the image the channel points at,
    using tools/imagefacts.py's reader. That is code with nothing in common with
    the code that wrote the manifest, which is the only kind of check worth
    calling one - and it is the same bargain the pages job already makes for
    the flashing page's own firmware.json.

    The asymmetry that makes this worth failing a build over: an empty store
    leaves a panel saying "the store lists no published set", which is useless
    and honest. A store naming a set whose image is not there leaves a panel
    *following* it - and then failing an OTA, on a wall, against a 404. The
    second is strictly worse than the first, so it does not get published.
    """

    out = Path(out).resolve()
    hidden = out / SLUG
    dev_path = hidden / "device.json"
    if not dev_path.exists():
        raise Broken(f"{dev_path} was not written. The store's entire path is "
                     "absent, which is\n  #60 exactly: plugin_manager.c asks "
                     "for device.json first and gets a 404.")

    raw = dev_path.read_bytes()
    try:
        dev = json.loads(raw)
    except json.JSONDecodeError as e:
        raise Broken(f"{dev_path} does not parse: {e}") from e

    if dev.get("origin") != ORIGIN:
        raise Broken(f"device.json says its origin is {dev.get('origin')!r}, "
                     f"and the firmware\n  looks at {ORIGIN!r}.")

    # The panel's buffer: cap_https_get refuses an oversize response, so every panel would reject this catalogue.
    if len(raw) > PANEL_CAT_MAX:
        raise Broken(f"device.json is {len(raw)} bytes and a panel holds "
                     f"{PANEL_CAT_MAX}\n  (CAT_MAX in plugin_manager.c). It "
                     "would be refused unread by every panel\n  in the field. "
                     "Trim a title, or drop a set from plugin/store/store.json.")

    check_apps(out, hidden)
    published = [s for s in dev.get("sets", []) if s.get("state") == "published"]
    checked = []
    for s in published:
        sid = s["id"]
        chan = hidden / "sets" / sid / "firmware.json"
        if not chan.exists():
            raise Broken(f"the store lists set {sid} as published and there is "
                         f"no channel at\n  {chan.relative_to(out)}. A panel "
                         "that followed it would get a 404 once a minute.")
        try:
            manifest = imagefacts.manifest_json(chan.read_text())
        except json.JSONDecodeError as e:
            raise Broken(f"{chan.relative_to(out)} does not parse: {e}") from e

        for field in ("version", "url", "app"):
            if not manifest.get(field):
                raise Broken(f"{chan.relative_to(out)} has no {field!r}. "
                             "panel_ota.c reads that field.")

        # Where the panel would actually go. The URL is relative to the
        # manifest, which is how panel_ota.c resolves it, and it has to land
        # inside the origin: store_url_ok() refuses a channel that leaves it,
        # so an image published outside is an image no panel will accept.
        image = (chan.parent / manifest["url"]).resolve()
        if not image.is_file():
            raise Broken(f"set {sid}'s channel points at {manifest['url']} and "
                         f"there is no file there.\n  This is the failure "
                         "worth failing a build over: the panel follows it and "
                         "then\n  fails an OTA against a missing image.")
        if not image.is_relative_to(hidden):
            raise Broken(f"set {sid}'s image resolves to {image}, outside the "
                         f"store's own origin.\n  store_url_ok() refuses a "
                         "channel that walks out of it, so no panel would\n  "
                         "install this.")

        # And the claim against the artefact. The manifest's version was
        # written from plugc's arithmetic; this reads it out of the binary.
        facts = imagefacts.image_facts(image)
        if facts["version"] != manifest["version"]:
            raise Broken(f"set {sid}: the channel names version "
                         f"{manifest['version']!r} and the image it\n  points at "
                         f"calls itself {facts['version']!r}. panel_ota.c "
                         "strcmps those two\n  once a minute; publishing them "
                         "different is every panel in the field\n  "
                         "downloading this image, forever.")
        if facts["set_id"] != sid:
            raise Broken(f"the store files set {sid} under that name and the "
                         f"image in it was\n  composed as "
                         f"{facts['set_id']!r}.")
        checked.append((sid, manifest["version"], image.stat().st_size))

    missing = [s for s in require_sets if s not in {c[0] for c in checked}]
    if missing:
        raise Broken(
            "the store does not publish " + ", ".join(missing) + ".\n"
            "  That is the set this build composed and is about to hand "
            "somebody to flash.\n  A panel running it would open the plugin "
            "manager and be offered every set\n  except the one it is on. "
            "Either no image reached --images, or\n  plugin/store/store.json "
            "does not name that composition.")

    if len(published) > PANEL_SETS_MAX:
        print(f"  warning: {len(published)} published sets and a panel shows "
              f"{PANEL_SETS_MAX} (SETS_MAX);\n           the rest are in the "
              "document and off the end of the screen.")

    print(f"verified {dev_path.relative_to(out.parent)}: {len(raw)} bytes of "
          f"{PANEL_CAT_MAX}, {len(published)} published set(s)")
    for sid, ver, size in checked:
        print(f"  {sid}  {ver}  {size} bytes, channel and image agree")
    return checked


def main():
    if not os.environ.get("PANEL_STORE_ORIGIN"):
        raise SystemExit("refused: PANEL_STORE_ORIGIN is not set: the store is published where the panels "
                         "look, and that address is this build setting (panel/main/CMakeLists.txt).")
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    ap.add_argument("out", nargs="?", default="store-site")
    ap.add_argument("--images", help="directory holding set-<setid>.bin")
    ap.add_argument("--require-set", action="append", default=[], metavar="ID",
                    help="fail unless this set is published with a working "
                         "channel. CI passes the set it just composed, read "
                         "out of the image, so the panel somebody flashes can "
                         "always see itself in the store.")
    a = ap.parse_args()

    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    # build() can now refuse before it writes anything: plugc.load() (a
    # duplicate plugin id or capability name) or its own listed/withdrawn
    # check above (a set composing a plugin admitted nowhere). Printed
    # cleanly, the way every other refusal in this file already is,
    # instead of a traceback.
    try:
        cat = build(out, a.images)
    except (plugc.Refused, Broken) as e:
        print(f"refused: {e}", file=sys.stderr)
        return 1

    listed = sum(1 for p in cat["plugins"] if p["state"] == "listed")
    published = sum(1 for s in cat["sets"] if s["state"] == "published")
    print(f"wrote {out / SLUG}/index.html — {listed} of {len(cat['plugins'])} "
          f"plugins listed, {published} of {len(cat['sets'])} sets published, "
          f"{len(cat['withdrawn'])} withdrawn; root is blank, store hidden "
          f"under /{SLUG}/")
    for s in cat["sets"]:
        if s["state"] != "published":
            print(f"  {s['name']:<10} {s['state']}: {s.get('reason', '')[:90]}")

    # Nothing leaves here unread. See verify().
    try:
        verify(out, a.require_set)
    except Broken as e:
        print(f"refused: {e}", file=sys.stderr)
        return 1
    return 0


# What "ship the store with the firmware" was taken to mean
# ---------------------------------------------------------
#
# Two readings, and they cost differently.
#
# The one taken: the firmware carries the store's *location* - ORIGIN above,
# compiled into panel/main/store_url.h - and the catalogue is fetched. The
# store is published by the same CI job, into the same site, in the same push
# as the images it points at, so it ships with the firmware in the sense that
# matters: they are one artefact and cannot be out of step with each other.
#
# The one refused: baking the catalogue into the image so it can be browsed
# offline. It fails on its own terms. BIZ-11 wants a withdrawal to be able to
# reach a panel, and a baked catalogue can only be corrected by shipping a new
# image - so a panel would go on advertising a withdrawn plugin until it took
# an update, and the update is the thing you were trying to tell it about. It
# also cannot name a set composed after the image was built, so an offline
# store can only ever offer the past. And it is not free: the plugin budget on
# the small board is about half a megabyte for a whole set, which is not a
# place to spend kilobytes on catalogue text.
#
# What that reading would have needed, if someone wants it later: the catalogue
# rendered to a C array at build time, a generator step in panel/CMakeLists.txt,
# a screen to show it on, and an explicit statement that what is shown is as
# old as the image. The location approach needs none of those and gets a fresh
# catalogue for the cost of an HTTPS GET the panel already knows how to make.


if __name__ == "__main__":
    sys.exit(main())
