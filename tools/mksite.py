#!/usr/bin/env python3
"""
Generate the install page from boards/*.yml.

The board files are the single source of truth: adding a board or correcting
a spec updates this page, the manifests and the build matrix together, rather
than leaving three places to drift apart.

The page itself is one guided flow rather than a button. Bringing up a board
is four steps that have to happen in order, each of which hands something to
the next - the port, the chip's identity, the configuration - and every one of
those handovers used to be a thing the operator had to know about.
"""
# @req CI-2
# @req HW-1
# @req WEB-1
# @req WEB-2
# @req WEB-3
# @req WEB-16
import base64
import functools
import hashlib
import html
import json
import os
import re
import shutil
import sys
import urllib.parse
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import experimental_boards  # noqa: E402
import fetchdep  # noqa: E402
import firstflash  # noqa: E402
import boardpages  # noqa: E402
OUT = Path(sys.argv[1] if len(sys.argv) > 1
           and not sys.argv[1].startswith("-") else "site")
# Moved to boardsite.py and imagefacts.py (R56); named here so the page and the callers of mksite.<name> keep working.
from boardsite import ASSUMED_FLASH_MB, CHAIN_NOTE, CHIP_FAMILY, NVS_ROW_KEYS, PART_FLASH, PICK_WHY, backlight_setup, battery_sense_setup, board_manifests, board_setup, build_flash_mb, build_target, busy_missing, composed_line, coprocessor_setup, drivable, dsi_fields, expander_extras, expander_low, expander_setup, expander_touch_int, experimental_drivers, facts_source, flash_fields, flash_of, flash_phrase, flow_map, inch_of, init_spi_pins, install_boards, install_entry, is_verified, keys_field, left_out_entry, light_setup, line_composer, manifest, nvsimage_source, output_setup, package_root, parse_scalar, part_flash_mb, part_setup, pick_build, pick_entry, pick_status, power_setup, read_board, read_board_text, rgb_fields, rotation_setup, same_kind, setup_record, size_setup, support_marks, touch_flip_setup, touch_setup, unsupported_why, untried_facts, wake_setup, window_setup, with_flash, with_untried_drivers  # noqa: E402,F401
from imagefacts import APP_DESC_MAGIC, APP_DESC_OFFSET, APP_ELF_SHA_OFFSET, EXPERIMENTAL_SUFFIX, IMAGE_MAGIC, KEY_AT, KEY_LEN, MANIFEST_READ_BYTES, MANIFEST_SIGNED_BYTES, PARTITION_TABLE_OFFSET, SIGNATURE_LINE, SIGNING_KEY_VARIABLE, SIG_SECTOR, app_descriptor, block_key, builds_for, chip_builds, chip_families, chip_of, class_targets, cmd_inspect, family_of, image_build, image_facts, image_fields, image_key, image_read, image_segments, key_images, manifest_json, map_symbols, missing_first_flashes, nvs_slot, openssl_with_key, ota_manifest, part_entry, partition_table, parts_of, refuse_over_budget, refuse_unbootable_flash, refuse_uncomposed, refuse_unnumbered, revisions_of, sign_bytes, signing_key, table_dicts, table_name, table_of, write_manifest  # noqa: E402,F401

# @req WEB-1
# The flashing tool is published under an unguessable 5-character path rather
# than at the site root. The root reveals nothing and nothing links to the
# tool, so the page is reachable only by someone who already knows the path.
# Security through obscurity, stated as exactly that: it keeps the tool off
# crawlers and casual visitors, not a determined search. The slug lives in
# this file; the repo is private, so it is not itself public.
SLUG = "cvsfl"
ROBOTS = "User-agent: *\nAllow: /boards/\nDisallow: /\n"

# @req SEC-34 - the libraries the pages run, each from its pin (tools/deps/): served by the site, never by another host.
THIRD_PARTY = {name: json.loads((ROOT / "tools" / "deps" / f"{name}.json").read_text()) for name in ("esptool-js", "yaml")}


def third_party(name):
    """The site directory of a pinned package, relative to the pages."""
    return f"third-party/{name}-{THIRD_PARTY[name]['version']}"


def tree_digest(directory, files):
    """One sha256 over each file's path under `directory` and its bytes."""
    digest = hashlib.sha256()
    for path in sorted(files, key=lambda path: path.relative_to(directory).as_posix()):
        digest.update(path.relative_to(directory).as_posix().encode() + b"\0" + hashlib.sha256(path.read_bytes()).digest())
    return digest.hexdigest()


def publish_third_party(hidden):
    """Each pinned package's scripts and licence beside the pages; refused when the files do not hash to the pin."""
    for name, pin in THIRD_PARTY.items():
        fetched = fetchdep.source_dir(ROOT / "tools" / "deps" / f"{name}.json")
        source = fetched / pin["publishes"]
        files = [path for path in source.glob(pin["files"]) if path.is_file()]
        got = tree_digest(source, files)   # the cache is not trusted: fetchdep checks the archive only when it downloads it
        if got != pin["published_sha256"]:
            raise SystemExit(f"refused: {name} {pin['version']}: the files hash to {got}, the pin says {pin['published_sha256']}; remove {fetched} to fetch it again")
        for path in files:
            target = hidden / third_party(name) / path.relative_to(source)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, target)
        shutil.copyfile(fetched / "package" / "LICENSE", hidden / third_party(name) / "LICENSE")


INLINE_SCRIPT = re.compile(r"<script\b(?![^>]*\ssrc=)[^>]*>(.*?)</script>", re.S)


def with_script_policy(page):
    """The page under a policy that runs the site's scripts and the inline ones it holds now, and no other. @req SEC-34"""
    named = " ".join(sorted({"'sha256-" + base64.b64encode(hashlib.sha256(body.encode()).digest()).decode() + "'"
                             for body in INLINE_SCRIPT.findall(page)}))
    policy = f"script-src 'self' {named}; object-src 'none'; base-uri 'none'"
    if page.count('<meta charset="utf-8">') != 1:
        raise SystemExit("refused: a page without exactly one <meta charset=\"utf-8\"> would publish without its script policy")
    return page.replace('<meta charset="utf-8">', f'<meta charset="utf-8">\n<meta http-equiv="Content-Security-Policy" content="{policy}">', 1)


def spec_row(label, value, unverified):
    v = html.escape(str(value))
    if str(value) == "unknown":
        return f'<div class="k">{label}</div><div class="v unknown">unknown</div>'
    mark = ' <span class="tag">unverified</span>' if unverified else ""
    return f'<div class="k">{label}</div><div class="v">{v}{mark}</div>'


def board_card(b):
    p, t, m = b.get("panel", {}), b.get("touch", {}), b.get("mcu", {})
    rows = "".join([
        spec_row("Panel", f'{p.get("width","?")}×{p.get("height","?")} '
                          f'{p.get("interface","?")}', p.get("unverified", False)),
        spec_row("Controller", p.get("controller", "unknown"), p.get("unverified", False)),
        spec_row("Touch", t.get("controller", "unknown"), t.get("unverified", False)),
        spec_row("MCU", m.get("chip", "unknown"), m.get("unverified", False)),
        # The board files write psram_mb/flash_mb and carry their own
        # per-field unverified flags; reading "psram" off the generic
        # unverified flag showed every board as "unknown", verified.
        spec_row("PSRAM", m.get("psram_mb", "unknown"),
                 m.get("psram_unverified", m.get("unverified", False))),
        spec_row("Flash", m.get("flash_mb", "unknown"), m.get("unverified", False)),
    ])
    classes = " ".join(f'<code>{html.escape(c)}</code>' for c in b.get("lumilang_classes", []))
    # @req WEB-4 - what installing costs on this board, from its own file.
    note = (f'<p class="notice warn">{html.escape(str(b["install_note"]))}</p>'
            if b.get("install_note") else "")
    return f'''
    <article class="board">
      <header>
        <h3>{html.escape(str(b.get("name", b["id"])))}</h3>
        <span class="sku">{html.escape(str(b.get("sku", "")))}</span>
      </header>
      <div class="specs">{rows}</div>
      <p class="classes">LumiLang size classes: {classes or "—"}</p>{note}
    </article>'''


def missing_updates(manifest):
    """The published targets with two app slots (targets.json) that `manifest`, a firmware.json, has no entry for: such a
    panel would hear "no firmware for this chip" at every check. A one-slot class is updated by its loader and has no entry
    of its own yet. @req OTA-17 @req HW-208"""
    targets = json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"]
    offered = {manifest.get("target"), *manifest.get("chips", {})}
    return sorted(name for name, target in targets.items() if target.get("publish") and target["slots"] > 1 and name not in offered)


def refuse_missing_updates(firmware):
    """Stops a site whose panels would find no update: its firmware.json leaves out a published target. @req OTA-17"""
    feed = firmware / "firmware.json"
    missing = missing_updates(json.loads(feed.read_bytes().split(b"\nsig ")[0]) if feed.is_file() else {})
    if missing:
        raise SystemExit(f"refused: firmware.json has no update for {', '.join(missing)}: panels of these would never update")


def panel_manifests(fw_dir, hidden, version):
    """panel-manifest.json (release) and, when a -dev build exists, panel-dev-manifest.json.
    The bare OTA app is excluded by name: writing it over USB puts an app where a
    bootloader goes. @req WEB-16"""
    out = []
    for suffix, name, title in (("", "panel-manifest.json", "Panel application"),
                                ("-dev", "panel-dev-manifest.json", "Panel application (dev)")):
        builds = builds_for(fw_dir, "panel", skip_prefixes=("panel-ota-",), suffix=suffix)
        if builds or not suffix:
            (hidden / name).write_text(json.dumps(
                manifest(title, with_flash(chip_builds(builds)), True, version=version or "1"), indent=2) + "\n")
        out.append(builds)
    return out


def first_flash_builds(firmware, suffix=""):
    """The first flash (WEB-39): per panel parts build of the channel `suffix` names ("" release, "-dev" WEB-94) with an
    ota_0/ota_1 pair and a probe of its chip, one build per flash size it serves, `flash` naming that size, `nvs` where
    the page's NVS image goes (WEB-24); written parts go to first-<target><suffix>/, the rest is the panel's."""
    builds = []
    for arguments_file in sorted(firmware.glob(f"panel-*{suffix}/flasher_args.json")):
        panel, target = arguments_file.parent, arguments_file.parent.name[len("panel-"):len(arguments_file.parent.name) - len(suffix)]
        family, _ = family_of(target)
        # @req HW-208 - a class with its own probe (esp32p4-rev3) takes it: the chip's would not boot there
        probe = next((path for path in (firmware / f"probe-{target}.bin", firmware / f"probe-{chip_of(target)}.bin") if path.is_file()), None) if family else None
        if not (probe and probe.is_file()):
            continue
        for size in firstflash.sizes(panel):
            out = firmware / f"first-{target}{suffix}"
            out.mkdir(exist_ok=True)
            parts, ota_0 = [], firstflash.slot(firstflash.build(panel)[1], firstflash.APP, firstflash.OTA_0)[0]
            panel_build = None
            for offset, name, data, made in firstflash.compose(panel, probe.read_bytes(), size):
                if offset == ota_0:
                    panel_build = firstflash.app_build(data)
                if made:
                    (out / name).write_bytes(data)
                parts.append(part_entry(f"firmware/{(out if made else panel).name}/{name}", offset, data))
            refuse_unbootable_flash(f"first-{target} {size} MB", parts, panel)
            builds.append({"chipFamily": family, "flash": size, "psram": image_fields(target).get("psram", []), **revisions_of(target),
                           "parts": parts, "table": table_dicts(table_of(panel)), "nvs": nvs_slot(panel),
                           "panelBuild": panel_build,   # @req WEB-105 - what the probe's hello names beside it
                           **({"experimental": True} if target.endswith(EXPERIMENTAL_SUFFIX) else {})})   # @req HW-274 - only for a board picked by its directory
    return builds


def write_first_manifests(firmware, hidden, version):
    """first-manifest.json and, where a dev build exists, first-dev-manifest.json (WEB-94); the release builds back."""
    builds = first_flash_builds(firmware)
    if "--every-image" in sys.argv and (missing := missing_first_flashes(firmware)):
        raise SystemExit(f"refused: no first flash (panel image and its chip's probe) for {', '.join(missing)}: "
                         "this site would not offer every board class the flashing page offers")
    if "--every-image" in sys.argv:
        refuse_missing_updates(firmware)
    (hidden / "first-manifest.json").write_text(json.dumps(
        manifest("Board probe and panel", builds, True, version=version or "1"), indent=2) + "\n")
    dev_builds = first_flash_builds(firmware, "-dev")
    if dev_builds:
        (hidden / "first-dev-manifest.json").write_text(json.dumps(
            manifest("Board probe and panel (dev)", dev_builds, True, version=version or "1"), indent=2) + "\n")
    return builds


def listing_counts(listed):
    count = lambda status: sum(entry["status"] == status for entry in listed)   # noqa: E731
    return f"{count('ready')} installable, {count('soon')} experimental listed, {count('unsupported')} not supported"


def service_data(listed):
    """What the page carries of the board service (WEB-33): its base, which boards this publish has an image for (and a
    dev one). No board is built into the panel image, so there is no list to offer when the service is unreachable (HW-1)."""
    return {"api": identify_api(), "boardPages": board_pages_wanted(), "installable": sorted(entry["id"] for entry in listed if entry.get("manifest")),
            "dev": sorted(entry["id"] for entry in listed if entry.get("devManifest")),
            "flashNote": {entry["id"]: entry["flashNote"] for entry in listed if entry.get("flashNote")},
            # @req HW-274 - the boards that take an experimental image, whichever list (service or built in) the page draws
            "untried": {entry["id"]: {"drivers": entry["experimentalDrivers"], "comparedWith": entry["comparedWith"], "lookFor": entry["lookFor"],
                                         "unlikely": entry["unlikely"]}
                        for entry in listed if entry.get("experimentalDrivers") and entry["status"] != "unsupported"},
            "sessionStrings": {lang: json.loads((ROOT / "tools" / "i18n" / f"session.{lang}.json").read_text()) for lang in ("en", "de")}}


def mirror_manifest(hidden, public, name):
    """A manifest and the parts it names, copied from the hidden tree to the public one (identical bytes)."""
    held = json.loads((hidden / name).read_text())
    for build in held["builds"] + held.get("classes", []):
        for part in build["parts"]:
            dst = public / part["path"]
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(hidden / part["path"], dst)
    shutil.copyfile(hidden / name, public / name)


def publish_public(hidden):
    """The install page again at /install/, its public address and the one Home Assistant's released install links open:
    the same bytes, with every manifest, part and script they name, and never the unlisted slug (WEB-16)."""
    public = hidden.parent / "install"
    public.mkdir()
    page = (hidden / "index.html").read_text()
    if SLUG in page:
        raise SystemExit(f"refused: the install page names the unlisted slug '{SLUG}', so it cannot be published at /install/")
    for manifest_file in sorted(hidden.glob("*-manifest.json")) + sorted(hidden.glob("install-*.json")):
        mirror_manifest(hidden, public, manifest_file.name)
    shutil.copytree(hidden / "board-import", public / "board-import", dirs_exist_ok=True)
    shutil.copytree(hidden / "board-fingerprint", public / "board-fingerprint", dirs_exist_ok=True)
    shutil.copytree(hidden / "third-party", public / "third-party", dirs_exist_ok=True)
    (public / "index.html").write_text(page)
    # The release list the fleet API checks a probe-level body against (SRV-31): the same one the page carries.
    (public / "probe-builds.json").write_text(json.dumps({"builds": probe_build_list(hidden)}) + "\n")


def firmware_support():
    """What the firmware drives, built from this tree once per run (needs cc, as the compiled board_io classifier does)."""
    import hwsupport
    return hwsupport.support()


def listed_boards(boards, panel_builds, hidden, version, dev_builds):
    """Every board the page lists, offered or not; an offered one gets a manifest holding only its chip's build."""
    support = firmware_support()
    experimental, left_out = experimental_boards.install_inputs(read_board_text, support)
    return install_boards(boards, experimental, left_out, panel_builds, dev_builds, hidden, version, support)[0]


# @req WEB-25 - the board-fingerprint package (inlined unchanged as a module script) and the importers (published
# unchanged beside the page; `yaml`, their one third-party dependency, comes from its pin (SEC-34) by the import
# map in PAGE_HEAD). Both are read from node_modules (the root package.json links them), else
# from the lumilang-tools submodule at its pin, which is what that link points at.
PACKAGES = {"BoardFingerprint": "board-fingerprint", "BoardImport": "board-import"}


@functools.lru_cache(maxsize=None)
def module_script(glob):
    """(the module script exposing the package's exports as globalThis.<glob>, the package version)."""
    root = package_root(PACKAGES[glob])
    src = (root / "index.js").read_text()
    if "</script" in src.lower():
        raise SystemExit(f"{PACKAGES[glob]}: contains </script and cannot be inlined unchanged")
    names = re.findall(r"^export (?:async )?(?:const|function|let|class) (\w+)", src, re.M)
    return (f'<script type="module" data-pkg="{PACKAGES[glob]}">\n{src}\nglobalThis.{glob} = {{{", ".join(names)}}};\n</script>',
            json.loads((root / "package.json").read_text())["version"])


@functools.lru_cache(maxsize=None)
def publish_importer(hidden):
    """Copy the importers' src/ beside the page unchanged; returns the module script and the package version."""
    root = package_root("board-import")
    for f in sorted((root / "src").rglob("*.js")):
        dst = hidden / "board-import" / f.relative_to(root)
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(f.read_bytes())
    origin = json.loads((root / "package.json").read_text())["version"]
    return ('<script type="module" data-pkg="board-import" data-src="board-import/src/index.js">\n'
            'import * as BoardImport from "./board-import/src/index.js";\nglobalThis.BoardImport = BoardImport;\n</script>', origin)


@functools.lru_cache(maxsize=None)
def publish_setup_composer(hidden):
    """@req HW-149: setup.js, its schema and the index.js it imports, unchanged beside the pages (a module imports its JSON and its neighbour by URL, so the inlined index.js cannot serve)."""
    root = package_root("board-fingerprint")
    (hidden / "board-fingerprint").mkdir(parents=True, exist_ok=True)
    for name in ("index.js", "setup.js", "setup_fields.json"):
        (hidden / "board-fingerprint" / name).write_bytes((root / name).read_bytes())


def board_library():
    """The matcher's library: BFP_LIBRARY (tests), else the package's library.json."""
    if os.environ.get("BFP_LIBRARY"):
        return json.loads(Path(os.environ["BFP_LIBRARY"]).read_text())
    import fingerprint_data   # the library is generated from the committed samples and catalogue (CI-42)
    fingerprint_data.ensure()
    return json.loads((package_root("board-fingerprint") / "library.json").read_text())


# @req WEB-92
def page_library(library):
    """What the page reads of the library, the names that label a board; no fingerprint sample, no attribute."""
    named = [{key: entry[key] for key in ("id", "vendor", "name", "sku") if entry.get(key)} for entry in library.get("catalogue", [])
             if any(entry.get(key) for key in ("vendor", "name", "sku"))]
    return {"format": library["format"], "v": library["v"], "version": library["version"], "sha256": library.get("sha256"), "boards": {}, "catalogue": named}


# @req WEB-56
def inspector_js():
    """The debug build's inspector and the lines that start it; the published page never holds either."""
    return (ROOT / "tools" / "inspector.js").read_text() + INSPECTOR_START


INSPECTOR_START = r"""
  const dbg = makeInspector({now: () => Date.now(), doc: document, win: window, store: {getItem: key => window.sessionStorage.getItem(key), setItem: (key, value) => window.sessionStorage.setItem(key, value)}, setTimeout: (run, ms) => setTimeout(run, ms),
    copy: text => { try { navigator.clipboard.writeText(text); } catch (error) { /* no clipboard */ } },
    download: (name, text, type) => {
      const link = document.createElement('a');
      link.href = URL.createObjectURL(new Blob([text], {type}));
      link.download = name;
      link.click();
      setTimeout(() => URL.revokeObjectURL(link.href), 1000);
    }});
  fetch = dbg.wrapFetch(fetch);
  dbg.mount();
"""


def flow_js(hidden, debug=False):
    """FLOW_JS with the serial code, the NVS writer and the identification flow spliced in (and the debug view's script
    with `--debug`), then the package modules."""
    flow = (FLOW_JS.replace("__SERIAL_JS__", SERIAL_JS).replace("__DEBUG_JS__", DEBUG_JS if debug else "")
            .replace("__INSPECTOR_JS__", inspector_js() if debug else "")
            .replace("__SESSION_INIT__", SESSION_INIT).replace("__NVS_JS__", nvsimage_source())
            .replace("__FQ_JS__", (ROOT / "tools" / "fpqueue.js").read_text())
            .replace("__EVIDENCE_JS__", (ROOT / "tools" / "evidence.js").read_text())
            .replace("__FP_JS__", (ROOT / "tools" / "fpflow.js").read_text()))
    if not debug:
        flow = re.sub(r"^.*// @dbg\n", "", flow, flags=re.M)   # a line ending in the marker runs in the debug build only
    publish_setup_composer(hidden)
    return flow + publish_importer(hidden)[0] + "\n" + module_script("BoardFingerprint")[0]


def board_pages_wanted():
    """`--no-board-pages`: no page per board, and no link to one; the board choice stays inside the install page (lumilang.ai)."""
    return "--no-board-pages" not in sys.argv


def identify_api():
    """`--identify-api URL`: the identify service's base, https (or http on localhost, for a test) or a path on the page's own
    origin (`/api/setup`, which that origin forwards to the service); without the option, None offers Pick only. An empty value or
    a name that never resolves (RFC 2606) is refused: the page would publish with a dead board service."""
    if "--identify-api" not in sys.argv:
        return None
    api = "".join(sys.argv[sys.argv.index("--identify-api") + 1:][:1])
    if not api or (urllib.parse.urlsplit(api).hostname or "").rsplit(".", 1)[-1] in ("invalid", "example", "test"):
        raise SystemExit(f"--identify-api {api!r} is empty or a stand-in: the page would publish with no board service")
    if not re.match(r"https://|http://(localhost|127\.0\.0\.1)[:/]|/[a-z0-9]", api + "/"):
        raise SystemExit(f"--identify-api must be https, http on localhost or a path on the page's origin (probe/FINGERPRINT.md §6): {api}")
    return api.rstrip("/")


def probe_image_builds(hidden):
    """The builds of the probe images this publish carries: what the page would flash, and the one thing a probe's `hello` build is compared to."""
    firmware = hidden / "firmware"
    images = list(firmware.glob("probe-*.bin")) + [part for directory in firmware.glob("probe-*") if directory.is_dir() for part in directory.rglob("*.bin")]
    return sorted({build for build in map(image_build, images) if build})


def probe_build_list(hidden):
    """The released probe builds `hello` names (16 hex of each image's ELF sha256): read from the probe images this
    publish carries, plus firmware/probe-builds.json where one is written beside them (WEB-28, SRV-31)."""
    listing = hidden / "firmware" / "probe-builds.json"
    items = json.loads(listing.read_text()).get("builds", []) if listing.is_file() else []
    ids = {entry.get("build") if isinstance(entry, dict) else entry for entry in items} | set(probe_image_builds(hidden))
    return sorted(build for build in ids if isinstance(build, str) and re.fullmatch(r"[0-9a-f]{16}", build))


def fingerprint_data(hidden):
    """The page's `fp` data: library, service base (--identify-api), strings, page and package versions."""
    api = identify_api()
    strings = {lang: json.loads((ROOT / "tools" / "i18n" / f"fingerprint.{lang}.json").read_text()) for lang in ("en", "de")}
    return {"api": api, "lib": page_library(board_library()), "probeBuilds": probe_build_list(hidden), "probeCurrent": probe_image_builds(hidden), "page": (os.environ.get("GITHUB_SHA") or "local")[:12], "strings": strings,
            "sources": {"fingerprint": module_script("BoardFingerprint")[1], "import": publish_importer(hidden)[1]}}


def prune_generated(out, hidden):
    """What an earlier run left of the files this one rewrites: a board that lost its image keeps no manifest, a dropped
    dev build no dev manifest, and the public install tree is rebuilt whole. CI starts from nothing; a local re-run does not."""
    for stale in (*hidden.glob("install-*.json"), hidden / "panel-dev-manifest.json", hidden / "probe-manifest.json",
                  hidden / "panel-manifest.json", hidden / "first-manifest.json"):
        stale.unlink(missing_ok=True)
    for tree in (out / "install", hidden / "board-import", hidden / "board-fingerprint", hidden / "third-party", out / "boards", out / "support"):
        shutil.rmtree(tree, ignore_errors=True)


def drop_unused_merged(firmware_directory):
    """The merged panel-<target>.bin beside a parts directory: the installer flashes the parts, so it is not published,
    unless a board file's install steps (`esptool write_flash 0x0 <name>`) name it. The OTA image is the panel's own."""
    named = " ".join(path.read_text() for path in (ROOT / "boards").glob("*.yml"))
    dropped = []
    for merged in sorted(firmware_directory.glob("panel-*.bin")):
        if not merged.name.startswith("panel-ota-") and (firmware_directory / merged.stem / "flasher_args.json").is_file() and merged.name not in named:
            dropped.append(merged.name)
            merged.unlink()
    if dropped:
        print(f"not published, the installer flashes their parts: {', '.join(dropped)}")


def move_firmware(source, hidden):
    """All firmware moves under the slug, parts directories (WEB-4) and the OTA image included, so nothing a flash or an
    update names sits at a guessable root; the panel's compiled-in manifest URL points here. Images from this run replace the old whole."""
    target = hidden / "firmware"
    if source.exists():
        shutil.rmtree(target, ignore_errors=True)
    target.mkdir(exist_ok=True)
    for entry in sorted(source.iterdir()) if source.exists() else []:
        if entry.is_dir():
            shutil.copytree(entry, target / entry.name, dirs_exist_ok=True)
            shutil.rmtree(entry)
        else:
            (target / entry.name).write_bytes(entry.read_bytes())
            entry.unlink()
    if source.exists() and not any(source.iterdir()):
        source.rmdir()
    return target


def main():
    boards = [b for b in (read_board(p)
                          for p in sorted((ROOT / "boards").glob("*.yml")))
              if b.get("id")]

    hidden = OUT / SLUG
    hidden.mkdir(parents=True, exist_ok=True)
    prune_generated(OUT, hidden)
    publish_third_party(hidden)

    firmware_directory = move_firmware(OUT / "firmware", hidden)
    drop_unused_merged(firmware_directory)

    # The manifest a panel in the field follows, generated from the image it names
    # ("what an image is" above); it refuses an uncomposed panel (#51), the last
    # place that image passes through before the flashing page.
    panel = ota_manifest(firmware_directory,
                         notes=(f"built from {os.environ['GITHUB_SHA'][:7]}"
                                if os.environ.get("GITHUB_SHA")
                                else "built from a local tree"))
    panel_version = panel["version"] if panel else None

    probe_builds = builds_for(firmware_directory, "probe")

    # Both say True, which is the value that *asks* rather than the value that
    # erases — see manifest(). What changed is that the answer now matters on
    # the panel. The probe is the first thing on a board, is still published
    # merged, and a clean start is what bring-up wants; the panel is published
    # as parts, so declining the erase is what keeps the Wi-Fi credentials and
    # the probe's handoff that a re-flash used to take with it.
    # @req WEB-4
    (hidden / "probe-manifest.json").write_text(
        json.dumps(manifest("Board probe", probe_builds, True), indent=2) + "\n")
    first_builds = write_first_manifests(firmware_directory, hidden, panel_version)
    panel_builds, dev_builds = panel_manifests(firmware_directory, hidden, panel_version)

    cards = "\n".join(board_card(b) for b in boards)
    unknown = sum(1 for b in boards
                  if b.get("mcu", {}).get("chip", "unknown") == "unknown")

    # Everything the page needs to know about what was actually built. It is
    # generated rather than hard-coded so that "there is no next firmware for
    # this chip" is a fact about this build, not an assumption the page makes.
    data = {
        "probeFamilies": chip_families(probe_builds),   # one per chip, though the P4 has a probe per revision (HW-208)
        "panelFamilies": [b["chipFamily"] for b in chip_builds(panel_builds)],
        "firstFamilies": chip_families(first_builds),   # a chip without one gets the probe alone, then the panel
        # The version read out of the panel image, build included, so the
        # page says what the board will say about itself. @req OTA-5
        "panelVersion": panel_version,
        "panelDev": bool(dev_builds),
        "fp": fingerprint_data(hidden),   # @req WEB-25
    }
    listed = listed_boards(boards, panel_builds, hidden, panel_version, dev_builds)
    data.update(service_data(listed))   # @req WEB-33
    experimental, _ = experimental_boards.install_inputs(read_board_text, firmware_support())
    board_pages = boardpages.write(OUT, listed, boards + experimental, identify_api()) if board_pages_wanted() else 0   # @req WEB-38

    debug = "--debug" in sys.argv   # the bring-up console (WEB-35); CI's publish never passes it
    (hidden / "index.html").write_text(with_script_policy(PAGE.format(
        cards=cards,
        n_boards=len(boards),
        n_unknown=unknown,
        families=", ".join(data["probeFamilies"]) or "none built",
        next_families=", ".join(data["panelFamilies"]) or "none built",
        data=json.dumps(data).replace("</", "<\\/"),
        flow=FLOW_HTML.replace("__SESSION_FORM__", SESSION_FORM_HTML).replace("__SESSION_MINE__", SESSION_MINE_HTML)
                      .replace("__DEBUG_HTML__", DEBUG_HTML if debug else ""),
        fleet=FLEET_HTML,
        js=flow_js(hidden, debug),
        head=PAGE_HEAD,
    )))

    # A root that gives nothing away, and a robots file so crawlers skip all but the public board pages (WEB-38).
    # @req WEB-1
    (OUT / "index.html").write_text(ROOT_PAGE)
    (OUT / "robots.txt").write_text(ROBOTS)
    publish_public(hidden)
    (OUT / ".nojekyll").write_text("")

    print(f"wrote {hidden}/index.html — {len(boards)} boards, "
          f"{len(probe_builds)} probe builds, {len(panel_builds)} panel builds, "
          f"{listing_counts(listed)} on it, {board_pages} board pages; "
          f"root is blank, tool hidden under /{SLUG}/")



# The flashing page's markup, kept out of PAGE's .format() so the JavaScript braces stay single.
# @req WEB-2
# @req WEB-3
# @req CI-2
# @req WEB-5
FLOW_HTML = r"""
<style>
  /* Cards (WEB-58, WEB-59): one card fills the screen; its rows have fixed heights and only the body scrolls, so a step moves nothing. */
  /* 130px is the one-line title above and the strip body's padding keeps for #fpDelete below (above 600px): change them together; a phone's title wraps above the language row. */
  #cards{height:max(380px,calc(100vh - 130px));height:max(380px,calc(100dvh - 130px))}
  @media (max-width:480px){#cards{height:max(380px,calc(100dvh - 182px))}}
  #cards[data-card="select"] #side,#cards:not([data-card="select"]) #picker{display:none}
  .screen-card{height:100%;display:grid;grid-template:auto minmax(0,1fr) 76px/minmax(0,1fr);background:var(--surface);
    border:1px solid var(--line);border-radius:3px;outline:none}
  .card-head{padding:14px 18px 10px;border-bottom:1px solid var(--line)}
  .card-head h2{font-size:1.15rem;line-height:1.7rem;height:1.7rem;margin:0;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
  .card-head h2:has(.head-name){display:flex;align-items:center;gap:6px}.card-head .head-name{min-width:0;overflow:hidden;text-overflow:ellipsis}.card-head h2 .badge{flex:none;margin:0;line-height:1.5}
  .card-summary{margin:4px 0 0;height:2.5em;line-height:1.25em;font-size:.8rem;color:var(--muted);overflow:hidden}
  .card-head .searchrow{margin:10px 0 8px}
  .card-head .chips{flex-wrap:wrap;margin:0}
  /* `anywhere` is for the board ids, hex strings and addresses a card shows, which have no break of their own. */
  .card-body{overflow:auto;overscroll-behavior:contain;overflow-wrap:anywhere;padding:14px 18px}
  /* It must not reach a button: a label broken mid-word reads as a typo ("Quadratis/ch"), and the answer is room, not a
     narrower word. A choice button breaks at spaces only, and its grid takes a column fewer rather than squeezing one. */
  .card-body .btn,.card-body button{overflow-wrap:normal;word-break:normal}
  #side .card-body>.card{background:none;border:0;border-radius:0;padding:0}
  /* The slots are grid cells of fixed size whatever they hold, so a step's buttons never shift the bar (WEB-59). */
  .card-actions{display:grid;grid-template-columns:minmax(0,3fr) minmax(0,2fr) minmax(0,2fr);gap:12px;padding:0 18px;border-top:1px solid var(--line)}
  .card-actions .slot{display:flex;align-items:center;min-width:0}
  .card-actions .slot:empty{visibility:hidden}
  .card-actions .slot .btn{width:100%;margin:0}
  .card-actions .slot.link{justify-content:flex-end;gap:16px;white-space:nowrap}
  #cardBack{flex:none;white-space:nowrap}
  @media (max-width:600px){
    /* 156px with one-line labels; a label that wraps (German) makes its own row taller instead of covering the next button. */
    .screen-card{grid-template-rows:auto minmax(0,1fr) auto}
    .card-actions{grid-template-columns:minmax(0,1fr);grid-template-rows:repeat(3,minmax(41px,auto));gap:10px;padding:6px 18px}
    .card-actions .slot.link{white-space:normal;text-align:right}.card-actions .slot.link .link{white-space:nowrap}
    /* Under the card in the page's flow, not over the help and support text there. */
    #fpDelete:not([hidden]){position:static!important;display:block;margin:8px 0 8px auto}
  }
  /* @req WEB-58 @req WEB-69: a run's cards share the detection part; the safety card shows only its own parts, every later one only fpBox, and the page frame only selection. */
  #cards:not([data-card="detect"]) :is(#detectNote,#detectShare,#probeWarn,#detectMore,#fpChoice,#detectChannel),#cards:not([data-run]) #fpBox,#cards[data-run] #fpCheck{display:none}
  /* @req WEB-76: on the safety card Start detection is the card's middle, the note and the check strip under it, the links last; empty slots take no row. */
  #cards[data-card="detect"] #side{grid-template:auto auto minmax(0,1fr) auto/minmax(0,1fr)}
  #cards[data-card="detect"] .card-actions{display:contents}
  #cards[data-card="detect"] .card-body{grid-row:3}
  #cards[data-card="detect"] .slot:empty,#cards[data-card="detect"] .slot.secondary{display:none}
  #cards[data-card="detect"] .slot.primary{grid-row:2;justify-content:center;padding:22px 18px 6px}
  #cards[data-card="detect"] .slot.primary .btn{width:min(100%,24rem);min-height:64px;font-size:1.25rem}
  #cards[data-card="detect"] .slot.link{grid-row:4;justify-content:center;white-space:normal;min-height:44px;padding:4px 10px;border-top:1px solid var(--line);font-size:.88rem}
  #detectNote,#detectShare{text-align:center;margin:0 0 12px}
  #probeWarn .notice{background:var(--surface-2)}
  #probeWarn .mains{color:var(--ink);font-weight:600}
  #side #ssDetails>summary,#side #ssDetails:not([open]),#cards[data-run]:not([data-card="none"]) #ssDetails{display:none}
  #cards:not([data-card="select"]) ~ :is(#ssMineBox,footer){display:none}
  .ssslot{border:1px dashed var(--line,#8886);border-radius:10px;padding:8px 10px;margin:0 0 8px}
  .ssslot p{margin:2px 0 6px}
  .visually-hidden{position:absolute;width:1px;height:1px;overflow:hidden;clip:rect(0 0 0 0);white-space:nowrap}
  .link{font:inherit;background:none;border:0;color:var(--accent);cursor:pointer;padding:0;text-decoration:underline}
  #pickFilter{font:inherit;width:100%;background:var(--surface-2);color:var(--ink);border:1px solid var(--line-2);
    border-radius:3px;padding:8px 10px}
  .searchrow{display:flex;gap:10px;align-items:center;margin:0 0 8px}
  .chips{display:flex;flex-wrap:wrap;gap:6px;margin:0 0 12px}
  .chips select,.chips button{font:inherit;font-size:.8rem;background:var(--surface);color:var(--ink-2);
    border:1px solid var(--line-2);border-radius:999px;padding:3px 10px;cursor:pointer}
  .chips button[aria-pressed="true"]{border-color:var(--accent);color:var(--accent)}
  #boardList,#pickMore{display:flex;flex-direction:column;gap:4px}
  #pickMore{margin-top:8px}
  .bpick{font:inherit;text-align:left;background:var(--surface);color:var(--ink-2);border:1px solid var(--line);
    border-left:3px solid var(--line-2);border-radius:3px;padding:6px 12px;cursor:pointer;display:flex;
    flex-wrap:wrap;align-items:baseline;gap:0 10px}
  .bpick b{color:var(--ink);font-weight:600;font-size:.9rem;line-height:1.3}
  .bpick span,.bpick small{font-family:"IBM Plex Mono",monospace;font-size:.72rem;color:var(--muted)}
  .bpick[data-status="ready"],.bpick[data-status="builtin"]{border-left-color:var(--accent)}
  .bpick[aria-pressed="true"]{border-color:var(--accent);background:var(--accent-wash)}
  #pickUnsupportedBox{margin-top:10px}
  #pickMoreBox{margin-top:4px}
  details.more{margin:10px 0 0}
  #pickMoreBox summary,#pickUnsupportedBox summary,#advanced summary,details.more>summary,#fpHelp summary,#fleetBox summary{color:var(--muted);font-size:.86rem;cursor:pointer}
  .btn.detect{width:100%;min-height:48px;margin:0;padding:12px 20px;font-size:1.05rem}
  .card{background:var(--surface);border:1px solid var(--line);border-radius:3px;padding:16px 18px;margin:0 0 14px}
  .card h3{font-family:Archivo,sans-serif;font-size:1.05rem;margin:0 0 6px}
  .card input{font:inherit;background:var(--ground);color:var(--ink);border:1px solid var(--line-2);border-radius:3px;
    padding:6px 8px;width:100%}
  .card label{display:block;font-size:.84rem;color:var(--muted);margin:8px 0 2px}
  .facts{font-family:"IBM Plex Mono",monospace;font-size:.78rem;color:var(--muted);margin:0 0 10px}
  .badge{font-family:"IBM Plex Mono",monospace;font-size:.62rem;letter-spacing:.06em;text-transform:uppercase;
    border:1px solid var(--warn);color:var(--warn);border-radius:2px;padding:0 4px;margin-left:4px}
  .badge.found{border-color:#4ea36a;color:#8fc9a3}
  /* One card asks for the person at a time: accent border, one sentence, one way on and one fallback. */
  #banner{border:1px solid var(--accent);border-left:4px solid var(--accent);border-radius:3px;background:var(--accent-wash);
    padding:12px 15px;margin:0 0 10px;font-size:.92rem;color:var(--ink)}
  #banner.bad{border-color:#e0473c;background:#2a1414}
  [data-vh]{display:none!important}
  #banner.good{border-color:#4ea36a;background:#13221a}
  #banner p{margin:8px 0 0}
  .prog{margin:0 0 14px}
  #flashDetails{margin:0 0 14px}   /* it sat inside .prog until it had to outlive the card's outcome */
  .prog .pstatus{font-size:1.15rem;font-weight:700;line-height:1.3;color:var(--ink);margin:0 0 8px}
  .prog .pstatus:empty,.prog .ppct:empty{display:none}
  #cards[data-card=probing] #progLeft[hidden]{display:block;visibility:hidden;min-height:1.5em}   /* the countdown keeps its line between two commands */
  #cards:is([data-card=ask],[data-card=look]) .prog{min-height:4.5rem}   /* asked or answered, Details below stays where it is */
  .prog .prow{display:flex;align-items:center;gap:12px}
  .prog .bar{flex:1;min-width:0;height:10px;background:var(--surface-2);border-radius:5px;overflow:hidden}
  .prog .ppct{font-size:1.5rem;font-weight:700;line-height:1;color:var(--ink);font-variant-numeric:tabular-nums;min-width:3.6ch;text-align:right}
  .prog[data-state=waiting] .prow,.prog[data-state=waiting] .msg{display:none}
  @media (prefers-reduced-motion:no-preference){.prog[data-state=working][data-step] .pstatus{animation:stepwait 1.4s ease-in-out infinite}}
  @keyframes stepwait{50%{opacity:.45}}
  @media (prefers-reduced-motion:reduce){.prog .bar i{transition:none}}
  .prog .bar i{display:block;height:100%;width:0;background:var(--accent);transition:width .25s ease}
  #cards :disabled{opacity:.45;cursor:not-allowed}
  .busywhy{font-size:.8rem;color:var(--warn);margin:4px 0}
  #unplug{font-size:1rem;font-weight:700;color:var(--ink);background:var(--surface-2);border:1px solid var(--warn);border-left:4px solid var(--warn);border-radius:3px;padding:8px 12px;margin:10px 0 0}
  .prog .msg{font-size:.92rem;font-variant-numeric:tabular-nums;color:var(--ink-2);margin-top:8px;min-height:1.3em;overflow-wrap:anywhere}
  .fprunning{font-size:1rem;margin:0 0 8px}
  .prog.err .msg{color:var(--warn)}
  /* WEB-100: where the person acts, the action is the first block; the bar, the time, the unplug note and Details follow, quieter. */
  #cards:is([data-card=ask],[data-card=look],[data-card=touch],[data-card=listen],[data-card=offer],[data-card=test]) .prog,#side[data-view=check] .prog{margin:14px 0 0}
  #cards:is([data-card=ask],[data-card=look],[data-card=touch],[data-card=listen],[data-card=offer],[data-card=test]) .prog :is(.prow,.msg),#side[data-view=check] .prog :is(.prow,.msg){display:none}
  #cards:is([data-card=ask],[data-card=look],[data-card=touch],[data-card=listen],[data-card=offer],[data-card=test]) .prog .pstatus,#side[data-view=check] .prog .pstatus{font-size:.88rem;font-weight:400;color:var(--muted)}
  #cards:is([data-card=ask],[data-card=look],[data-card=touch],[data-card=listen],[data-card=offer],[data-card=test]) #unplug,#side[data-view=check] #unplug{font-size:.84rem;font-weight:400;color:var(--muted);background:none;border:0;border-left:3px solid var(--line-2);border-radius:0;padding:2px 10px;margin:8px 0 0}
  .notice{border:1px solid var(--line-2);border-left:3px solid var(--line-2);border-radius:3px;padding:10px 13px;
    margin:10px 0;font-size:.88rem;color:var(--ink-2)}
  .notice.warn{border-color:var(--warn);border-left-color:var(--warn);background:#2a1d14}
  .notice.good{border-color:#4ea36a;border-left-color:#4ea36a;background:#13221a}
  .notice.good strong{color:#8fc9a3}
  .hint{font-size:.84rem;color:var(--muted)}
  .mini{font:inherit;font-size:.78rem;font-weight:500;background:transparent;color:var(--accent);
    border:1px solid var(--line-2);border-radius:3px;padding:3px 8px;cursor:pointer;margin-right:4px}
  .btn.ghost{background:transparent;color:var(--accent);border:1px solid var(--line-2)}
  #probeWarn ul{margin:6px 0 0 18px;padding:0}
  #fpDelete{position:fixed;right:16px;bottom:16px;z-index:21;background:var(--surface-2)}
  body{padding-bottom:56px}
  #fpBox textarea{width:100%;font-family:"IBM Plex Mono",monospace;font-size:.76rem;background:var(--ground);
    color:var(--ink-2);border:1px solid var(--line);border-radius:3px;padding:8px}
  #fpBox select,#fpBox input,#fpCheck input{font:inherit;background:var(--ground);color:var(--ink);
    border:1px solid var(--line-2);border-radius:3px;padding:6px 8px;max-width:100%}
  #fpSvc{font-size:.84rem;color:var(--warn);margin:0 0 12px}
  .fpwait{font-family:"IBM Plex Mono",monospace;font-size:.82rem;color:var(--muted)}
  /* WEB-68: what the probe drew, beside the question; the colours are the ones it writes. */
  .fpprev{display:flex;gap:2px;margin:8px 0;max-width:340px}
  .fpprev .fpsw{flex:1;height:44px;border:1px solid var(--line-2);font-size:.68rem;line-height:44px;text-align:center;color:#8a8f98}
  /* WEB-88: one swatch colour per name, for the preview and the answer tiles; tools/test_page_colours.js reads these. */
  [data-colour=red]{--swatch:#e8402c;--on:#0a0a0a}
  [data-colour=green]{--swatch:#27bb63;--on:#0a0a0a}
  [data-colour=blue]{--swatch:#3b8ef0;--on:#0a0a0a}
  [data-colour=white]{--swatch:#fff;--on:#0a0a0a}
  [data-colour=black]{--swatch:#0a0a0a;--on:#fff}
  [data-colour=yellow]{--swatch:#f2d600;--on:#0a0a0a}
  [data-colour=cyan]{--swatch:#3ad6e0;--on:#0a0a0a}
  [data-colour=magenta]{--swatch:#d63fb8;--on:#0a0a0a}
  [data-colour=grey]{--swatch:#8a8f98;--on:#0a0a0a}
  .fpsw[data-colour]{background:var(--swatch)}
  .fpsw[data-glow]{background:#26384d;color:#fff}
  .fpprev[data-asking] .fpsw:not([data-asked]){opacity:.3}
  .fpprev .fpsw[data-asked]{outline:3px solid var(--accent);outline-offset:1px}
  .fpaskgrid button[data-colour]{background:var(--swatch);color:var(--on);border:2px solid var(--line-2);font-weight:600;min-height:3.2rem}
  .fpsw-blink{animation:fpBlink 1000ms steps(1,end) infinite}
  @keyframes fpBlink{0%,49%{background:#fff}50%,100%{background:#0a0a0a}}
  .fpsw-still,.fpprev-note{display:none}
  @media (prefers-reduced-motion:reduce){
    .fpsw-blink{animation:none;display:none}
    .fpsw-still{display:block}
    .fpprev-note{display:block}
  }
  .fpprev[data-preview="corner"]{max-width:140px}
  .fpprev[data-preview="corner"] .fpsw{position:relative;height:88px}
  .fpcorner{position:absolute;left:4px;top:4px;width:18px;height:18px;background:#fff}
  .fpletter{color:#fff;font:700 56px/1 system-ui,sans-serif}
  .fpprev[data-preview="letter"]{max-width:140px}
  .fpprev[data-preview="letter"] .fpsw{display:flex;align-items:center;justify-content:center;height:88px}
  /* WEB-106: the probe's ramps, white labels on black as the glass shows them. */
  .fpprev[data-preview="stripes"]{max-width:220px}
  .fpprev[data-preview="stripes"] .fpsw{display:flex;flex-direction:column;gap:5px;height:auto;padding:10px;color:#fff;font:700 15px/1 ui-monospace,monospace;text-align:left}
  .fpramp{display:flex;align-items:center;gap:6px}
  .fpramp i{flex:1;height:14px}
  .fpramp-zero{padding-left:calc(1ch + 6px)}
  /* A column is at least as wide as the longest word any answer carries, in German too, so a row of choices takes a
     column fewer rather than squeezing one of its labels. Colour swatches keep the narrower column: they are compared
     side by side, which is the point of the question, and their labels are the short names of colours. */
  .fpaskgrid{display:grid;grid-template-columns:repeat(auto-fill,minmax(10rem,1fr));gap:6px;margin:8px 0}
  .fpaskgrid[data-swatches]{grid-template-columns:repeat(auto-fill,minmax(8rem,1fr))}
  /* WEB-100: the four squares of the touch step as a small screen; a reached square is filled, the one on the board now is green and outlined. */
  .fptouch{display:flex;align-items:center;gap:20px;margin:4px 0 14px}
  .fpmap{position:relative;flex:none;display:grid;grid-template:1fr 1fr/1fr 1fr;width:176px;height:132px;padding:8px;border:2px solid var(--line-2);border-radius:6px;background:var(--ground)}
  .fpmap i{width:44px;height:44px;border:3px dashed var(--line-2);border-radius:5px;font:700 1.6rem/38px system-ui,sans-serif;text-align:center;font-style:normal;color:var(--on-accent,#0e1218)}
  .fpmap i:nth-child(2n){justify-self:end}
  .fpmap i:nth-child(n+3){align-self:end}
  .fpmap i[data-state=done]{background:var(--accent);border:3px solid var(--accent)}
  .fpmap i[data-state=now]{background:#27bb63;border:3px solid #27bb63;outline:4px solid var(--accent);outline-offset:2px}
  @media (prefers-reduced-motion:no-preference){.fpmap i[data-state=now]{animation:fpNow 1.2s ease-in-out infinite}}
  @keyframes fpNow{50%{outline-color:transparent}}
  .fpdot{position:absolute;width:12px;height:12px;margin:-6px 0 0 -6px;border-radius:50%;background:#e5484d;outline:2px solid #fff}
  .fptouchmiss{margin:0 0 10px;font-weight:600;color:var(--ink)}
  .fptouchcount{margin:0;font-size:.95rem;line-height:1.35}
  .fptouchcount strong{display:block;font-size:1.8rem;line-height:2.2rem;color:var(--ink)}
  .fptouchcount span{display:block;color:var(--muted)}
  /* WEB-100: where the heading is the instruction it is large and wraps; the header grows, the body follows. */
  #cards:is([data-card=touch],[data-card=listen]) .card-head h2{font-size:1.9rem;line-height:2.3rem;height:auto;white-space:normal;overflow:visible}
  @media (max-width:480px){#cards:is([data-card=touch],[data-card=listen]) .card-head h2{font-size:1.6rem;line-height:2rem}.fpmap{width:140px;height:108px}.fpmap i{width:34px;height:34px}}
  .fpaskmsg{min-height:1.5em}
  #fpCheck[data-state="todo"]{display:none}
  .tipwrap{position:relative;display:inline-block;margin-left:6px}
  .tipbtn{font:inherit;font-size:.74rem;width:1.7em;height:1.7em;border-radius:50%;cursor:pointer;
    background:transparent;color:var(--accent);border:1px solid var(--line-2)}
  #fpTip{position:absolute;left:0;top:2em;z-index:5;width:min(22rem,80vw);padding:8px 10px;background:var(--surface-2);
    border:1px solid var(--line-2);border-radius:3px;font-size:.8rem;color:var(--ink-2)}
  #advanced label{display:block;margin:8px 0;font-size:.84rem;color:var(--ink-2)}
  #advanced input{width:auto}
  .chan button{font:inherit;border:1px solid var(--accent);background:none;color:inherit;border-radius:6px;padding:2px 10px}
  .chan button.on{background:var(--accent);color:#0e1218}
  .chan label{margin-right:12px}
  .chan input{width:auto}
  #fleetTable{width:100%;border-collapse:collapse;font-size:.84rem;margin-top:10px}
  #fleetTable th{text-align:left;color:var(--muted);font-weight:500;border-bottom:1px solid var(--line-2);padding:6px 8px 6px 0;
    font-size:.76rem;text-transform:uppercase}
  #fleetTable td{border-bottom:1px solid var(--line);padding:8px 8px 8px 0;vertical-align:top}
  #fleetTable td.mono{font-family:"IBM Plex Mono",monospace;font-size:.8rem}
  @media (max-width:600px){#fleetTable thead{display:none}#fleetTable tr{display:block;border-bottom:1px solid var(--line);padding:8px 0}#fleetTable td{display:inline-block;border:0;padding:2px 12px 2px 0}}
  #io{width:100%;min-height:90px;font-family:"IBM Plex Mono",monospace;font-size:.74rem;background:var(--ground);
    color:var(--ink-2);border:1px solid var(--line);border-radius:3px;padding:10px;margin-top:10px}
</style>

<div id="cards" data-card="select">
<p class="visually-hidden" id="cardSaid" aria-live="polite"></p>
<!-- @req WEB-24 @req WEB-35 @req WEB-58 @req WEB-59 -->
<section class="screen-card" id="picker" aria-labelledby="pickHead" tabindex="-1">
  <header class="card-head"><h2 id="pickHead"></h2>
  <div class="searchrow"><input id="pickFilter" type="search" placeholder="Search: name, chip or size" autocomplete="off" aria-label="Search boards"></div>
  <div class="chips">
    <select id="chipFilter" aria-label="Chip"></select>
    <select id="sizeFilter" aria-label="Size"></select>
    <button id="roundChip" aria-pressed="false">Round</button><button id="touchChip" aria-pressed="false">Touch</button>
  </div></header>
  <div class="card-body">
  <p class="hint" id="pickNeeds"></p>
  <p class="hint" id="pickUntested" hidden></p>
  <div id="pickNote" class="notice warn" role="status" hidden></div>
  <div id="boardList"></div>
  <details id="pickUnsupportedBox"><summary id="pickUnsupportedCount"></summary><div id="pickUnsupported"></div></details>
  </div>
  <div class="card-actions"><div class="slot primary"><button class="btn detect" id="detectOpen"></button></div><div class="slot secondary"></div><div class="slot link"></div></div>
</section>

<section class="screen-card" id="side" aria-labelledby="cardHead" tabindex="-1">
  <header class="card-head"><h2 id="cardHead"></h2><p class="card-summary" id="cardSummary"></p></header>
  <div class="card-body">
  <div id="banner" role="status" data-kind="callout" hidden></div>
  <div id="fpBox"></div>
  <!-- @req WEB-25 @req HW-73 @req WEB-100: the glass confirms, then the optional proof and contribution; its steps lead, the progress block follows. -->
  <section class="card" id="fpCheck" data-state="todo">
    <div id="sendNote" data-view="send" data-kind="notice"></div>
    <div id="sendBox" data-view="send wifi"></div>
    <div id="wifiStepHost" data-view="wifi"></div>
    <div id="fpConfirm" data-view="check" aria-live="polite"></div>
    <details id="fpHelp" data-view="check"><summary id="fpHelpHead">Help add this board to the database</summary>
      <div id="fpProof"></div>
      <div id="fpContribute" hidden></div>
    </details>
  </section>

  <p class="hint" id="outcomeSaid" data-view="work send check" hidden></p>
  <div class="prog" id="progress" data-view="work send wifi check" hidden><p class="pstatus" id="progStatus" aria-live="polite"></p><div class="prow"><div class="bar"><i></i></div><b class="ppct" id="progPct"></b></div><div class="msg"></div><p class="hint" id="progLeft" hidden></p><p class="hint" id="progHelp" hidden></p><p><button class="btn ghost" id="progStop" hidden></button></p><p id="unplug" hidden></p></div>
  <!-- @req WEB-93: outside the progress block, because an outcome card hides that one and a failure is where the report is needed most. -->
  <details id="flashDetails" hidden><summary id="flashDetailsHead"></summary><p id="flashSaid" class="hint" hidden></p><pre id="flashLog"></pre><p><button class="mini" id="flashLogCopy"></button></p><p class="hint" id="flashDetailsNote"></p></details>

  <section class="card" id="boardCard" data-view="plan" hidden>
    <div id="boardPick"></div>
    <div id="boardNote" data-kind="notice"></div>
    <div id="installRow">
      <div class="chan" id="chanRow" hidden><span id="chanLabel"></span> <button id="chanProd"></button> <button id="chanDev"></button><br><small id="chanNote"></small>
        <p class="hint" id="chanConsent" hidden><span id="chanConsentText"></span><br><label><input type="checkbox" id="chanAgree"> <span id="chanAgreeText"></span></label></p></div>
      <p><button class="btn" id="updateGo">Update the software only</button></p>
      <p class="busywhy" id="updateWhy" hidden></p>
      <p class="hint" id="updateHint">Keeps its settings.</p>
      <p><button class="btn ghost" id="installGo">Install on this board</button></p>
      <p class="busywhy" id="installWhy" hidden></p>
      <p class="hint" id="installHint">Replaces everything, its settings too.</p>
      <p class="hint" id="installFront">Keep this tab in front.</p>
      <p class="hint" id="installSends"></p>
      <p id="installSaid" class="hint" hidden></p>
    </div>
    <details id="advanced"><summary id="advancedHead">More</summary>
      <p class="hint" id="boardMore"></p>
      <div id="fpSkipRow">
        <label style="display:inline"><input type="checkbox" id="skipIdent" aria-describedby="fpTip"> <span id="skipIdentText">Skip board identification</span></label>
        <span class="tipwrap"><button type="button" class="tipbtn" id="fpTipBtn" aria-label="About board identification"
          aria-expanded="false" aria-controls="fpTip">i</button>
        <span role="tooltip" id="fpTip" hidden>While identifying, the board drives its pins with an estimated 0.07 mA for less than 1 ms each. This should have no impact on a display connected only to USB.</span></span>
      </div>
      <!-- @req WEB-30: the label is fixed word for word by that decision; ticked, the panel and this page send no screen report. -->
      <div id="shareRow"><label><input type="checkbox" id="shareOff"> <span id="shareOffText">After the screen test your settings are shared, whether they worked or not, so that others with the same board can benefit. Tick this box if you don’t want to share yours. They never contain your Wi-Fi, broker login, MAC or IP address.</span></label><p class="hint" id="shareReport"></p></div>
    </details>
  </section>

  <!-- @req WEB-26: choosing a board sends nothing; on the safety card what it records sits behind one closed disclosure and the firmware choice stands outside it (WEB-94, WEB-96). -->
  <section class="card" id="detectPanel" hidden>
    <p class="hint" id="detectNote"></p>
    <!-- @req WEB-30: the same choice as the box on a board's card, for a person who opens none before detection sends. -->
    <p class="hint" id="detectShare"><label><input type="checkbox" id="detectShareOff"> <span id="detectShareText"></span></label></p>
    <div id="probeWarn" data-kind="notice"></div>
    <div class="chan" id="detectChannel" role="radiogroup" aria-labelledby="detectChannelLabel" hidden><span id="detectChannelLabel"></span> <label><input type="radio" name="detectChannel" id="detectProd" checked> <span id="detectProdText"></span></label>
      <label><input type="radio" name="detectChannel" id="detectDev"> <span id="detectDevText"></span></label><br><small id="detectChannelNote"></small>
      <p class="hint" id="detectConsent" hidden><span id="detectConsentText"></span><br><label><input type="checkbox" id="detectAgree"> <span id="detectAgreeText"></span></label></p></div>
    <details id="detectMore"><summary id="detectMoreHead"></summary><p class="hint" id="detectWrites"></p><p class="hint" id="detectHow"></p></details>
    <section id="fpChoice"></section>
    __SESSION_FORM__
    <p id="fpSvc" hidden></p>
  </section>

  </div>
  <div class="card-actions"><div class="slot primary" id="slotPrimary"></div><div class="slot secondary" id="slotSecondary"></div><div class="slot link"><span id="slotLink"></span><button class="link" id="cardBack"></button></div></div>
</section>
</div>
<button class="mini" id="fpDelete" hidden>Delete this setup’s record</button>
__SESSION_MINE__
__DEBUG_HTML__
"""


# What the browser remembers, and the door out of it.
#
# A configuration that only exists in one browser profile on one machine is a
# configuration one cleared site setting away from gone, and nobody finds that
# out until the afternoon it cost has to be spent again. So it is listed where
# it can be seen, it can be handed to another browser as text, and it can be
# deleted on purpose rather than by accident.
# @req WEB-3
FLEET_HTML = r"""
<details id="fleetBox"><summary id="fleetHead">Boards you have set up</summary>
<section id="fleet">
  <p id="fleetKept">Kept in this browser against each board's own MAC address.</p>
  <div id="fleetBody"></div>
  <p style="margin-top:14px">
    <button class="btn ghost" id="expBtn">Export all as JSON</button>
    <button class="btn ghost" id="impBtn">Import…</button>
    <span id="ioMsg" class="after" style="display:inline"></span></p>
  <textarea id="io" hidden spellcheck="false"
            placeholder="paste an exported file here, then press Import again"></textarea>
  <div class="hint" id="fleetAdvice">This lives in one browser on one machine: export it somewhere that is not a browser.</div>
</section></details>
"""


# The page's serial code, spliced into its script at __SERIAL_JS__.
# It reads `installPort`, `portSig` and `attach(p)` from the enclosing script.
# @req WEB-5
# @req WEB-16
SERIAL_JS = r"""
  const sleep = ms => new Promise(r => setTimeout(r, ms));
  // @req WEB-109 - a chip name a firmware could not supply. A panel image names the chips its own table has a row for and prints
  // "unknown" for the rest, so every ESP32-P4, C6, C2 and H2 board says that; the word is an absence, never a chip that disagrees
  // with the board's. Both pages need it and it stays whatever later firmware does: a board keeps its image until a page writes it
  // another, and the only way to write it is the install these checks used to refuse.
  const chipNamed = chip => (chip && chip !== 'unknown' ? chip : null);
  // A call on a port that died with the chip's own USB can stay pending for ever; nothing the page awaits may wait longer than this.
  const SIGNALS_MS = 3000, OPEN_MS = 8000;
  // @req WEB-75 - every wait on a machine ends at a deadline named here, through `within`; a wait on the person has none. A part is a whole download.
  const WAIT_MS = {service: 20000, upload: 60000, file: 30000, part: 120000, write: 5000};
  function withTimeout(promise, ms, what) {
    let timer;
    const late = new Promise((resolve, reject) => { timer = setTimeout(() => reject(Object.assign(new Error(what + ' did not answer'), {timedOut: what, seconds: ms / 1000})), ms); });
    return Promise.race([promise, late]).finally(() => clearTimeout(timer));
  }
  const within = (promise, what) => withTimeout(promise, WAIT_MS[what], what);
  const settle = (promise, what) => withTimeout(promise, SIGNALS_MS, what).catch(() => {});
  // The page's one HTML escape, for element text and quoted attributes alike. @req SEC-30
  const ENTITY_OF = {'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'};
  const esc = s => String(s === undefined || s === null ? '' : s).replace(/[&<>"']/g, character => ENTITY_OF[character]);

  // The board service: the list and every setup line come from it and nowhere else. Unreachable, the page
  // @req WEB-33
  // says so, counts the failures and lists no board: none is built into the panel image (HW-1).
  const service = {up: true, failures: 0, why: '', whyKey: '', seconds: 0};
  const serviceBase = () => String(D.api || '').replace(new RegExp('/+$'), '');
  async function serviceCall(method, path, body, bearer) {
    const base = serviceBase();
    if (!base) throw Object.assign(new Error('no board service is configured'), {key: 'page.service.none'});
    return within((async () => {
      const reply = await fetch(base + path, {method, credentials: 'omit', mode: 'cors', body: body && JSON.stringify(body),
                                              headers: Object.assign(body ? {'content-type': 'application/json'} : {}, bearer ? {authorization: 'Bearer ' + bearer} : {})});
      if (!reply.ok) {
        const error = new Error(reply.status === 429 ? 'the daily limit was reached' : 'HTTP ' + reply.status);
        error.status = reply.status;
        error.key = reply.status === 429 ? 'page.service.limit' : '';
        throw error;
      }
      return reply.json();
    })(), 'service');
  }
  // A word on a setup line, percent-encoded as the panel reads ssid= and pass= (WEB-16).
  const encodeWord = text => Array.from(new TextEncoder().encode(text), byte =>
    new RegExp('[A-Za-z0-9._-]').test(String.fromCharCode(byte)) ? String.fromCharCode(byte) : '%' + byte.toString(16).toUpperCase().padStart(2, '0')).join('');
  const serviceDown = error => {
    service.up = false; service.failures++; service.why = (error && error.message) || 'offline'; service.seconds = error && error.seconds;
    service.whyKey = (error && error.timedOut && 'page.service.timeout') || (error && error.key) || (error && error.message ? '' : 'page.service.offline');
  };
  // A service card as the pages use it; the manifest names follow from the id, as mksite.py writes them.
  // A board the service can configure but this publish has no image for is unsupported here, and says so.
  function boardOf(card) {
    const imaged = (D.installable || []).includes(card.id), usable = card.status !== 'unsupported' && imaged;
    return Object.assign({}, card, {
      status: usable ? card.status : 'unsupported', unverified: card.tier !== 'verified',
      why: usable || card.status === 'unsupported' ? card.reason && card.reason.text : 'This page has no panel image for this board yet.',
      source: card.attribution && card.attribution.source,
      manifest: usable ? 'install-' + card.id + '.json' : undefined,
      devManifest: usable && (D.dev || []).includes(card.id) ? 'install-' + card.id + '-dev.json' : undefined});
  }
  // The whole index in one request (WEB-33): drawn first from the copy this browser kept, then
  // revalidated (the browser sends If-None-Match); an unchanged ETag answers null. Search and filters run here.
  const KEPT_INDEX = 'LumiLang:board-index';
  const builtinBoards = () => (D.boards || []).map(b => Object.assign({unverified: b.tier !== 'verified'}, b));
  function keptIndex() {
    try { const kept = JSON.parse(localStorage.getItem(KEPT_INDEX) || 'null'); return kept && Array.isArray(kept.boards) ? kept : null; }
    catch (error) { return null; }
  }
  function firstBoards() {
    const kept = keptIndex(), builtin = builtinBoards();
    if (!kept) return builtin;
    const cards = kept.boards.map(boardOf), have = new Set(cards.map(b => b.id));
    return cards.concat(builtin.filter(b => !have.has(b.id)));
  }
  async function indexBoards() {
    try {
      if (!serviceBase()) throw Object.assign(new Error('no board service is configured'), {key: 'page.service.none'});
      const reply = await within(fetch(serviceBase() + '/v1/boards?fields=index', {method: 'GET', credentials: 'omit', mode: 'cors'}), 'service');
      if (!reply.ok) throw Object.assign(new Error(reply.status === 429 ? 'the daily limit was reached' : 'HTTP ' + reply.status), {key: reply.status === 429 ? 'page.service.limit' : ''});
      service.up = true;
      const tag = reply.headers.get('etag'), kept = keptIndex();
      if (tag && kept && kept.tag === tag) return null;
      const boards = (await within(reply.json(), 'service')).boards;
      try { localStorage.setItem(KEPT_INDEX, JSON.stringify({tag, boards})); } catch (error) { /* a private window keeps nothing */ }
      return boards.map(boardOf);
    } catch (error) { serviceDown(error); return builtinBoards(); }
  }
  const boardText = b => [b.name, b.maker, b.id, b.chip, b.controller, b.w && b.h ? b.w + 'x' + b.h : '', b.inch].join(' ').toLowerCase();
  // Every word must match: a name, a maker, a chip, `480x480` or `4.3`.
  const searched = (list, query) => {
    const words = String(query || '').toLowerCase().split(' ').filter(Boolean);
    return list.filter(b => { const text = boardText(b); return words.every(word => text.includes(word)); });
  };
  // @req SEC-33 - a setup line from outside is the panel's grammar whole or nothing: printable ASCII within the panel's line length, one line,
  // only keys of the setup table with valid values, the board's id, no word that is a person's (share, fp, mac, Wi-Fi) or named like a secret.
  const boardWordsOnly = line => typeof line === 'string' && window.BoardSetup.parseLine(line).ok;
  const answerWordsOnly = answer => [...(answer.candidates || []), answer.step || {}].every(part => !part.line || boardWordsOnly(part.line));
  // A board's setup line, one request, only once the board is chosen; it joins the identify session, else the one the first pick opened. @req WEB-98
  let heldSession = () => null, holdSession = () => {};   // the flow page's FP fills these
  async function fetchSetup(id) {
    const path = '/v1/boards/' + encodeURIComponent(id) + '/setup';
    try {
      const held = heldSession();
      let record;
      try { record = await serviceCall('POST', path, {client: {kind: 'page'}, session: held ? held.id : undefined}, held && held.key); }
      catch (refused) {
        if (!held || refused.status !== 401) throw refused;
        holdSession(null);   // a session the service no longer knows must not stall the pick
        record = await serviceCall('POST', path, {client: {kind: 'page'}});
      }
      if (!record || typeof record.setup !== 'string' || !boardWordsOnly(record.setup)) throw Object.assign(new Error('no usable setup line in the answer'), {key: 'page.service.noline'});
      if (record.session && record.session.key && !heldSession()) holdSession(record.session);
      service.up = true;
      return record;
    } catch (error) { serviceDown(error); throw error; }
  }
  let serviceNote = () => '<strong>The board service did not answer.</strong> ' + esc(service.why) + ' (' + service.failures +
    ' failed ' + (service.failures === 1 ? 'request' : 'requests') + ' so far). Only the boards whose ' +
    'configuration is built into the panel firmware are listed; every other board needs the service. <button class="mini" id="serviceRetry">Try again</button>';

  // USB vendor:product: the one handle on a board that re-enumerates as a new port object.
  function sigOf(p) {
    try {
      const i = (p && p.getInfo) ? p.getInfo() : null;
      if (i && i.usbVendorId !== undefined && i.usbVendorId !== null) {
        return i.usbVendorId + ':' + i.usbProductId;
      }
    } catch (e) { /* a port that will not describe itself */ }
    return null;
  }

  // @req WEB-35 - the same device across a re-enumeration: equal USB ids, or any two Espressif products (native USB changes its product id between ROM loader and application).
  const ESPRESSIF_VENDOR = 0x303a, PORT_SIG_KEY = 'LumiLang:port-sig';
  const isEspressif = signature => !!signature && Number(signature.split(':')[0]) === ESPRESSIF_VENDOR;
  const sameDevice = (first, second) => !!first && !!second && (first === second || (isEspressif(first) && isEspressif(second)));
  // The ids of the port granted in this tab, kept across a reload; ids only, never a serial number or MAC.
  function rememberSig(port) {
    portSig = sigOf(port) || portSig;
    try { if (portSig) window.sessionStorage.setItem(PORT_SIG_KEY, portSig); } catch (error) { /* no storage */ }
  }
  // The port to reuse without the chooser: the one held (still granted), else the one granted port that is the same device; null asks.
  async function grantedPort(held) {
    let list = [];
    try { list = await navigator.serial.getPorts(); } catch (error) { return null; }
    if (held && list.includes(held)) return held;
    let sig = portSig;
    try { sig = sig || window.sessionStorage.getItem(PORT_SIG_KEY); } catch (error) { /* no storage */ }
    const same = list.filter(candidate => sameDevice(sigOf(candidate), sig));
    return same.length === 1 ? same[0] : null;
  }

  // Asked repeatedly because the installer lets go asynchronously. Tried in
  // order: the installer's port, then ones matching the working adapter, then
  // the rest; `onlySig` keeps a slow board from losing to another on the bench.
  // Only a port the browser lists now is tried, never the object from before a re-enumeration; `claimSawPort` tells a busy port from none.
  let claiming = false, claimSawPort = false;
  async function openWhenFree(ms, onlySig) {
    const t0 = Date.now();
    claiming = true; claimSawPort = false;
    try {
      while (Date.now() - t0 < ms) {
        let list = [];
        try { list = await withTimeout(navigator.serial.getPorts(), SIGNALS_MS, 'getPorts'); } catch (e) {}
        let cands = list.slice();
        if (onlySig) cands = cands.filter(p => sameDevice(sigOf(p), onlySig));
        const rank = p => (p === installPort ? 0 : sameDevice(sigOf(p), portSig) ? 1 : 2);
        cands.sort((a, b) => rank(a) - rank(b));
        claimSawPort = claimSawPort || cands.length > 0;
        for (const p of cands) {
          try { await attach(p); installPort = p; return true; } catch (e) { /* still held */ }
        }
        await sleep(150);
      }
      return false;
    } finally { claiming = false; }
  }

  // @req WEB-35 - one action takes the port at a time: marked before its first await, so a second press refuses; `lockControls` shows it in the same tick.
  let acting = null;
  function actionEnds() { if (acting) { acting = null; lockControls(); } }
  async function exclusive(work, ...args) {
    if (acting) return null;
    const mine = acting = {};
    lockControls();
    try { return await work(...args); } finally { if (acting === mine) actionEnds(); }
  }

  // @req HW-147
  // A native-USB panel keeps a short ring of what arrives and drops the rest of a burst silently, so a line goes out in pieces, one line at a time.
  const LINE_CHUNK = 64, LINE_PACE_MS = 10;
  // @req SEC-33 - one call is one console line: a control character would end it and start another command.
  const CONTROL_CHARACTER = new RegExp('[\\x00-\\x1f\\x7f]');
  let lineQueue = Promise.resolve();
  // @req WEB-75 - a chunk the port does not take ends the line with a timeout; a new port starts a new queue, so a hung write never holds a later one.
  const freshLineQueue = () => { lineQueue = Promise.resolve(); };
  function writeLine(writer, line) {
    if (CONTROL_CHARACTER.test(line)) return Promise.reject(Object.assign(new Error('a line holding a control character was not sent'), {refused: true}));
    SERIAL_LOG.sent(line);
    const bytes = new TextEncoder().encode(line + '\n');
    lineQueue = lineQueue.catch(() => {}).then(async () => {
      for (let at = 0; at < bytes.length; at += LINE_CHUNK) {
        if (at) await sleep(LINE_PACE_MS);
        await within(writer.write(bytes.slice(at, at + LINE_CHUNK)), 'write');
      }
    });
    return lineQueue;
  }
  // `len=` leads the line and counts what follows it, so the panel can tell a loss from a short line.
  function sealSetup(line) {
    return 'setup ' + window.BoardSetup.sealLine(line.replace(/^setup /, ''));
  }

  // Lines off `reader` until it ends; resolves with why it ended.
  async function readLines(reader, onLine) {
    let buf = '';
    try {
      for (;;) {
        const {value, done} = await reader.read();
        if (done) return 'the stream ended';
        buf += value;
        let i;
        while ((i = buf.indexOf('\n')) >= 0) {
          const line = buf.slice(0, i).replace(/\r$/, '');
          SERIAL_LOG.received(line);
          onLine(line);
          buf = buf.slice(i + 1);
        }
      }
    } catch (e) { return (e && e.message) || String(e); }
    finally { if (buf) SERIAL_LOG.received(buf); }   // what a reset or an unplugging cut short belongs to the log too
  }
"""

# The QR encoder and the setup session (WEB-32).
SERIAL_JS += "\n" + r"""
  // @req WEB-117 - the page speaks what the person chose: in the address the site sends (?lang= or /de/), then on this page before, else what
  // the browser asks for.
  function languageChoice() { return {key: 'lumilang-page-language', languages: ['en', 'de']}; }   // a function: the page asks before this line has run
  function pageLanguage() {
    const asked = new URLSearchParams(location.search || '').get('lang'), path = location.pathname || '';
    let kept = null;
    try { kept = JSON.parse(localStorage.getItem(languageChoice().key) || 'null'); } catch (blocked) { /* a private window keeps nothing */ }
    const chosen = [asked, new RegExp('(^|/)de/').test(path) ? 'de' : null, kept];
    return chosen.find(language => languageChoice().languages.includes(language)) || (String(navigator.language || 'en').slice(0, 2) === 'de' ? 'de' : 'en');
  }
""" + (ROOT / "tools" / "qr-code.js").read_text() + "\n" + (ROOT / "tools" / "seriallog.js").read_text() + "\n" + (ROOT / "tools" / "setupsession.js").read_text()

# What the page builds the session UI from: its own env, then the lists.
SESSION_INIT = r"""
  // @req WEB-32: the setup session's form and "My setups".
  // What the page's fields hold, to take out of the serial log a help request offers.
  const typedSecrets = () => [['password', typedPassword()]];
  const saveText = (name, text) => {
    const link = document.createElement('a');
    link.href = URL.createObjectURL(new Blob([text], {type: 'text/plain'}));
    link.download = name;
    link.click();
    setTimeout(() => URL.revokeObjectURL(link.href), 0);
  };
  const SS = makeSetupSession({hardware: number => boardNumber(number), boardLeft: () => S.boardLeft, $, esc, serialLog: SERIAL_LOG, typedSecrets, logHead: () => visitFacts(), save: saveText, fetch: (u, o) => fetch(u, o), within, store: localStorage, session: window.sessionStorage, api: serviceBase,
    clipboard: navigator.clipboard || {writeText: () => Promise.reject(new Error('no clipboard'))}, copySelection: () => document.execCommand('copy'),
    page: (D.fp && D.fp.page) || 'local', FormData, qr: qrSvg, now: () => Date.now(), setTimeout: (run, ms) => setTimeout(run, ms), clearTimeout: id => clearTimeout(id), shareOff: () => !!($('shareOff') && $('shareOff').checked),
    strings: D.sessionStrings, lang: pageLanguage(),
    // A support request's pictures are drawn on a canvas before they are shown and sent (R66).
    bitmap: window.createImageBitmap ? (file, options) => window.createImageBitmap(file, options) : null, makeCanvas: () => document.createElement('canvas'),
    objectUrl: {make: blob => URL.createObjectURL(blob), revoke: url => URL.revokeObjectURL(url)}});
  SS.retryDeletes();   // @req WEB-32
  SS.checkRequests();   // @req WEB-70 - asks only for the support requests this browser holds
  SS.renderMine();
  $('ssDetails').ontoggle = () => { if ($('ssDetails').open) SS.renderEvidence(); };
"""
SESSION_FORM_HTML = """<details id="ssDetails"><summary id="ssSummary">Tell us what you know about the board (optional)</summary><div id="ssEvidence"></div></details>"""
SESSION_MINE_HTML = """<div id="ssHelp" class="card" hidden></div><details id="ssMineBox"><summary id="ssMineHead">My setups</summary><div id="ssMine"></div></details>"""

# The page's head: robots and referrer (WEB-1), the import map for the importers (WEB-25), the flasher and the setup line's composer (HW-149).
PAGE_HEAD = """<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="robots" content="noindex,nofollow">
<meta name="referrer" content="no-referrer">
<script type="importmap">{"imports": {"yaml": "./""" + third_party("yaml") + """/index.js"}}</script>
<script type="module">import * as esptool from "./""" + third_party("esptool-js") + """/bundle.js"; window.esptool = esptool;</script>
<script type="module" data-pkg="board-setup" data-src="board-fingerprint/setup.js">import * as BoardSetup from "./board-fingerprint/setup.js"; globalThis.BoardSetup = BoardSetup;</script>"""


# The flow: every state comes from the probe's lines and the flasher; a run's configuration is the only state it keeps (WEB-4).
# @req WEB-2
# @req WEB-3
# @req WEB-4
# @req WEB-5
FLOW_JS = r"""
<script>
(() => {
  const $ = id => document.getElementById(id);
  const D = window.FLEET || {probeFamilies: [], panelFamilies: [], firstFamilies: []};
  // @req WEB-16 - a released Home Assistant's install link carries a broker login in its fragment: dropped unread, before anything here can log, keep or send the address.
  const dropFragment = () => { if (location.hash && location.hash !== '#identify') window.history.replaceState(null, '', location.pathname + (location.search || '')); };
  dropFragment();
  window.addEventListener('hashchange', dropFragment);
__SERIAL_JS__
__NVS_JS__
__FQ_JS__
__EVIDENCE_JS__
__FP_JS__

  // What only a page built with `mksite.py --debug` shows (the log, the pin map, the console); no-ops on the published page.
  const debugView = {raw() {}, message() {}, ask() {}, clearAsk() {}, preview() {}};
__INSPECTOR_JS__

  // --- what we know right now -------------------------------------------
  const S = {
    hardware: 1, boards: 1, boardsByAddress: new Map(), sameAs: new Map(),   // which board is on the port, by number: a new one for each board the page cannot call the same (WEB-115)
    phase: 'ready', view: 'plan',
    mac: null, chip: null, chipRead: null, appVersion: null, silicon: null,   // chipRead: the ROM loader's own read, which no firmware's self-report may override
    lines: 0,
    evidenceLine: '',   // @req WEB-102 - the one line of Details about the evidence
    pending: null, sawFinished: false,
    // What the page is doing to the board (writing), or null: while set, nothing else starts and nothing else touches the port.
    busy: null, busyPort: null, interrupted: false,
    sending: false, lastAt: 0,
    // The handshake. `asking` is the id of the question the probe says it is
    // blocked on, or null; `sawState` is whether it has answered at all.
    // `probeGone` is a claim about silence, not a verdict: every line the
    // board sends refutes it and every reattachment clears it. It used to
    // latch for the life of the page, which is why a board that came back -
    // a finger on RESET, a cable replugged - could only be reached by
    // reloading, and a reload takes the transcript with it.
    sawState: false, asking: null, syncs: 0, syncRounds: 0, probeGone: false,
    // Where the port is (idle / live / retry / gone) and which stage the
    // board last said it was in. Both are reported, never assumed.
    link: 'idle', stage: 0,
    // Set while the page is waiting for a person to press the board's RESET
    // button; cleared by the first line the board sends, which is the board
    // saying they did.
    awaitingButton: null,
  };

  // The one line no open question takes as an answer: the probe repeats where it is and re-asks what it waits on.
  const SYNC = '!sync';

  // --- the memory --------------------------------------------------------
  // Wrapped because localStorage throws rather than returning null in a
  // private window, in a thumbnail capture, and wherever site data is
  // blocked - and a page that cannot remember must still work.
  const NS = 'LumiLang';
  const mem = {
    ok: true,
    read(k) {
      try { return JSON.parse(localStorage.getItem(NS + ':' + k) || 'null'); }
      catch (e) { this.ok = false; return null; }
    },
    write(k, v) {
      try { localStorage.setItem(NS + ':' + k, JSON.stringify(v)); return true; }
      catch (e) { this.ok = false; return false; }
    },
    drop(k) { try { localStorage.removeItem(NS + ':' + k); } catch (e) {} },
    index() { return this.read('index') || []; },
    get(mac) { return mac ? this.read('board:' + mac) : null; },
    put(rec) {
      if (!rec || !rec.mac) return false;
      const idx = this.index();
      if (!idx.includes(rec.mac)) { idx.push(rec.mac); this.write('index', idx); }
      return this.write('board:' + rec.mac, rec);
    },
    forget(mac) {
      this.drop('board:' + mac);
      this.write('index', this.index().filter(m => m !== mac));
    },
    all() { return this.index().map(m => this.get(m)).filter(Boolean); },

    // What a board's USB bridge can and cannot do, kept against the adapter
    // rather than against the board's MAC.
    //
    // It has to be the adapter, and the reason is the whole shape of this: the
    // moment this fact has to be read is the moment the board is saying
    // nothing, so there is no MAC to read it by. The vendor and product of the
    // bridge is what decides whether DTR and RTS reach a pair of transistors
    // at all, it is readable off a port before anything on the other end has
    // spoken, and it is stable across sessions.
    deaf(key) { return !!((this.read('noreset') || {})[key]); },
    setDeaf(key, on) {
      const m = this.read('noreset') || {};
      if (on) m[key] = true; else delete m[key];
      this.write('noreset', m);
    },
  };

  // --- what the person sees: one card at a time, one notice that asks, one progress line (WEB-35, WEB-58) -------------
  // The phase is the page's own word for where the flow is; nothing is drawn from it.
  function setPhase(p) {
    S.phase = p;
    dbg.event('state', 'page', p);  // @dbg
  }

  // @req WEB-93 - a part is written only when its content changed: writing the same content again still drops a selection inside it.
  const written = new WeakMap();
  function put(node, value, property = 'textContent') {
    const last = written.get(node);
    if (last && last.value === value && last.property === property && node[property] === last.shown) return;
    node[property] = value;
    written.set(node, {value, property, shown: node[property]});
  }

  // @req WEB-58 @req WEB-60 - board selection is one card, everything after it the step card; Back walks the stack, a card change fades and focuses.
  // A run's cards draw in the detection part; on them Back is Stop: it ends the run and returns to board selection.
  const SIDE_PARTS = {board: 'boardCard', detect: 'detectPanel'};
  const RUN_CARDS = ['probing', 'ask', 'look', 'touch', 'listen', 'offer', 'none', 'test'];
  const SLOTS = ['slotPrimary', 'slotSecondary', 'slotLink', 'cardSummary'];
  const cards = {stack: ['select'], titles: {}, shown: null};
  const firstControl = card => [...card.querySelectorAll('.primary button'), ...card.querySelectorAll('.card-body :is(button, input, select, textarea, summary, a[href])')]
    .find(control => !control.disabled && control.getClientRects().length && getComputedStyle(control).visibility !== 'hidden') || card;
  // @req WEB-75 - a reload during a run is told what was running: this tab's session storage keeps one step name, no board, answer or consent.
  const FLOW_KEY = 'df.flow', WRITE_KINDS = ['starting', 'preparing', 'writing'];
  const RESUME_WORD = {starting: 'status.preparing', preparing: 'status.preparing', writing: 'status.writing', testing: 'cards.test', ask: 'cards.ask', look: 'cards.look', none: 'cards.none', test: 'cards.test'};
  function markFlow(what) {
    try { if (what) window.sessionStorage.setItem(FLOW_KEY, what); else window.sessionStorage.removeItem(FLOW_KEY); } catch (blocked) { /* no tab storage */ }
  }
  function takeFlow() {
    try { const what = window.sessionStorage.getItem(FLOW_KEY); markFlow(null); return what; } catch (blocked) { return null; }
  }
  function stoppable(run) {
    if (run) $('cards').dataset.run = 'on'; else delete $('cards').dataset.run;
    $('cardBack').textContent = FP.say(run ? 'cards.stop' : 'cards.back');
  }
  // `filled`: the step's slots are already drawn. Within a run the card changes its content in place: no fade (WEB-100).
  function showCard(name, filled) {
    const at = cards.stack.indexOf(name), run = RUN_CARDS.includes(name), shown = run ? 'detect' : name;
    const same = cards.shown === name, running = run && RUN_CARDS.includes(cards.shown);
    if (run) markFlow(name); else if (name === 'select') markFlow(null);
    if (S.kept && ['select', 'detect'].includes(name)) sayOutcome('');   // @req WEB-116 - that install is over
    if (at >= 0) cards.stack.length = at + 1; else cards.stack.push(name);
    const [card, heading] = name === 'select' ? [$('picker'), $('pickHead')] : [$('side'), $('cardHead')];
    if (SIDE_PARTS[shown]) for (const [part, id] of Object.entries(SIDE_PARTS)) $(id).hidden = part !== shown;
    put($('cardHead'), cards.titles[name] || '', 'innerHTML');
    if (cards.shown === name && !filled) return;
    if (!filled) for (const id of SLOTS) $(id).innerHTML = '';
    if (name === 'board' && cards.twin) put($('cardSummary'), cards.twin);   // @req WEB-118 - Back to the card says it again
    stoppable(run);
    cards.shown = $('cards').dataset.card = name;
    if (name === 'detect') FP.redraw();
    if (run) $('flashDetails').hidden = false;   // @req WEB-93 - a run has something to report from its first card
    if (!$('flashDetails').hidden) drawDetails();
    dbg.event('state', 'card', name);  // @dbg
    if (!running && card.animate && !(window.matchMedia && matchMedia('(prefers-reduced-motion: reduce)').matches)) card.animate([{opacity: 0}, {opacity: 1}], 150);
    put($('cardSaid'), heading.textContent);
    if (!same) firstControl(card).focus();
    if (same && ['ask', 'look'].includes(name) && (document.activeElement === document.body || (document.activeElement || {}).disabled)) firstControl(card).focus();   // the answered button went
  }
  // @req WEB-58 @req WEB-59 - a run's step: its body, its buttons in the fixed slots (an empty one keeps its place), the run so far in the summary.
  function stepCard(name, body, parts) {
    cards.titles[name] = parts.head || esc(FP.say('cards.' + name));
    put($('fpBox'), body, 'innerHTML');
    if (parts.refresh && cards.shown === name) return;   // @req WEB-100 - a card already shown changes its body in place: no fade, no new focus
    const [secondary, link] = parts.secondary || name === 'detect' ? [parts.secondary, parts.link] : [parts.link, ''];   // @req WEB-108
    for (const [id, html] of [['slotPrimary', parts.primary], ['slotSecondary', secondary], ['slotLink', link]]) put($(id), html || '', 'innerHTML');
    put($('cardSummary'), parts.summary || '', 'innerHTML');
    showCard(name, true);
  }
  // A notice with no step under it shows on the step card as it stands, or on an empty one after board selection.
  const openSide = () => showCard(cards.shown !== 'select' ? cards.shown : Object.keys(SIDE_PARTS).find(part => !$(SIDE_PARTS[part]).hidden) || 'notice');
  $('cardBack').onclick = () => {
    if (!$('cards').dataset.run) { showCard(cards.stack[cards.stack.length - 2] || 'select'); return; }
    FP.stop();
    showCard('select');
  };

  // The one card that asks for the person: `kind` '' asks, 'warn' says a failure, 'good' says it worked.
  function banner(kind, html) {
    const b = $('banner');
    S.onBoardBack = null;
    S.bannerKind = html ? kind : null;
    if (html) timeLeft(0);
    if (!html) {
      b.hidden = true; b.innerHTML = '';
      if (cards.shown === 'notice') showCard('select');   // a notice alone was the card: dismissed, the list returns
    } else {
      openSide();
      b.className = kind;
      b.innerHTML = html;
      b.hidden = false;
    }
    refreshState();
  }
  let refreshState = () => {};

  // @req WEB-82 - one step, one decision: S.view names the blocks (data-view) the side card shows; a failure with a button is the whole card, one without falls back to its step's home.
  const HOME = {work: 'plan'};
  function drawView() {
    const banner = !$('banner').hidden && !!$('banner').innerHTML, kind = S.bannerKind, button = banner && $('banner').innerHTML.includes('<button');
    const whole = banner && kind === 'warn' && button, ask = banner && kind === '' && button;
    const step = banner && kind === 'warn' && !button ? HOME[S.view] || S.view : S.view;
    $('side').dataset.view = S.view;
    const stop = !$('progStop').hidden;   // @req WEB-108 - a wait with its Stop and its help says that alone: how the test ended comes back after it
    for (const id of VIEW_BLOCKS) {
      const mine = ($(id).dataset.view || '').split(' ').includes(step) && !(id === 'outcomeSaid' && stop), show = id === 'progress' ? mine && !whole || ask : mine && !whole && !ask;
      if (show) delete $(id).dataset.vh; else $(id).dataset.vh = '1';
    }
    for (const id of VIEW_NOTES) if (banner) $(id).dataset.vh = '1'; else if (!VIEW_BLOCKS.includes(id)) delete $(id).dataset.vh;   // the step's notes fold into the one callout
    const own = whole || ask || stop;   // @req WEB-108 - a failure, a question with its own buttons or a wait's Stop is the card's one way on
    for (const id of ['slotPrimary', 'slotSecondary', 'slotLink']) $(id).style.visibility = own ? 'hidden' : '';   // `hidden` loses to the slot's display:flex; the slots keep their place (WEB-59)
    if (whole || ask) {   // the card that took the screen takes the focus, unless a field is being typed in, and shows from its top
      const first = (new RegExp('<button[^>]*\\bid="([^"]+)"').exec($('banner').innerHTML) || [])[1], now = document.activeElement;
      if (S.shownBanner !== $('banner').innerHTML) {   // markup: ok compared with what the last read of this same getter returned, not with markup about to be written
        S.shownBanner = $('banner').innerHTML;
        if (whole && first && $(first) && !(now && ['INPUT', 'TEXTAREA', 'SELECT'].includes(now.tagName))) $(first).focus();   // a failure's retry, never a question that writes
        const body = $('side').querySelector('.card-body');
        if (body) body.scrollTop = 0;
      }
    } else S.shownBanner = null;
    const send = $('sendCfg');
    if (send) {   // @req WEB-82 - an action the state cannot perform is shown off, with the reason
      send.disabled = !port; send.setAttribute('aria-disabled', String(!port));
      if ($('sendMsg') && !port && !S.sending) $('sendMsg').textContent = FP.say('page.send.noport'); else if ($('sendMsg') && port && $('sendMsg').textContent === FP.say('page.send.noport')) $('sendMsg').textContent = '';
    }
  }
  const VIEW_BLOCKS = ['outcomeSaid', 'boardCard', 'progress', 'sendNote', 'sendBox', 'wifiStepHost', 'fpConfirm', 'fpHelp'], VIEW_NOTES = ['boardNote', 'sendNote', 'detectNote', 'probeWarn', 'installFront', 'installSends', 'updateHint', 'installHint'];
  function enter(step) { timeLeft(0); S.view = step; drawView(); const body = $('side').querySelector('.card-body'); if (body) body.scrollTop = 0; }

  // @req WEB-82 - a wait the page ends by itself shows what is left of its bound; the next status line, step or callout ends it.
  const left = {timer: null, until: 0};
  function timeLeft(seconds) {
    clearInterval(left.timer);
    $('progLeft').hidden = !seconds;
    if (!seconds) return;
    left.until = Date.now() + seconds * 1000;
    const draw = () => { const remaining = Math.ceil((left.until - Date.now()) / 1000); if (remaining > 0) $('progLeft').textContent = FP.say('wait.left', {seconds: remaining}); else timeLeft(0); };
    draw();
    left.timer = setInterval(draw, 1000);
  }
  // One progress line under the card; `pct` null keeps the bar where it is.
  function prog(pct, msg, err) {
    timeLeft(0);
    dbg.event(S.busy === 'writing' ? 'flasher' : 'state', 'progress', {pct, msg});  // @dbg
    if (msg) SERIAL_LOG.step(msg);
    const box = $('progress');
    box.hidden = false;
    box.classList.toggle('err', !!err);
    if (pct !== null && pct !== undefined) box.querySelector('.bar i').style.width = Math.max(0, Math.min(100, pct)) + '%';
    box.querySelector('.msg').textContent = msg || '';
  }
  // While the page waits on the person, the progress line and the tab say so, and the detect panel offers no Start beside the card that asks (WEB-35).
  function waiting(on) {
    const said = FP.say('status.waiting');
    S.waiting = !!on;
    dbg.event('state', 'owner', on ? 'waiting' : 'no');  // @dbg
    if (on || $('progress').querySelector('.msg').textContent === said) prog(null, on ? said : '');
    document.title = (on ? '\u25cf ' + FP.say('status.title') + ' \u00b7 ' : '') + FP.say('page.tab');
    drawStatus();
  }
  // @req WEB-44 - drawn only after STEP_SHOW_MS so a quick answer never flickers; overlapping next-step requests share one indicator.
  const STEP_SHOW_MS = 400, stepWait = {count: 0, timer: null};
  const showStep = on => { S.stepWorks = on; drawStatus(); };
  async function working(request) {
    if (stepWait.count++ === 0) stepWait.timer = setTimeout(() => showStep(true), STEP_SHOW_MS);
    try { return await request(); } finally {
      if (--stepWait.count === 0) { clearTimeout(stepWait.timer); showStep(false); }
    }
  }
  // @req WEB-93 - the last lines the page logged, stamped; they leave the page only through the report, masked.
  // The password is masked as the line is taken: the field is emptied once it is sent, and a later report could no longer find it.
  const trail = [];
  const typedPassword = () => { const field = $('wifiPass'); return field ? field.value : ''; };
  const raw = line => {
    if (String(line).trim() && consoleLineMayLeave(String(line))) {
      trail.push(new Date().toISOString().slice(11, 23) + ' ' + maskedText(line, [typedPassword()]));
      if (trail.length > REPORT_LOG_LINES) trail.shift();
    }
    SERIAL_LOG.page(line);
    debugView.raw(line);
  };

  // @req WEB-35 - one busy state from the press of Install until the run ends: controls disabled with the reason, the entry points refuse in code.
  const BUSY_CONTROLS = ['updateGo', 'installGo', 'detectOpen', 'fpIdentify', 'fpRun', 'fpPicker', 'fpUse', 'fpImpText', 'fpFmt', 'fpImpGo', 'fpImpUse',
    'cardDetect', 'portAgain', 'portEmpty', 'wrongDetect', 'declinedAgain', 'bootDone', 'noBoot', 'writeAgain', 'justConnect', 'resetBoard', 'rerunRun'];
  // kind: preparing (the board is not touched), writing, or null. A change of kind keeps the controls disabled, so no second action starts between phases.
  function showBusy(kind) {
    S.busy = kind;
    keepAwake(kind === 'preparing' || kind === 'writing');
    if (kind) markFlow(kind); else if (!RUN_CARDS.includes(cards.shown)) markFlow(null);
    dbg.event('state', 'flash', kind || 'idle');  // @dbg
    S.resetSent = false;
    lockControls();
    drawStatus();
  }
  // @req WEB-113 - the screen stays on while the page prepares or writes. The browser drops the lock with the tab, so it is asked for again when the tab is back.
  const awake = {wanted: false, asking: false, lock: null};
  async function keepAwake(wanted) {
    awake.wanted = wanted;
    if (!wanted) {
      const held = awake.lock;
      awake.lock = null;
      if (held) held.release().catch(() => {});
      return;
    }
    if (awake.lock || awake.asking || !navigator.wakeLock || document.visibilityState === 'hidden') return;
    awake.asking = true;
    try {
      const lock = await navigator.wakeLock.request('screen');
      lock.addEventListener('release', () => { if (awake.lock === lock) awake.lock = null; });
      awake.lock = lock;
      if (!awake.wanted) keepAwake(false);
    } catch (refused) { romLog('the browser may let the screen sleep during the write: ' + ((refused && refused.name) || refused));
    } finally { awake.asking = false; }
  }
  // The controls follow the busy state, or the action that has the port but has not set one yet (WEB-35).
  const busyKind = () => S.busy || (acting ? 'starting' : null);
  function lockControls() {
    const kind = busyKind();
    FP.redraw();
    for (const id of BUSY_CONTROLS) {
      const control = $(id);
      if (control) { control.disabled = !!kind; control.setAttribute('aria-disabled', String(!!kind)); control.setAttribute('aria-busy', String(!!kind)); }
    }
    for (const id of ['updateWhy', 'installWhy', 'identifyWhy']) { const line = $(id); if (line) { line.textContent = kind ? FP.say('busy.' + kind) : ''; } }
  }
  // @req WEB-35 - the sentence that leads the progress block and the warning under it follow what the page is doing; the sentence is a live region, so it changes only with the phase.
  // The one state the progress block, the status sentence, the busy reasons and Start detection follow: working, waiting (for the owner), idle.
  const ownerWaits = () => (S.waiting && !!port) || S.wifiAsks || $('banner').innerHTML.includes('<button');   // @req WEB-57
  function drawStatus() {
    const asks = ownerWaits(), what = S.busy === 'testing' || (!S.busy && FP.isRunning()) ? 'probing' : S.busy, stepping = !!S.stepWorks && !asks;   // @req WEB-44
    $('progress').dataset.state = asks ? 'waiting' : what || stepping ? 'working' : 'idle';
    if (stepping) { $('progress').dataset.step = 'next'; $('progress').hidden = false; } else delete $('progress').dataset.step;
    if (asks) $('progress').hidden = false;
    put($('progStatus'), asks ? FP.say('status.waiting') : stepping ? FP.say('status.step') : what && what !== 'probing' ? FP.say('status.' + what) : '');   // the card heading names the test
    put($('unplug'), what ? FP.say('busy.' + what + '.note') : '');
    $('unplug').hidden = !what || asks || S.link === 'retry' || S.link === 'gone';   // @req WEB-82: nothing to unplug once the port is gone
    if (S.busy !== 'writing' || asks) put($('progPct'), '');
    for (const id of ['updateWhy', 'installWhy', 'identifyWhy']) if ($(id)) $(id).hidden = asks || !S.busy;
    $('detectWrites').hidden = asks;
    drawView();
    const key = [asks, !!S.busy, FP.isRunning()].join();
    if (key !== S.choiceKey) {
      S.choiceKey = key; FP.redraw();
      if (S.busy && $('fpIdentify')) { $('fpIdentify').disabled = true; $('fpIdentify').setAttribute('aria-disabled', 'true'); }
    }
  }
  // The probe is running: this page started one, or its state says so. The card then drops Start detection.
  const probeRunning = on => FP.running(on && !S.testing);   // the test of a chosen board is the busy state's, not the card's
  function setBusy(kind, busyPort) {
    S.busyPort = kind ? busyPort : null; S.interrupted = false;
    if (kind) S.view = 'work';
    showBusy(kind);
    if (!kind) return;
    $('progress').hidden = false;
    banner('');
    $('flashSaid').hidden = $('installSaid').hidden = true;
    if ($('fpChoiceMsg')) $('fpChoiceMsg').textContent = '';
  }
  // The reason, when something is being written: what a key press or a script gets back instead of a second serial action.
  function busyReason() {
    if (!S.busy) return null;
    const reason = FP.say('busy.' + S.busy);
    raw('[refused: ' + reason + ']');
    return reason;
  }
  function writeInterrupted() {
    S.interrupted = true;
    prog(null, FP.say(S.busy === 'writing' ? 'busy.interrupted' : 'busy.unplugged'), true);
  }

  // --- the browser: Web Serial in a secure context, or the one card that says which browser to use -------------
  // Firefox's Web Serial fails esptool's reset and sync on boards Chrome writes (display-fleet#548): it gets the card, with its own reason.
  const UA = navigator.userAgent || '';
  const FIREFOX = new RegExp('\\bFirefox/').test(UA);
  // A phone or tablet cannot install, whatever its browser: Chrome on Android may name `serial` and still writes no board. A tablet asking
  // for desktop sites names a Mac or Linux; its finger gives it away. Same test as lumilang-web src/lib/phone.js.
  const PHONE = new RegExp('Android|iPhone|iPad|iPod').test(UA) || !!(navigator.userAgentData && navigator.userAgentData.mobile)
    || (navigator.maxTouchPoints > 1 && new RegExp('Macintosh|X11; Linux').test(UA) && !!window.matchMedia && matchMedia('(pointer: coarse)').matches);
  const CAN_SERIAL = !FIREFOX && !PHONE && ('serial' in navigator) && window.isSecureContext;
  // A computer is asked to switch to Chrome or Edge; a phone is told it is not supported, never sent to another browser there (owner 2026-12-27).
  function browserCard() {
    if (PHONE) { banner('warn', '<strong>' + esc(FP.say('page.phone.head')) + '</strong> ' + esc(FP.say('page.phone.text'))); return; }
    banner('warn', '<strong>' + esc(FP.say('page.browser.head')) + '</strong> ' + esc(FP.say(FIREFOX ? 'page.browser.firefox' : 'page.browser.text')) +
      ' ' + esc(FP.say('page.browser.switch')) + '<p><button class="btn" id="copyAddress">' + esc(FP.say('page.browser.copy')) + '</button></p>');
    $('copyAddress').onclick = () => copy(location.href, FP.say('page.browser.copied'));
  }

  // --- the port ----------------------------------------------------------
  // One holder at a time: the page lets go before the ROM-loader session opens it.
  let port = null, writer = null, reader = null, piping = null, installPort = null;

  // Which attachment a read loop belongs to. A read that ends because this
  // page let go of the port is not a board going away, and telling those two
  // apart is the difference between recovering and flapping.
  let linkGen = 0;

  // What the working port said about itself (sigOf, in SERIAL_JS).
  let portSig = null;

  // Said continuously, and honestly, because a silent stall is what made a
  // dropped port look like a dead page. Four states, because what the
  // operator should do next differs in every one of them: talking to it,
  // lost it and looking, lost it and stopped looking, never had it.
  function setLink(state, what) {
    S.link = state;
    dbg.event('state', 'link', state + ': ' + what);  // @dbg
    if (state === 'retry' || state === 'gone') {   // the published page has no #linkNow: the progress line says it
      probeRunning(state === 'retry');   // no start button while the page looks for the port again
      prog(null, what, state === 'gone');
    }
    const el = $('linkNow');
    if (!el) return;
    el.dataset.shown = '1';
    el.dataset.link = state;
    el.textContent = what;
  }
  const linkLive = () => FP.say('page.link.live');

  // Every signal this page sends goes out through here, so that a port which
  // refuses them says so once, in the log, whoever asked. The quiet resets
  // the page does on the operator's behalf used to swallow the exception
  // whole: where Web Serial will not take signals at all, the operator saw a
  // page that did nothing and said nothing about having failed to.
  let signalError = null;
  async function setSignals(sig, what) {
    if (!port) return false;
    try { await withTimeout(port.setSignals(sig), SIGNALS_MS, 'setSignals'); return true; }
    catch (e) {
      signalError = (e && e.message) || String(e);
      raw('[' + what + ' was refused by the port: ' + signalError + ']');
      return false;
    }
  }

  async function attach(p) {
    const opening = p.open({baudRate: 115200, bufferSize: 8192});
    try { await withTimeout(opening, OPEN_MS, 'open'); } catch (error) {
      opening.then(() => p.close()).catch(() => {});   // an open that lands late must not keep the port from the next try
      throw error;
    }
    port = p;
    freshLineQueue();
    // The signal state after open() is nobody's to assume, and on one
    // platform it is not even the browser's: Linux raises DTR and RTS inside
    // the tty layer on open, before any application is handed the fd, with no
    // way to ask it not to. On the usual two-transistor auto-reset circuit
    // both-asserted cancels out and nothing happens - which is why opening a
    // serial port does not reset an ESP board - but a bridge that takes RTS
    // straight to EN holds the chip in reset for as long as the port is open,
    // and nothing sent afterwards is ever heard. So the first thing done with
    // a fresh port is to put both lines into the state that means "run".
    await setSignals({dataTerminalReady: false, requestToSend: false},
                     'clearing DTR and RTS after open');
    rememberSig(p);
    writer = port.writable.getWriter();
    const dec = new TextDecoderStream();
    piping = port.readable.pipeTo(dec.writable).catch(() => {});
    reader = dec.readable.getReader();
    setLink('live', linkLive());
    readLoop(++linkGen);
  }

  async function release() {
    if (!port) return;
    const p = port;
    port = null;
    linkGen++;               // this is us letting go, not the board leaving
    try { if (reader) { await settle(reader.cancel(), 'cancel'); reader.releaseLock(); } } catch (e) {}
    if (piping) await settle(piping, 'pipe');
    try { if (writer) writer.releaseLock(); } catch (e) {}
    reader = writer = piping = null;
    await settle(p.close(), 'close');
  }

  // @req WEB-115 - native USB leaves the port at every restart the page orders; any other departure may bring back another board.
  // A swap inside that time is refused by the panel: the line carries the address the page read.
  const ORDERED_RESTART_MS = 15000;
  const restarting = () => { S.restartAt = Date.now(); S.resetSent = true; };
  function portLeft(signature) { if (!isEspressif(signature) || Date.now() - (S.restartAt || 0) > ORDERED_RESTART_MS) S.boardLeft = true; }

  // --- losing the port, and getting it back ------------------------------
  //
  // Three real ways it goes, and they do not look alike from here:
  //
  //   - the cable comes out. The port is revoked and the browser raises
  //     `disconnect`.
  //   - the board resets itself on the chip's own USB peripheral. The stream
  //     dies and the device re-enumerates with nothing revoked and no event
  //     raised at all.
  //   - the board is put into download mode with BOOT held, which does the
  //     first while the chip is still sitting on the desk.
  //
  // Only one of the three raises an event, so the read failing is the signal
  // that covers all of them and the event is an accelerator on top. Both
  // paths land here; landing here twice is harmless.
  //
  // What is NOT done here is as much of the point: the transcript is not
  // cleared, nothing is reloaded, and no configuration the run established is
  // thrown away. Losing the log is most of why a reload felt bad.
  let relinking = null;
  const RELINK_MS = 60000;

  async function onLinkLost(why) {
    if (relinking || !port) return;
    portLeft(portSig);
    linkGen++;                         // orphan any read loop still in flight
    const had = port;
    port = null;
    try { if (reader) reader.releaseLock(); } catch (e) {}
    try { if (writer) writer.releaseLock(); } catch (e) {}
    reader = writer = piping = null;
    // Every timer that is waiting on a board there is no longer a path to.
    // Left running, the handshake retry counts its eight tries out against a
    // closed port and reports "nothing is answering" over the top of a page
    // that is in the middle of reconnecting.
    clearInterval(S.tsync); clearTimeout(S.t2); clearTimeout(S.tboot);
    await settle(had.close(), 'close');   // already revoked, or never answering
    debugView.clearAsk();   // its question belongs to a session this page can no longer reach
    S.asking = null;
    raw('[the port went away: ' + why + ']');
    setLink('retry', FP.say('page.link.lost'));
    relinking = relink();
  }

  async function relink() {
    // openWhenFree does the waiting and the matching. The OS can hold a port
    // for a second or two after the device is already back, and a board being
    // reflashed is gone for longer than that.
    const ok = await openWhenFree(RELINK_MS, portSig);
    relinking = null;
    if (!ok) {
      setLink('gone', FP.say('page.board.gone'));
      stuckCard(FP.say('page.unplug'), () => { setLink('retry', FP.say('page.link.lost')); relinking = relink(); });
      return;
    }
    resumeFromProbe();
  }

  // Back on a port, and the page's memory of where the run was is now the
  // least reliable thing it holds: the board may have reset, been reflashed,
  // or simply carried on without a listener. So nothing is restored from
  // memory - the probe is asked, and what it answers is what the page shows.
  // This is the page's own stated principle, "the page asks the board where
  // it is rather than assuming", applied to the case it was never applied to.
  function resumeFromProbe() {
    banner('');
    if (S.boardLeft && S.kept && !S.wifiAsks) unknownBoard();   // that board is done: what comes now starts from nothing
    if (S.boardLeft && (S.settled || S.pending || FP.glassAsks() || S.wifiAsks)) { readAgain(); return; }   // nothing owed to or asked of the board that left goes to another
    S.sawState = false;
    S.asking = null;
    S.syncs = 0;
    S.probeGone = false;
    if (cards.shown === 'probing' && FP.unread()) S.detected = S.fpHold = false;   // the first record never came: the probe's state starts the run again
    clearTimeout(S.t2);
    raw('[reattached — asking the board where it is]');
    prog(null, FP.say('page.board.back'));
    S.syncRounds = 0;
    armSync(() => quietOrWaiting(() => resumeFromProbe(), null));
  }

  // A claim of silence rests on evidence, not on a timer. While lines are still arriving the board is answering, whatever it
  // has not answered yet, so the card that tells a person to press RESET - the worst button to invite during a write - is
  // refused and the wait says it is waiting instead. Bounded: a board that talks on without ever answering the handshake
  // ends on a card that says that, never in a loop. @req WEB-82
  const SPOKE_RECENTLY_MS = 6000, SYNC_ROUNDS_MAX = 3;
  const boardSpeaking = () => S.lines > 0 && Date.now() - S.lastAt < SPOKE_RECENTLY_MS;
  function quietOrWaiting(retry, note) {
    if (boardSpeaking() && S.syncRounds < SYNC_ROUNDS_MAX) {
      S.syncRounds++;
      S.syncs = 0;   // the line that proves it talks has already cleared `probeGone` in onLine; only the count restarts
      setLink('live', FP.say('page.link.waiting'));
      prog(null, FP.say('page.waiting.answer'));   // the share stays where the run put it: only the wait's words change
      armSync(() => quietOrWaiting(retry, note));
      return;
    }
    const talking = boardSpeaking();
    setLink('live', FP.say(talking ? 'page.link.waiting' : 'page.link.silent'));
    if (note) prog(5, FP.say(talking ? 'page.waiting.answer' : note), true);
    stuckCard(FP.say(talking ? 'page.talking' : 'page.silent'), retry);
  }

  // The handshake, retried rather than waited on: the first one can genuinely
  // be lost, because the probe leaves 1.5 s after reset before its console
  // exists, and `!sync` is safe to repeat by construction. Bounded, because a
  // page left open must not become a loop against a board that answers
  // everything with an error.
  function armSync(giveUp) {
    clearInterval(S.tsync);
    sync();
    S.tsync = setInterval(() => {
      if (S.sawState || panelAnswered()) { clearInterval(S.tsync); return; }
      if (S.syncs >= 8) {
        dbg.event('timer', 'tsync', 'gave up after 8 handshakes');  // @dbg
        clearInterval(S.tsync);
        S.probeGone = true;
        giveUp();
        return;
      }
      sync();
    }, 2000);
  }

  // `answering` is the default because almost every line this page sends is
  // an answer, and the controls have to come down when one goes. The
  // handshake is the exception: it is not an answer, so it leaves whatever is
  // on screen exactly where it is.
  // A Wi-Fi password on a setup line never reaches the log.
  const shown = line => line.replace(new RegExp('( pass=)\\S*'), '$1********');
  const write = (line, answering = true) => {
    if (!writer) {
      raw('[not sent, no port: ' + shown(line) + ']');
      return;
    }
    raw('> ' + shown(line));
    dbg.event('tx', 'line', shown(line));  // @dbg
    const mine = writer;
    writeLine(writer, line).catch(error => {   // a port that went away is reported by the reader; one that stopped taking bytes is lost here
      if (error && error.refused) raw('[' + error.message + ']');
      if (error && error.timedOut && writer === mine) onLinkLost(FP.say('page.write.late', {seconds: error.seconds}));
    });
    if (answering) debugView.clearAsk();
  };
  // Once the board has been established as unreachable, stop asking. An
  // unbounded retry against something that answers every line with an
  // error is a loop, and this page has to survive being left open. Neither
  // condition is permanent: `probeGone` is cleared by the board speaking
  // again, and a port comes back on its own.
  const sync = () => {
    if (S.probeGone || !port) return;
    S.syncs++;
    write(SYNC, false);
  };


  async function readLoop(gen) {
    FP.onOpen();   // @req WEB-28 - what speaks from here on may be another firmware
    const why = await readLines(reader, onLine);
    // Only a loop that is still the current one is evidence about the board.
    // A read that ends after this page let go of the port, or after a later
    // attachment replaced it, is this page's own doing.
    if (gen === linkGen && port) onLinkLost(why || 'the read ended');
  }

  // The browser's own notice. It covers the cable coming out and nothing
  // else, which is why it is an accelerator rather than the mechanism: it
  // arrives sooner than a failed read when it arrives at all, and for two of
  // the three ways a board goes away it never arrives.
  if (CAN_SERIAL && navigator.serial.addEventListener) {
    navigator.serial.addEventListener('disconnect', e => {
      const signature = (e && e.target && sigOf(e.target)) || portSig;
      if (sameDevice(signature, portSig)) portLeft(signature);
      // During a write the flasher holds the port, so `port` is null: the unplug is still said, and nothing restarts.
      if (S.busy && S.busy !== 'testing') {
        if (S.resetSent && isEspressif(signature)) return;   // @req WEB-109 - the write is over and native USB leaves at its reset: nothing was interrupted
        if (!e || !e.target || e.target === S.busyPort) writeInterrupted();
        return;
      }
      if (!port || (e && e.target && e.target !== port)) return;
      onLinkLost('the browser says the device was disconnected');
    });
    // A board arriving. While a claim is running, openWhenFree is already
    // polling and will find it; this is what picks one up after that gave up
    // (stuckCard), so that a board plugged back in five minutes later still just works.
    navigator.serial.addEventListener('connect', () => {
      if ((S.busy && S.busy !== 'testing') || port || relinking || claiming || !S.onBoardBack) return;
      const again = S.onBoardBack;
      S.onBoardBack = null;
      again();
    });
  }

  // RTS pulls EN low with DTR clear: a restart into the application, held longer than esptool's 100 ms for boards with a
  // large capacitor on EN; a board without the circuit ignores it, so this says what it sent, never that the board reset.
  const RESET_HOLD_MS = 250;

  async function pulseReset(quiet) {
    if (busyReason()) return false;
    if (!port) {
      if (!quiet) banner('warn', esc(FP.say('page.reset.none')));
      return false;
    }
    signalError = null;
    // An edge, not a level: the pulse starts from "run" so that what the board
    // sees is a transition, whatever state the driver left the lines in.
    let ok = await setSignals({dataTerminalReady: false, requestToSend: false},
                              'clearing DTR and RTS');
    if (ok) {
      await sleep(20);
      ok = await setSignals({dataTerminalReady: false, requestToSend: true},
                            'pulling EN low over RTS');
    }
    if (ok) {
      await sleep(RESET_HOLD_MS);
      ok = await setSignals({dataTerminalReady: false, requestToSend: false},
                            'releasing EN');
    }
    if (!ok) {
      raw('[reset not sent: ' + (signalError || 'unknown') + ']');
      banner('warn', '<strong>' + esc(FP.say('page.signals.refused', {why: signalError || FP.say('page.unknown')})) + '</strong>');
      return false;
    }
    S.pulsedAt = Date.now();
    raw('[reset pulse: RTS asserted ' + RESET_HOLD_MS + ' ms with DTR clear]');
    if (!quiet) banner('', esc(FP.say('page.reset.sent')));
    return true;
  }

  // esptool's USB-Serial-JTAG reset, tried once when the ordinary pulse has
  // demonstrably produced nothing.
  //
  // It is a different mechanism rather than the same one harder, which is the
  // only kind of second attempt worth making: if RTS reaches no transistor,
  // no amount of RTS will. This sequence is for the other wiring - an
  // ESP32-S3 or -C3 reached through the chip's own USB peripheral, where DTR
  // and RTS are read by the USB-Serial-JTAG block and not by anything on the
  // board. Each step is its own call because what that block reads is the
  // transitions, not the endpoints. On a board that does have the ordinary
  // circuit the sequence ends exactly where the ordinary pulse ends - EN
  // released with IO0 high - so trying it costs one boot and risks nothing.
  async function jtagReset() {
    const steps = [
      [{dataTerminalReady: false, requestToSend: false}, 100],
      [{dataTerminalReady: true}, 0],
      [{requestToSend: false}, 100],
      [{requestToSend: true}, 0],
      [{dataTerminalReady: false}, 0],
      [{requestToSend: true}, 100],
      [{requestToSend: false}, 0],
      [{dataTerminalReady: false}, 0],
    ];
    for (const st of steps) {
      if (!await setSignals(st[0], 'the USB-Serial-JTAG reset sequence')) return false;
      if (st[1]) await sleep(st[1]);
    }
    S.pulsedAt = Date.now();
    raw('[tried the USB-Serial-JTAG reset sequence instead]');
    return true;
  }

  // Whether a reset worked is a question this page can answer, and until now
  // it never asked. Both images it flashes announce themselves at boot - the
  // probe 1.5 s after reset, the panel as soon as it has read its own MAC -
  // and the ROM prints its own banner before either. So three seconds of
  // complete silence after a reset is not a slow board; it is a board that
  // did not restart.
  //
  // That distinction is the whole of this. Without it the page sent `!sync`
  // eight times into a chip that was not listening and then reported that
  // nothing was answering - which describes the symptom to an operator who
  // already knew it, and names neither the cause nor the way out.
  const BOOT_EVIDENCE_MS = 3000;

  function watchForBoot(giveUp) {
    clearTimeout(S.tboot);
    const from = S.lines;
    S.tboot = setTimeout(async () => {
      dbg.event('timer', 'tboot', 'first look, lines ' + (S.lines - from));  // @dbg
      if (S.lines > from) { resetWorks(); return; }
      raw('[nothing from the board ' + (BOOT_EVIDENCE_MS / 1000) +
          ' s after the reset]');
      await jtagReset();
      const then = S.lines;
      S.tboot = setTimeout(() => {
        dbg.event('timer', 'tboot', 'second look, lines ' + (S.lines - then));  // @dbg
        if (S.lines === then) giveUp(); else resetWorks();
      }, BOOT_EVIDENCE_MS);
    }, BOOT_EVIDENCE_MS);
  }

  // --- what this adapter can do ------------------------------------------
  //
  // On a board whose bridge has no auto-reset circuit, "press RESET" is not an
  // error to recover from. It is what happens after every flash, for the life
  // of the board. Finding that out again each time costs two pulses and six
  // seconds before the only instruction that was ever going to matter, so it
  // is found out once and then remembered.
  //
  // Keyed on the adapter because that is the thing that can be read while the
  // board is silent, and self-correcting in both directions: a reset that is
  // seen to work clears the record, so one bad window cannot condemn a working
  // board to being pressed by hand for the rest of the project.
  function portKey() {
    const s = sigOf(port);
    return s ? 'usb:' + s : 'port:unknown';
  }

  const portIsDeaf = () => mem.deaf(portKey());

  function recordDeaf() {
    mem.setDeaf(portKey(), true);
  }

  function resetWorks() {
    if (!portIsDeaf()) return;
    mem.setDeaf(portKey(), false);
    raw('[a reset over DTR/RTS worked on this adapter after all - forgetting ' +
        'that it did not]');
  }

  // Waiting for a person to press RESET: the board's first line is the answer, and the button covers one that stays silent.
  function waitForTheButton(kind, html, resume) {
    clearInterval(S.tsync);
    clearTimeout(S.t2); clearTimeout(S.tp); clearTimeout(S.tboot);
    S.probeGone = true;
    const go = () => {
      if (!S.awaitingButton) return;
      S.awaitingButton = null;
      // A board that speaks within a window of a pulse this page sent was
      // woken by the pulse, not by a finger - so this adapter does reset after
      // all, and the record saying it does not is wrong. The window is the
      // same one watchForBoot waits out, which is what keeps this from
      // crediting the pulse for a button pressed long afterwards.
      if (S.pulsedAt && Date.now() - S.pulsedAt < BOOT_EVIDENCE_MS) resetWorks();
      banner('');
      resume();
    };
    S.awaitingButton = go;
    banner(kind, html + '<p><button class="btn" id="didReset">' + esc(FP.say('page.reset.pressed')) + '</button> ' +
      '<button class="btn ghost" id="tryReset">' + esc(FP.say('page.reset.try')) + '</button></p>');
    const b = $('didReset');
    if (b) b.onclick = go;
    const t = $('tryReset');
    // The way back from a wrong answer. If this adapter turns out to reset
    // after all, watchForBoot sees the board speak and forgets that it did not.
    if (t) t.onclick = async () => {
      await pulseReset(true);
      watchForBoot(() => { if (S.awaitingButton) banner(kind, html + '<p>' + esc(FP.say('page.reset.still')) + ' ' +
        '<button class="btn" id="didReset">' + esc(FP.say('page.reset.pressed')) + '</button></p>'); const b2 = $('didReset'); if (b2) b2.onclick = go; });
    };
  }

  // A board known to reach no reset from here: the instruction comes first, before any pulse is tried.
  function askForTheButton(resume) {
    waitForTheButton('', '<strong>' + esc(FP.say('page.reset.press.head')) + '</strong> ' + esc(FP.say('page.reset.press.text')), resume);
  }

  // Silence after both resets: the lines reach nothing, so the chip still sits in its ROM loader; learnt for this adapter.
  function saySignalsReachNothing(retry) {
    recordDeaf();
    probeRunning(false);
    waitForTheButton('warn', '<strong>' + esc(FP.say('page.reset.deaf.head')) + '</strong> ' +
      esc(signalError ? FP.say('page.reset.deaf.refused', {why: signalError}) : FP.say('page.reset.deaf.lines')) + ' ' +
      esc(FP.say('page.reset.deaf.press')), retry);
  }

  // --- every line the board sends ---------------------------------------
  function onLine(line) {
    if (!line.trim()) return;
    dbg.event('rx', 'line', line);  // @dbg
    // A board that has just spoken is a board that has just restarted, and on
    // the boards this matters for that is a person's finger rather than
    // anything this page sent. Taken first, so that whatever resumes below
    // starts from a clean count rather than from this line.
    if (S.awaitingButton) S.awaitingButton();
    S.lines++;
    S.lastAt = Date.now();
    if (bootText.listening && bootText.lines.length < 4000) bootText.lines.push(line);
    if (line.startsWith('{"t"')) bootText.speaksProbe = true;
    // "Gone" is a claim about silence, and a line is its refutation. This
    // used to latch for the life of the page, so a board that came back -
    // reset by a finger, replugged, or simply slower than eight handshakes -
    // stayed unreachable until somebody reloaded, which threw the transcript
    // away to fix a board that was already fixed.
    if (S.probeGone) {
      S.probeGone = false;
      raw('[the board is talking again]');
      if (port) setLink('live', linkLive());
    }

    // The IDF banner is the only place the running firmware names its build.
    const v = line.match(/App version:\s*(\S+)/);
    if (v) S.appVersion = v[1];
    FP.onLine(line);   // @req WEB-28

    let msg = null;
    try { msg = JSON.parse(line); } catch (e) { /* not ours; show it raw */ }
    if (!msg || typeof msg !== 'object') { FP.onRaw(line); raw(line); return; }

    switch (msg.t) {
      case 'board':
        S.silicon = msg;
        S.chip = S.chipRead || chipNamed(msg.chip) || S.chip;
        if (S.handoverSent) probeBack();
        break;   // no MAC on this line or any other a firmware prints (SEC-24): the page's own is the ROM loader's read
      case 'panel':
        S.chip = S.chipRead || chipNamed(msg.chip) || S.chip;
        // `up` marks the probe's own map record, not the panel's. The line is the answer: no firmware prints a MAC (SEC-24).
        if (!('up' in msg)) {
          probeRunning(false);
          S.lastPanel = msg;
          onPanelIdentity(msg);
        }
        break;
      case 'wifi':   // @req WEB-57: the networks `wifi scan` heard
        WIFI.heard(msg);
        break;
      case 'needcfg':   // the panel saying it has no settings: itself an answer, and the next step in its own words
        onPanelIdentity(Object.assign({chip: S.chip, id: ''}, S.lastPanel, {t: 'needcfg', cfg: 'none'}));
        break;
      case 'observe': case 'pin': case 'driving': case 'released': case 'contention': case 'drive_slow':
      case 'stage': case 'roles': case 'i2c': case 'verdict': case 'disclaimer':
        debugView.message(msg);
        break;
      case 'state':
        onState(msg);
        break;
      case 'fp':   // @req WEB-25
        FP.onRecord(line);
        break;
      case 'hello':   // @req WEB-28
        S.said = msg.fwk || S.said;
        S.hello = msg;
        FP.onHello(msg);
        break;
      case 'confirm':   // @req WEB-30: the glass asks, then keeps or reverts
        if (['derived', 'reverted'].includes(msg.state)) restarting();   // the panel restarts after either, and native USB leaves the port
        if (['asking', 'kept'].includes(msg.state)) S.restartAt = 0;   // the board is back from that restart: from now on leaving is leaving
        FP.onConfirm(msg);
        break;
      case 'screen':    // @req WEB-30: a report the panel kept for the service
        FP.onScreen(msg);
        break;
      case 'setup':
        onSetupResult(msg);
        break;
      case 'boot':   // @req WEB-39: the probe restarts into the panel beside it
        prog(65, FP.say('apply.restart'));
        break;
      case 'warn':
        banner('warn', '<strong>' + esc(FP.say('page.probe.says')) + '</strong> ' + esc(msg.msg));
        break;
      case 'err':
        // This page cannot cause this one any more - it sends nothing into an
        // open question but an answer the operator chose. It is still worth
        // handling, because a person typing in the box below can, and the
        // question is recoverable rather than lost: the probe repeats it on
        // request, so say so and ask for it.
        if (S.bootPanel && (new RegExp('panel').test(msg.msg || '') || new RegExp('^boot').test(msg.cmd || ''))) {
          bootRefused(msg.msg);   // the probe's flash holds no panel to start
        } else if (msg.msg === 'unknown command' && /^hello/.test(msg.cmd || '')) {
          FP.onHello(null);   // @req WEB-28: a firmware from before the gate answers nothing the gate accepts
        } else if (msg.msg === 'unknown command' && /^fingerprint/.test(msg.cmd || '')) {
          FP.unsupported();   // @req WEB-25: a probe from before the fingerprint command
        } else if (msg.msg === 'unknown command' && (!msg.cmd || /^proof/.test(msg.cmd))) {
          FP.proofUnsupported();   // a panel from before HW-39 (its door names no command)
        } else if (msg.msg === 'not one of the options' && msg.got === 'hello') {
          S.said = S.said || 'busy';   // a probe stopped on a question is there, and does not answer hello
        } else if (msg.msg === 'not one of the options' && msg.got === SYNC) {
          // A probe from before the handshake ate the one safe line: asking again only repeats this.
          clearInterval(S.tsync);
          S.probeGone = true;
          banner('warn', '<strong>' + esc(FP.say('page.probe.older.head')) + '</strong> ' + esc(FP.say('page.probe.older.text')));
        } else if (msg.msg === 'not one of the options' && S.syncs < 8) {
          // Somebody typed something that is not an option. The question is
          // still open and the probe will repeat it on request, so it is not
          // lost - which is worth saying, because it used to be.
          banner('warn', '<strong>' + esc(FP.say(msg.got ? 'page.probe.option' : 'page.probe.option.unnamed', {got: msg.got})) + '</strong> ' + esc(FP.say('page.probe.option.text')));
          sync();
        }
        break;
    }

    if (msg.t === 'ask') {
      if (S.dropAsk) { raw(line); return; }   // the repeat of the run being reset
      if (msg.id) S.asking = msg.id;   // open from the moment it is asked, not from the next handshake
      debugView.ask(msg);
      raw(line);
      return;
    }
    if (msg.t === 'answer') { debugView.clearAsk(); S.asking = null; }
    raw(line);
  }

  // Where the probe says it is. This is the only thing the page trusts about
  // a session it did not watch from the beginning.
  function onState(msg) {
    S.sawState = true;
    S.dropAsk = false;
    clearInterval(S.tsync);
    clearTimeout(S.t2);
    S.asking = msg.asking || null;

    if (S.asking) {
      probeRunning(true);
      // A run this page did not start is never joined (DEC-158): reset the probe once; a question that follows the reset is the new run's.
      if (!S.detected && !S.restarted) {
        S.restarted = S.dropAsk = true;
        rerun();
      }
      return;
    }
    if (msg.phase === 'running') {
      // Busy, but not waiting on anybody. A run this page started has no session yet: begin it, as an idle probe's state would.
      probeRunning(true);
      if (!S.detected && !S.fpHold && !S.helloWait && FP.identifying()) {
        S.detected = S.fpHold = true;
        if (FP.begin()) { prog(8, FP.say('page.fp.reading')); return; }
        S.fpHold = false;
      }
      prog(20, FP.say('page.probe.working'));
      return;
    }
    if (S.testing && !msg.safe_mode) {   // @req WEB-24: a chosen board's install is tested on the probe now
      const job = S.testing;
      S.testing = null;
      prog(20, FP.say('page.testing'));
      FP.testBoard(job);
      return;
    }
    // @req WEB-25: the probe runs only the steps the setup service orders (detection); it is never sent `run`.
    if (S.fpHold || S.helloWait) { if (S.fpHold) probeRunning(true); return; }   // between two steps of a session the probe is still the run's
    if (msg.safe_mode) {
      probeRunning(false);
      banner('warn', '<strong>' + esc(FP.say('page.safe.head')) + '</strong> ' + esc(FP.say('page.safe.text')));
      return;
    }
    if (!S.detected) {
      S.detected = S.fpHold = true;
      if (FP.begin()) { probeRunning(true); prog(8, FP.say('page.fp.reading')); return; }
      S.fpHold = false;
    }
    probeRunning(false);
    prog(100, FP.say('page.probe.idle'));
    banner('', '<strong>' + esc(FP.say('page.probe.on.head')) + '</strong> ' + esc(FP.say('page.probe.on.text')));
  }

  // --- one board's state ends with that board (WEB-115) ------------------------------------------------------
  // A field left standing here is written to the next board: `handoverSent` alone replayed the last board's start and settings on it.
  function forgetBoard() {
    clearTimeout(S.tstore);
    Object.assign(S, {pending: null, bootArgs: null, bootPanel: false, handoverSent: false, setupSends: 0, handoverRetries: 0,
                      settled: null, oneGo: false, sending: false, shareSent: false, kept: false});
    clearTimeout(S.tp); clearInterval(S.tid);
    forgetPanel();
    FP.forgetVerdict();
  }
  // Nothing on this port has been read: no address, chip, write or passed test of an earlier board counts for it.
  function unknownBoard() {
    S.hardware = ++S.boards;
    forgetBoard();
    sayOutcome('');
    FP.forgetPass();
    WIFI.reset();   // this board's network was never asked for
    S.wroteBoard = S.boardLeft = S.addressAsked = false;
    S.mac = S.chipRead = null;
  }
  // @req WEB-37 - the number of the board on the port: a board whose address was read before is that one again, and what was noted under the
  // number it had until its address was read is about it too. An unread address on a board that never left the port changes nothing.
  function numberBoard(address) {
    const known = S.boardsByAddress.get(address), had = S.hardware;
    if (known && S.sameBoard && known !== boardNumber()) S.sameAs.set(had, known);
    if (known) S.hardware = known; else if (!S.sameBoard && (address || S.boardLeft)) S.hardware = ++S.boards;
    if (address) S.boardsByAddress.set(address, boardNumber());
  }
  function boardNumber(number = S.hardware) {
    let is = number;
    while (S.sameAs.has(is)) is = S.sameAs.get(is);
    return is;
  }
  // The address the ROM loader read is the one identity a board has here; an unread one equals no other, itself included.
  function boardNamed(address) {
    const firstAsked = !S.addressAsked && !S.boardLeft;   // no loader asked before and the board never left the port: what the probe learnt is this board's
    S.sameBoard = !!address && (address === S.mac || firstAsked);
    numberBoard(address);
    if (!S.sameBoard) {
      if (address && S.mac) S.wroteBoard = false;
      if (address || S.boardLeft) sayOutcome('');   // a board that never left and tells no address is still the one just tested
      forgetBoard();
      FP.forgetPass();
      WIFI.reset();
    }
    Object.assign(S, {mac: address, addressAsked: true, boardLeft: false});
  }

  // The board left the port with settings still owed to it: its address is read again before anything is sent, and another board starts from nothing.
  async function readAgain() {
    const chosen = port;
    clearTimeout(S.tp); clearInterval(S.tid); clearTimeout(S.tstore);
    S.sending = false;
    setBusy('preparing', chosen);
    prog(50, FP.say('page.read.again'));
    await release();
    const known = !!S.mac, address = window.esptool ? await boardAddress({esptool: window.esptool, port: chosen, progress: writing, ...flashClock}) : null;
    setBusy(null);
    boardNamed(address);
    if (S.sameBoard) { S.handoverSent = S.bootPanel; handoverToPanel(); return; }
    await openWhenFree(20000);
    whichBoard(address && known ? '<strong>' + esc(FP.say('page.other.unnamed')) + '</strong> ' + esc(FP.say('page.other.text')) : esc(FP.say('page.unplugged.unread')));
  }

  // --- choosing the port, and each way that goes wrong: one card apiece (WEB-35) -----------------------------
  // The port the person chooses, or null once the card says why there is none; `retry` is what "try again" runs.
  // `reusedPort` is the one granted earlier that the last call handed back without the chooser; `why` says it could not be opened.
  let reusedPort = null;
  async function choosePort(retry, why) {
    if (busyReason()) return null;
    if (!CAN_SERIAL) { browserCard(); return null; }
    reusedPort = why ? null : await grantedPort(port || installPort);
    if (!reusedPort) banner('', (why ? '<strong>' + esc(FP.say('page.port.reuse', {why})) + '</strong> ' : '') +
      '<strong>' + esc(FP.say('page.port.choose')) + '</strong> ' + esc(FP.say('page.port.choose.hint')));
    try {
      if (port) await release();
      // A port the person picks afresh may hold another board: what this page read or wrote belongs to the old one.
      if (!reusedPort) unknownBoard();
      const chosen = reusedPort || await navigator.serial.requestPort();
      rememberSig(chosen);
      banner('');
      return chosen;
    } catch (error) {
      if (error && error.name === 'SecurityError') {
        banner('warn', '<strong>' + esc(FP.say('page.port.denied.head')) + '</strong> ' + esc(FP.say('page.port.denied.text')));
        return null;
      }
      banner('warn', '<strong>' + esc(FP.say('page.port.none.head')) + '</strong> ' + esc(FP.say('page.port.none.text')) +
        '<p><button class="btn" id="portAgain">' + esc(FP.say('page.port.again')) + '</button> <button class="btn ghost" id="portEmpty">' + esc(FP.say('page.port.empty')) + '</button></p>');
      $('portAgain').onclick = retry;
      $('portEmpty').onclick = () => plugIn(retry);
      return null;
    }
  }
  function plugIn(retry) {
    banner('', '<strong>' + esc(FP.say('page.plug.head')) + '</strong> ' + esc(FP.say('page.plug.text')) +
      '<p><button class="btn" id="pluggedIn">' + esc(FP.say('page.plug.done')) + '</button></p>');
    $('pluggedIn').onclick = retry;
  }
  function portBusy(retry) {
    banner('warn', '<strong>' + esc(FP.say('page.busy.head')) + '</strong> ' + esc(FP.say('page.busy.text')) +
      '<p><button class="btn" id="busyAgain">' + esc(FP.say('flash.again')) + '</button></p>');
    $('busyAgain').onclick = retry;
  }
  // Every wait for a board ends here: try again, or take another port; a board plugged in meanwhile runs `retry` by itself.
  function stuckCard(title, retry) {
    probeRunning(false);
    banner('warn', '<strong>' + esc(title) + '</strong><p><button class="btn" id="stuckAgain">' + esc(FP.say('flash.again')) + '</button> ' +
      '<button class="btn ghost" id="stuckOther">' + esc(FP.say('flash.another')) + '</button></p>');
    S.onBoardBack = retry;
    $('stuckAgain').onclick = retry;
    $('stuckOther').onclick = async () => {
      try { const chosen = await navigator.serial.requestPort(); rememberSig(chosen); installPort = chosen; } catch (error) { return; }
      retry();
    };
  }
  // The port could not be taken back: busy when one is listed and will not open, else the board is not on the cable.
  const portTrouble = retry => (claimSawPort ? portBusy(retry) : stuckCard(FP.say('page.unplug'), retry));
  const flasherMissing = () => banner('warn', '<strong>' + esc(FP.say('page.flasher.missing.head')) + '</strong> ' + esc(FP.say('page.flasher.missing.text')));

  // @req WEB-39 @req WEB-109 - what the page may say about its own write: "nothing was written" only where the page knows it wrote
  // nothing. A page that denies a write it made sends the person to pull the cable off a board that is already half written.
  // `S.wroteBoard` is this session's write of the board on this port; it is cleared when another port takes over (SEC-24's reset).
  const wroteNothing = () => FP.say(S.wroteBoard ? 'page.written.part' : 'page.written.none');

  // @req WEB-109 - the one place the ROM loader's read of the silicon enters the page. Every other source is weaker: a firmware's
  // word about its own chip may not overrule it, and a write that ended early must not drop it by assigning its own empty field.
  function chipWasRead(chip) {
    if (chip) S.chipRead = chip;
    S.chip = S.chipRead || S.chip;
    drawDetails();
  }


  // A ROM-loader session that failed: another holder, a chip that stays silent (BOOT first, then said), or the write.
  function romFailed(error, retry, second, board) {   // `board`: the one being installed; none in a detection
    const touched = error && error.boardTouched;
    if (touched) S.wroteBoard = true;   // @req WEB-109 - the next card may not say nothing was written
    if (touched && !error.stopped) FP.help(board || null);   // @req WEB-37 - a write that had begun and failed offers help
    const why = String((error && error.message) || error);
    const label = FP.say(error && error.slower ? 'flash.again.slow' : 'flash.again');   // the next start is at 115200 baud (WEB-39)
    const again = () => { $('banner').innerHTML += '<p><button class="btn" id="writeAgain">' + esc(label) + '</button></p>'; $('writeAgain').onclick = () => retry(true); };
    const detail = why.replace(new RegExp('[.\\s]+$'), '');
    const lostPort = error && ((error.boardTouched && ['NetworkError', 'InvalidStateError'].includes(error.name)) || new RegExp('device has been lost', 'i').test(why));
    const silentChip = new RegExp('failed to connect', 'i').test(why);   // 'Unable to verify flash chip connection' is a chip that answered
    if (error && error.download) { banner('warn', '<strong>' + esc(why) + '</strong>'); again(); return; }   // nothing was written
    if (error && error.stopped) { banner('', '<strong>' + esc(FP.say('flash.cancelled')) + '</strong>'); return; }
    const hiddenToo = error && error.tabHidden ? ' ' + esc(FP.say('flash.tabhidden')) + '.' : '';   // @req WEB-110 - a second fact, never instead of the first
    if (error && error.timedOut) { banner('warn', '<strong>' + esc(FP.say('flash.timeout.' + error.timedOut, {seconds: error.seconds})) + '</strong>' + hiddenToo); again(); return; }
    if (lostPort) { banner('warn', esc(FP.say(error.boardTouched ? 'flash.lost.writing' : 'flash.lost', {again: label})) + hiddenToo); again(); return; }
    if ((error && ['NetworkError', 'InvalidStateError'].includes(error.name)) || new RegExp('open', 'i').test(why)) { portBusy(() => retry()); return; }
    if (error && error.unidentified) {   // the chip answered: BOOT is not the cure, a cold download entry is
      banner('warn', '<strong>' + esc(FP.say('page.chip.unknown.head')) + '</strong> ' + esc(wroteNothing()) + ' ' + esc(FP.say('page.chip.unknown.text', {again: label})));
      again(); return;
    }
    if (silentChip && !second) {
      banner('', '<strong>' + esc(FP.say('page.boot.head')) + '</strong>' +
        '<p><button class="btn" id="bootDone">' + esc(FP.say('page.boot.done')) + '</button> <button class="btn ghost" id="noBoot">' + esc(FP.say('page.boot.none')) + '</button></p>');
      $('bootDone').onclick = () => retry(true);
      $('noBoot').onclick = () => {
        banner('', '<strong>' + esc(FP.say('page.boot.unplug')) + '</strong><p><button class="btn" id="bootDone">' + esc(FP.say('page.boot.done')) + '</button></p>');
        $('bootDone').onclick = () => retry(true);   // the banner drew a new button: the first one's handler went with it
      };
      return;
    }
    // @req WEB-110 - the library's "serial noise" is its throttled poll giving up, not the cable: say what the page knows.
    const gaveUp = new RegExp('serial data stream stopped|timed out|no serial data', 'i').test(why);
    const hiddenDetail = gaveUp ? FP.say('flash.tabhidden') : detail + '. ' + FP.say('flash.tabhidden');
    const cardParams = {detail: error && error.tabHidden ? hiddenDetail : detail, again: label, percent: S.lastPct || 0};
    banner('warn', silentChip
      ? '<strong>' + esc(FP.say('page.chip.silent.head')) + '</strong> ' + esc(FP.say('page.chip.silent.text'))
      : esc(FP.say(error && error.noBlockConfirmed ? 'flash.firstblock' : 'flash.stopped', {...cardParams,
          next: FP.say(error && error.boardTouched ? 'flash.incomplete' : 'flash.keepcable')})));
    again();
  }

  // @req HW-71 - the library's "not supported" says nothing about what to do next.
  const notBuiltFor = (chip, panel) => FP.say(panel ? 'page.nobuild.panel' : 'page.nobuild.probe',
    {chip: chip || FP.say('page.chip.some'), families: (panel ? D.panelFamilies : D.probeFamilies).join(', ') || FP.say('page.chip.none')});
  const serviceWhy = () => (service.whyKey ? FP.say(service.whyKey, {seconds: service.seconds}) : service.why);
  serviceNote = () => '<strong>' + esc(FP.say('page.service.note.head')) + '</strong> ' +
    esc(FP.say(service.failures === 1 ? 'page.service.note.one' : 'page.service.note.many', {why: serviceWhy(), failures: service.failures})) +
    ' <button class="mini" id="serviceRetry">' + esc(FP.say('flash.again')) + '</button>';
  // @req WEB-102 - the board's own text from the port's opening until detection has heard enough; the evidence report takes it once.
  const EVIDENCE_LISTEN_MS = 10000, EVIDENCE_FRESH_MS = 120000;
  const bootText = {lines: [], opened: 0, closed: 0, seconds: 0, listening: false, speaksProbe: false};
  const sharingOff = () => !!($('shareOff') && $('shareOff').checked);
  async function uploadEvidence(api, report) {
    for (let attempt = 0; attempt < 2; attempt++) {
      try {
        const res = await within(fetch(api + '/v1/evidence-reports', {method: 'POST', credentials: 'omit', mode: 'cors',
          headers: {'content-type': 'application/json'}, body: JSON.stringify(report)}), 'service');
        if (res.ok) return '';
        if (res.status !== 429 && res.status < 500) return 'not uploaded: the service refused it, ' + res.status;
      } catch (unreachable) { /* once more, then the line says so */ }
      await sleep(3000);
    }
    return 'not uploaded: the service did not answer';
  }
  const evidenceKeeper = {
    version: (D.fp && D.fp.page) || 'local',
    serial: () => (bootText.seconds && Date.now() - bootText.closed < EVIDENCE_FRESH_MS ? {lines: bootText.lines, seconds: bootText.seconds} : null),   // another board's text goes stale
    secrets: () => [typedPassword()],
    uuid: () => hexOf(window.crypto.getRandomValues(new Uint8Array(16))),
    mac: () => S.mac,
    // @req SEC-24 - no firmware prints a MAC, so this ROM-loader read is the page's only one; only its last three bytes leave.
    sawMac: mac => { boardNamed(mac || null); drawDetails(); },
    // The chip the loader named, kept the moment it names it: a report written before the write said "chip unknown" for a
    // fact its own log line already carried, and a run that stops before the write never reached the later assignments.
    sawChip: chip => chipWasRead(chip),
    boards: () => firstBoards().map(board => board.id),
    keep(report, line) {
      bootText.lines = [];
      bootText.seconds = 0;
      const api = D.fp && D.fp.api;
      S.evidenceLine = line + (!api ? ' (not uploaded: no service)' : sharingOff() ? ' (not uploaded: sharing is switched off)' : '');
      drawDetails();
      if (!api || sharingOff()) return;
      uploadEvidence(api, report).then(note => { if (note) { S.evidenceLine = line + ' (' + note + ')'; drawDetails(); } });
    }};
  // @req WEB-110 - a browser throttles a hidden tab's timers, so time spent hidden is not time this page could use: the
  // board's deadlines are measured in the time the tab was shown, and `shown()` is how a broken read waits for it to return.
  const tab = {shownMs: 0, since: Date.now(), hidden: false, waiting: []};
  const tabShownMs = () => tab.shownMs + (tab.hidden ? 0 : Date.now() - tab.since);
  const tabComesBack = () => (tab.hidden ? new Promise(resolve => tab.waiting.push(resolve)) : Promise.resolve());
  document.addEventListener('visibilitychange', () => {
    if (tab.hidden === (document.visibilityState === 'hidden')) return;   // a change that is no change counts no time twice
    tab.hidden = !tab.hidden;
    if (tab.hidden) { tab.shownMs += Date.now() - tab.since; return; }
    tab.since = Date.now();
    if (awake.wanted) keepAwake(true);
    for (const waiter of tab.waiting.splice(0)) waiter();
  });
  const flashClock = {say: (key, params) => FP.say(key, params), now: () => Date.now(), store: localStorage, visibleMs: tabShownMs, shown: tabComesBack,
                      every: (action, ms) => { const timer = setInterval(action, ms); return () => clearInterval(timer); },
                      wait: ms => new Promise(resolve => setTimeout(resolve, ms)), busy: kind => showBusy(kind), offerStop, restarting, log: romLog, evidence: evidenceKeeper,
                      crypto: window.crypto};
  // @req WEB-75 - a manifest and a firmware part are whole downloads with a deadline; a part's bytes are read inside it.
  const fileJson = path => within(fetch(path).then(response => response.json()), 'file');
  const partFetch = path => within(fetch(path).then(async response => (response.ok ? {ok: true, status: response.status, headers: response.headers, arrayBuffer: (bytes => async () => bytes)(await response.arrayBuffer())} : response)), 'part');
  const prefetched = makePrefetch({fetch: partFetch, ...flashClock});
  // @req WEB-82 - a wait on the board names what it awaits, shows what is left of its bound and offers one exit, Stop.
  function offerStop(step, milliseconds, abort) {
    $('progStop').hidden = $('progHelp').hidden = !step;
    $('progStop').onclick = step ? abort : null;
    drawView();
    if (!step) { timeLeft(0); return; }
    $('progStop').textContent = FP.say('flash.stop');
    $('progHelp').textContent = FP.say('flash.help.' + step);
    timeLeft(milliseconds / 1000);
  }
  // @req WEB-82 @req WEB-93 - the Details: the run's report as text, drawn when it changed and never over a selection held in it.
  const reportManifests = () => { const rec = S.card || S.pending; return [S.dev ? 'first-dev-manifest.json' : 'first-manifest.json'].concat('probe-manifest.json', rec ? manifestOf(rec) : []); };
  // @req WEB-94 - Dev lays its dev panel beside the probe; a chip and flash with no dev build gets the release one, and the card says so.
  async function firstManifest() {
    const release = await fileJson('first-manifest.json');
    if (!S.dev || !D.panelDev) return release;
    const dev = await fileJson('first-dev-manifest.json').catch(() => ({builds: []}));
    const served = new Set(dev.builds.map(build => build.chipFamily + ' ' + build.flash));
    return {builds: dev.builds.concat(release.builds.filter(build => !served.has(build.chipFamily + ' ' + build.flash)))};
  }
  // @req WEB-57 - the one write carries the ticked boxes and no credential: the network is asked after the glass and sent over the cable.
  function firstNvs() {
    const rows = [].concat(NVS.share(shareOff()), NVS.fp(skipFp()));
    return rows.length ? build => NVS.image(rows, build.nvs.size) : null;
  }
  // A session that stopped before writeChosen wrote nothing: it has not written this board, and it stored no Wi-Fi. Recording
  // either anyway made the page claim an image and a network on a board it never touched.
  function firstWritten(result) {
    if (result.touched) S.wroteBoard = true;   // as above: the page wrote this board, which is what says the record is for it
  }
  const currentReport = () => FP.detailsReport({manifests: reportManifests(), channel: S.dev ? 'dev' : 'production', chip: S.chip, mac: S.mac, log: trail,
                                      evidence: S.evidenceLine, secrets: [typedPassword()]});
  // @req WEB-37 - what stands above the log of a help request: the same facts without their last lines, and the board's whole hardware id.
  function visitFacts() {
    return FP.detailsReport({manifests: reportManifests(), channel: S.dev ? 'dev' : 'production', chip: S.chip, mac: S.mac, log: null, evidence: S.evidenceLine, secrets: [typedPassword()]}) +
      '\nhardware id ' + (S.mac || 'not read') + '\nchosen board ' + ((S.pending || S.card || {}).board_id || 'none') + '\nbrowser ' + navigator.userAgent + '\n';
  }
  const heldIn = node => { const selection = window.getSelection(); return !selection.isCollapsed && node.contains(selection.anchorNode); };
  function drawDetails(force) {
    $('flashDetails').hidden = false;
    put($('flashDetailsHead'), FP.say('flash.log.head'));
    put($('flashDetailsNote'), FP.say('details.note'));
    if (heldIn($('flashLog')) && !force) { S.detailsLate = true; return; }
    S.detailsLate = false;
    const text = currentReport();
    put($('flashLog'), text);
    put($('flashLogCopy'), FP.say(S.copiedText === text ? 'flash.log.copied' : 'flash.log.copy'));
  }
  function romLog(line) {
    raw('[rom] ' + line);
    drawDetails();
  }
  document.addEventListener('selectionchange', () => { if (S.detailsLate && !heldIn($('flashLog'))) drawDetails(); });
  $('flashDetails').addEventListener('toggle', () => { if ($('flashDetails').open) drawDetails(); });
  $('flashLogCopy').onclick = () => {
    drawDetails(true);
    const text = $('flashLog').textContent;
    const copied = () => { S.copiedText = text; put($('flashLogCopy'), FP.say('flash.log.copied')); };
    const failed = () => {   // the same text, selected where it can be copied by hand
      $('flashDetails').open = true;
      put($('flashLogCopy'), FP.say('flash.log.select'));
      window.getSelection().selectAllChildren($('flashLog'));
    };
    Promise.resolve().then(() => navigator.clipboard.writeText(text)).then(copied, failed);
  };
  const writing = (pct, msg) => { if (S.interrupted) return; S.lastPct = pct; prog(pct, msg); if (S.busy === 'writing') $('progPct').textContent = Math.round(pct) + '%'; };
  // What a write measured and wrote stays on its card, under the progress line that moves on.
  function said(id, text) { prog(100, text); $(id).textContent = text; $(id).hidden = false; }

  // @req WEB-39 - the one question before an erase or a write: what the ROM loader read, what happens to the board and its settings.
  // `run` is what the owner confirmed in this run (port and chip); a retry after a failure keeps it, a new press starts empty.
  let run = {};
  let whyFlashed = '';   // (or a function of `combined`) one line on the question when detection flashes a board that did not answer as a probe
  // DEC-145: the press on a named board is the answer when the chip and the flash class match and the button announced this fate of the settings.
  let announcedKeeps = null;
  // @req WEB-79 - a copy of the whole flash, read before the install and offered as a download; the board is only read.
  async function backupFlash({chip, flash, backup}) {
    const parts = await backup((done, total) => { $('flashBackupState').textContent = FP.say('flash.backup.reading', {done, total}); });
    const name = 'flash-backup-' + chip.toLowerCase().replace(/[^a-z0-9]+/g, '') + '-' + flash.mb + 'mb.bin';
    $('flashBackupState').innerHTML = esc(FP.say('flash.backup.done')) + ' <a id="flashBackupLink" href="' + esc(URL.createObjectURL(new Blob(parts))) +
      '" download="' + esc(name) + '">' + esc(FP.say('flash.backup.save', {name})) + '</a>';
    $('flashBackupLink').click();
  }
  function confirmBoard(picked) {
    const {chip, flash, settings, matched, needMb, combined, foreign, backup, backupMinutes} = picked;
    const size = flash.mb ? FP.say('flash.size', {mb: flash.mb}) : FP.say('flash.size.unknown'), why = typeof whyFlashed === 'function' ? whyFlashed(combined) : whyFlashed;
    whyFlashed = '';
    if (!foreign && matched && announcedKeeps === (settings === 'kept')) { prog(3, FP.say('flash.found', {chip, flash: size})); return true; }
    const smaller = flash.mb && needMb && flash.mb < needMb;
    banner('', '<strong>' + esc(FP.say('flash.confirm', {chip, flash: size})) + '</strong><p class="hint">' + esc(FP.say('flash.settings.' + settings)) +
      '</p>' + (foreign ? '<p class="hint warn" id="flashForeign">' + esc(FP.say('flash.foreign')) + '</p>' : '') +
      (backup ? '<p class="hint">' + esc(FP.say('flash.backup.offer', {mb: flash.mb, minutes: backupMinutes})) + ' <button class="mini" id="flashBackup">' + esc(FP.say('flash.backup')) +
        '</button> <span id="flashBackupState"></span></p>' : '') + (smaller ? '<p class="hint">' + esc(FP.say('flash.smaller', {mb: needMb})) + '</p>' : '') + (why ? '<p class="hint">' + esc(why) + '</p>' : '') +
      '<p><button class="btn" id="flashUse">' + esc(FP.say(smaller ? 'flash.anyway' : 'flash.use')) + '</button> <button class="btn ghost" id="flashNot">' +
      esc(FP.say('flash.not')) + '</button></p>');
    if (backup) {
      $('flashBackup').onclick = async () => {
        $('flashBackup').disabled = $('flashUse').disabled = true;
        try { await backupFlash(picked); } catch (error) { $('flashBackupState').textContent = FP.say('flash.backup.failed', {why: (error && error.message) || String(error)}); }
        $('flashUse').disabled = false;
      };
    }
    return new Promise(resolve => {
      for (const [id, answer] of [['flashUse', true], ['flashNot', false]]) {
        $(id).onclick = () => { $('flashUse').disabled = $('flashNot').disabled = true; banner(''); resolve(answer); };
      }
    });
  }
  function declined(again) {
    banner('warn', '<strong>' + esc(FP.say('flash.declined')) + '</strong><p><button class="btn" id="declinedAgain">' + esc(FP.say('flash.another')) + '</button></p>');
    $('declinedAgain').onclick = again;
  }

  // @req WEB-39 - detection's flash: the probe, and the panel beside it where the measured flash has a layout for both.
  const flashFirst = (chosen, second) => exclusive(flashProbe, chosen, second);
  async function flashProbe(chosen, second) {
    if (busyReason() || devRefusal()) return;
    if (!window.esptool) { flasherMissing(); return; }
    if (second) chosen = await choosePort(() => flashFirst(chosen, true));   // the cable may have been replugged since
    if (!chosen) return;
    announcedKeeps = null;
    if (!second) run = {};
    else S.flashFailed = null;
    setBusy('preparing', chosen);
    setPhase('flashProbe');
    try {
      const manifests = {probe: await fileJson('probe-manifest.json'), first: await firstManifest()};
      const result = await firstFlash({esptool: window.esptool, port: chosen, manifests, erase: !!($('probeErase') && $('probeErase').checked), nvs: firstNvs(),
        run, prefetch: prefetched, confirm: confirmBoard, fetch: partFetch, progress: writing, ...flashClock});
      firstWritten(result);
      chipWasRead(result.chip);
      S.panelBeside = !!result.combined;
      S.beside = result.combined && result.build ? {directory: panelDirectory(result.build), chip: result.chip, mb: result.flash.mb, psram: result.psram, revision: (result.build.revisions || [])[0]} : null;
      if (result.declined) { declined(() => startDetection()); return; }
      if (!result.build) { banner('warn', esc(notBuiltFor(result.chip, false))); return; }
      said('flashSaid', firstFlashSaid(result, flashClock.say));
      installPort = chosen;
      handoverToProbe();
    } catch (error) {
      S.flashFailed = error.stopped ? null : error;
      romFailed(error, again => flashFirst(chosen, again), second);
    } finally { setBusy(null); }
  }

  // @req WEB-35 - a restart finds a probe that answers hello: the person decides, and nothing is written before the answer. True keeps the probe.
  function keepProbe(hello) {
    const card = FP.probeCard(hello);
    banner('', card.html);
    $(card.primary).focus();
    return new Promise(resolve => {
      for (const [id, keep] of [['probeContinue', true], ['probeFlash', false]]) {
        $(id).onclick = () => { $('probeContinue').disabled = $('probeFlash').disabled = true; banner(''); resolve(keep); };
      }
    });
  }

  // Start detection (WEB-35): a probe on the board answers `hello` within HELLO_MS; only silence is flashed.
  // A restart, or a press on the port granted before a reload, asks first, so a probe that is already current is not written again.
  const HELLO_MS = 6000;
  let detectionRuns = 0;
  const startDetection = why => exclusive(detect, why);
  async function detect(why) {
    const refused = busyReason();
    if (refused) return refused;
    if (relinking || claiming) return FP.say('page.port.back');
    showCard('detect');
    S.detected = S.fpHold = S.restarted = false;   // a restart begins a new run: the last one's flags must not hold it back
    const chosen = await choosePort(() => startDetection(), why);
    if (!chosen) return;
    if (S.boardLeft) unknownBoard(); else forgetBoard();   // detection may keep a probe and never open the loader that would name the board
    if (chosen !== installPort) { S.panelBeside = false; S.beside = null; WIFI.reset(); }   // only a flash on this port shows the panel is beside the probe
    bootText.lines = [];
    bootText.seconds = 0;
    bootText.speaksProbe = false;
    bootText.opened = Date.now();
    bootText.listening = true;
    try { await attach(chosen); } catch (error) {
      bootText.listening = false;
      if (chosen === reusedPort) { await detect(String((error && error.message) || error)); return; }
      portBusy(() => startDetection());
      return;
    }
    installPort = chosen;
    S.said = S.hello = null;
    S.helloWait = true;   // an older probe's own boot report must not start detection on it meanwhile
    prog(2, FP.say('page.looking'));
    timeLeft(HELLO_MS / 1000);
    for (let waited = 0; waited < HELLO_MS && !S.said; waited += 100) {   // opening can reset the chip, silent 1.5 s: ask again
      if (waited % 500 === 0) write('hello', false);
      await sleep(100);
    }
    S.helloWait = false;
    // A board that talks and speaks no probe protocol is heard to the end of 10 s: a crash loop's own text is the evidence.
    const talksOnly = () => !S.said && !bootText.speaksProbe;
    while (talksOnly() && bootText.lines.length && Date.now() - bootText.opened < EVIDENCE_LISTEN_MS) await sleep(100);
    bootText.listening = false;
    bootText.closed = Date.now();
    bootText.seconds = !talksOnly() ? 0 : Math.round((Date.now() - bootText.opened) / 100) / 10;
    const restart = detectionRuns++ > 0 || chosen === reusedPort;
    if (S.said === 'probe' && restart) actionEnds();   // the person's answer may never come: nothing stays disabled for it
    // @req WEB-42 - only the served build is kept: the first press asks nothing and a restart offers the card
    if (S.said === 'probe' && (restart ? await keepProbe(S.hello) : FP.runsCurrentProbe(S.hello))) { await besideFromHello(S.hello); startRunWatch(); return; }
    if (S.said === 'busy') { await rerun(); return; }   // the probe is stopped on a question: restart it, never flash it
    await release();
    if (S.flashFailed) { romFailed(S.flashFailed, again => flashFirst(chosen, again), true); return; }   // a failed write is never rerun by a reset or a restart: the person presses its button (WEB-39)
    whyFlashed = S.said === 'probe' ? FP.probeUpdating(S.hello) : FP.say('probe.card.none');
    flashProbe(chosen);   // under this action's hold: its busy state is set before it first awaits, so the controls never free between the two
  }

  // @req WEB-105 - a probe this visit did not write names the panel beside it: a published first flash's panel is that image, so Apply, not Install.
  async function besideFromHello(hello) {
    if (S.beside || !hello || !hello.beside || !hello.beside.build) return;
    const manifests = await Promise.all(['first-manifest.json'].concat(D.panelDev ? ['first-dev-manifest.json'] : []).map(name => fileJson(name).catch(() => ({builds: []}))));
    const build = manifests.flatMap(manifest => manifest.builds || []).filter(candidate => candidate.panelBuild === hello.beside.build)
      .sort((smaller, larger) => larger.flash - smaller.flash)[0];   // one image serves several sizes: the largest is the one its board class names
    if (!build) return;
    S.panelBeside = true;
    S.beside = {directory: panelDirectory(build), chip: build.chipFamily, mb: build.flash, psram: (build.psram || [])[0] || null, revision: (build.revisions || [])[0]};
  }
  // The line a new install writes into NVS: the board's own (asked for now), detection's, or an import's.
  async function installLine(rec) {
    if (rec.preset && !rec.presetLine && rec.status === 'ready') {
      try { rec = Object.assign({}, rec, {presetLine: (await fetchSetup(rec.board_id)).setup}); }
      catch (error) { throw Object.assign(error, {service: true}); }
    }
    // @req HW-107 - the taps of a passed test correct the line's touch keys, so the line the probe passed is the one this
    // board is given: re-read from the board file it lost that correction, and every path that compared the two then
    // planned the pictures again for a board the person had already answered for.
    const tested = FP.passedLine(rec.board_id);
    if (tested && FP.passed(rec.board_id, rec.presetLine)) rec = Object.assign({}, rec, {presetLine: tested});
    return {rec, line: oneGoLine(rec)};
  }
  const oneGoLine = rec => (rec && (rec.presetLine || !rec.preset) ? setupLine(rec).replace(new RegExp('^setup '), '') : null);

  // @req WEB-24 @req WEB-39 - Install on this board. A board the probe can test gets the first-flash layout (WEB-39), the test, then `boot panel`
  // and its line; one it cannot test, and the panel write after a probe-only flash, is one session that measures the flash (and PSRAM where the
  // chip says), writes the largest image of the board's chip that fits, with this board's settings.
  // `tested`: the probe has passed this board, so the write is the panel's alone.
  // @req WEB-94 - the manifest of the channel the person picked; a board with no dev image has none to pick.
  const manifestOf = rec => (S.dev && rec.devManifest) || rec.manifest || 'panel-manifest.json';
  const installBoard = (...args) => exclusive(writeBoard, ...args);
  async function writeBoard(chosenRec, settings, chosen, second, tested) {
    const refused = busyReason() || devRefusal();
    if (refused) return refused;
    if (!window.esptool) { flasherMissing(); return; }
    if (second || !chosen) chosen = await choosePort(() => installBoard(chosenRec, settings, null, second, tested));
    if (!chosen || busyReason()) return;
    if (!second) { run = {}; forgetBoard(); sayOutcome(''); WIFI.reset(); }
    announcedKeeps = second ? null : !settings;   // a retry may be on another port: it asks as before
    S.testing = null;
    let otherBoard = false;
    setBusy('preparing', chosen);
    setPhase('flashPanel');
    try {
      const {rec, line} = await installLine(chosenRec);   // an update still hands the board its line afterwards
      const manifest = await fileJson(manifestOf(rec));
      const passed = !!settings && (tested || FP.proven(rec.board_id, rec.presetLine)), passedOn = S.mac;
      const plan = settings && !passed ? FP.testPlan(rec.chip, line && testLine(rec), D.probeFamilies) : null;
      if (plan && plan.lines) { await flashTested(rec, plan, manifest, chosen, second); return; }
      if (plan) whyFlashed = FP.say('test.none');
      const rows = settings ? (line ? NVS.panelcfg(line).concat(NVS.trial()) : []).concat(NVS.share(shareOff()), NVS.fp(skipFp())) : null;
      const result = await boardFlash({esptool: window.esptool, port: chosen, classes: manifest.classes, builds: manifest.builds, want: rec.chip,
        erase: !!settings, nvs: rows && (build => NVS.image(rows, build.nvs.size)), run, prefetch: prefetched, confirm: confirmBoard, fetch: partFetch, progress: writing,
        sameBoard: () => !passed || S.sameBoard || (tested && !S.mac && !passedOn), ...flashClock});
      if (result.otherBoard) { otherBoard = true; return; }
      if (result.touched) S.wroteBoard = true;   // this page put the image on the board now on the port, so the settings it holds are that board's
      chipWasRead(result.chip);
      if (result.declined) { declined(() => installBoard(chosenRec, settings, null, false, tested)); return; }
      if (result.wrong) { wrongChip(result.chip, rec); return; }
      if (result.layout) { layoutCard(chosenRec, result.layout); return; }
      if (!result.build) { banner('warn', '<strong>' + esc(wroteNothing()) + '</strong> ' + esc(result.why || notBuiltFor(result.chip, true))); return; }
      said('installSaid', boardFlashSaid(result, flashClock.say));
      S.pending = rec;
      S.oneGo = !!settings;
      installPort = chosen;
      handoverToPanel();
    } catch (error) {
      if (error && error.refused) refusedCard(error);
      else if (error && error.service) serviceCard(() => installBoard(chosenRec, settings, chosen, false, tested));
      else romFailed(error, again => installBoard(chosenRec, settings, chosen, again, tested), second, chosenRec.imported ? null : chosenRec.board_id);
    } finally {
      setBusy(null);
      if (otherBoard) await writeBoard(boardFileRecord(chosenRec), settings, chosen);
    }
  }
  // The passed test was another board's, and so were the touch corrections its taps wrote into the line: this one starts from its board file.
  const boardFileRecord = rec => (rec.preset && rec.status === 'ready' ? Object.assign({}, rec, {presetLine: null, mac: null}) : rec);
  // @req WEB-4 - an update the board's own partition table does not allow: the full install, whose consequence is stated beside its button.
  function layoutCard(rec, why) {
    banner('warn', '<strong>' + esc(FP.say('flash.layout.' + why)) + '</strong> ' + esc(FP.say('flash.layout.text')) + '<p>' + esc(FP.say('flash.install.hint')) +
      '</p><p><button class="btn" id="layoutCancel">' + esc(FP.say('flash.layout.cancel')) + '</button></p><p><button class="btn ghost" id="layoutInstall">' + esc(FP.say('flash.layout.install')) + '</button></p>');   // @req WEB-82: the erasing install is never the primary
    $('layoutInstall').onclick = () => installBoard(rec, true);
    $('layoutCancel').onclick = () => banner('');
  }
  // @req WEB-75 - a write cut short can only be run again; a detection opens its card, and its setup record goes on from this tab.
  function resumeCard(what) {
    const writing = WRITE_KINDS.includes(what);
    banner('warn', '<strong>' + esc(FP.say('resume.head')) + '</strong><p>' + esc(FP.say('resume.text', {what: FP.say(RESUME_WORD[what] || 'cards.probing')})) +
      (writing ? ' ' + esc(FP.say('resume.write')) : '') + '</p><p>' + (writing ? '' : '<button class="btn" id="resumeGo">' + esc(FP.say('resume.go')) + '</button> ') +
      '<button class="btn ghost" id="resumeOver">' + esc(FP.say('resume.over')) + '</button></p>');
    if (!writing) $('resumeGo').onclick = () => showDetect();
    $('resumeOver').onclick = () => banner('');
  }
  // The line the probe tests: the board's own, without the MAC and the box-ticked words the panel adds (fp=, share=).
  const testLine = rec => (rec.presetLine || setupBase(rec).replace(new RegExp('^setup '), '')).split(' ').filter(word => word && !word.startsWith('mac=')).concat(rec.borrowed ? ['borrow=1'] : []).join(' ');

  // @req WEB-24 - the first flash for a board the probe can test: the probe beside the board's own panel image; the probe runs next.
  async function flashTested(rec, plan, manifest, chosen, second) {
    const manifests = {first: await firstManifest(), probe: await fileJson('probe-manifest.json')};
    whyFlashed = combined => FP.say(combined ? 'test.first' : 'test.first.alone');
    const result = await firstFlash({esptool: window.esptool, port: chosen, manifests, board: manifest, want: rec.chip, erase: true, nvs: firstNvs(),
      run, prefetch: prefetched, confirm: confirmBoard, fetch: partFetch, progress: writing, ...flashClock});
    firstWritten(result);
    chipWasRead(result.chip);
    if (result.declined) { declined(() => installBoard(rec, true)); return; }
    if (result.wrong) { wrongChip(result.chip, rec); return; }
    if (!result.build) { banner('warn', '<strong>' + esc(wroteNothing()) + '</strong> ' + esc(result.why || notBuiltFor(result.chip, true))); return; }
    said('flashSaid', firstFlashSaid(result, flashClock.say));
    const line = testLine(rec);
    S.testing = {rec, board: rec.board_id, name: rec.name || rec.board_id, line, plan, combined: !!result.combined};
    S.detected = S.fpHold = true;   // the probe's idle state must not start detection
    installPort = chosen;
    handoverToProbe();
  }
  // The probe passed the board: `boot panel` where the panel is beside it, else the panel's own write, started at once (DEC-145).
  function testPassed(job) {
    showCard('board');   // a run card's style hides the setup step (#fpCheck), so its buttons could never be pressed
    afterProbeTest(Object.assign({}, job.rec, {preset: true, presetLine: job.line}), job.line, job.combined, job.going);
  }
  // @req WEB-116 - what the test came to stays under the cards that follow: the next step replaces the test's own card at once.
  // What was not proved stays until the glass has asked for it; a pass only while the panel is written or started.
  function sayOutcome(text, unproven) {
    $('outcomeSaid').textContent = text;
    $('outcomeSaid').hidden = !text;
    $('outcomeSaid').dataset.view = unproven ? 'work send check' : 'work';
    drawView();
  }
  const unprovenSaid = () => $('outcomeSaid').dataset.view === 'work' ? '' : $('outcomeSaid').textContent;
  // @req WEB-105 - where a picked and a detected board meet once the probe passed it: the same start, the same setup line, the same check.
  // `going` is the verdict's own words, so a run whose touch was skipped or failed is not announced as a board that passed.
  function afterProbeTest(rec, line, beside, going) {
    sayOutcome(FP.say(going || (beside ? 'test.passed' : 'test.passed.second')), !!going);
    if (beside) { bootPanel(rec, line); return; }
    installBoard(rec, true, null, true, true);   // the one confirmation covered this write: `run` is kept, and another port or chip asks
  }
  function wrongChip(found, rec) {
    banner('warn', '<strong>' + esc(FP.say('page.wrong.chip', {found, name: rec.name || rec.board_id, need: rec.chip})) + '</strong> ' +
      esc(wroteNothing()) + '<p><button class="btn" id="wrongDetect">' + esc(FP.say('page.detect.it')) + '</button></p>');
    $('wrongDetect').onclick = () => showDetect();
  }
  function serviceCard(retry) {
    banner('warn', '<strong>' + esc(FP.say('page.service.head')) + '</strong> ' + esc(FP.say('page.service.text', {why: serviceWhy()})) +
      '<p><button class="btn" id="serviceAgain">' + esc(FP.say('flash.again')) + '</button></p>');
    $('serviceAgain').onclick = retry;
  }

  async function handoverToProbe() {
    setPhase('handover');
    enter('work');
    banner('');
    prog(5, FP.say('page.port.back'));
    if (!(await openWhenFree(20000))) {
      prog(0, FP.say('page.port.lost'), true);
      portTrouble(() => handoverToProbe());
      return;
    }
    // Our own reset is the one whose effect can be checked; on an adapter known to reach nothing the instruction comes first.
    if (portIsDeaf()) {
      setPhase('probing');
      prog(5, FP.say('page.probe.written.reset'));
      askForTheButton(() => startRunWatch());
      return;
    }
    if (FP.identifying()) probeRunning(true);   // the reset starts the probe at once: the card must not offer Start detection meanwhile
    // The flasher's hard reset restarted a chip on its own USB; a second pulse would drop the port again.
    const pulse = !isEspressif(sigOf(port));
    if (pulse) await pulseReset(true);
    startRunWatch(pulse);
  }

  // Where the probe is, asked with the one line no open question can take as an answer; nothing is assumed from silence.
  function startRunWatch(justReset) {
    setPhase('probing');
    enter('work');
    S.lines = 0;
    S.sawState = false; S.asking = null; S.syncs = 0; S.probeGone = false;
    if (FP.identifying()) probeRunning(true);   // the person pressed Start detection: the probe is on its way up
    prog(5, FP.say('page.asking.where'));
    clearTimeout(S.t2); clearTimeout(S.tboot);
    if (justReset) watchForBoot(() => saySignalsReachNothing(() => startRunWatch()));
    S.syncRounds = 0;
    armSync(() => quietOrWaiting(() => startRunWatch(), 'page.board.silent'));
  }

  // The probe again, from its boot: take the port, restart the board; its idle state then starts detection again.
  async function rerun() {
    const refused = busyReason();
    if (refused) return refused;
    banner('');
    enter('work');
    S.detected = S.fpHold = false;
    setPhase('handover');
    prog(5, FP.say('page.port.back.again'));
    if (relinking) { await relinking; }     // one claim on the port at a time
    if (!port) {
      const ok = await openWhenFree(20000);
      if (!ok) {
        prog(0, FP.say('page.port.lost'), true);
        portTrouble(() => rerun());
        return;
      }
    }
    if (portIsDeaf()) {
      prog(5, FP.say('page.reset.again'));
      askForTheButton(() => startRunWatch());
      return;
    }
    prog(5, FP.say('page.restarting.run'));
    if (FP.identifying()) probeRunning(true);
    await pulseReset(true);
    startRunWatch(true);
  }

  // The line the panel application parses. Deliberately not JSON: the parser
  // is 40 lines of C on the other end, and a truncated object accepted as a
  // short one is how half a pin map gets written to a board.
  const skipFp = () => !!$('skipIdent').checked;
  // `fp=skipped` is the one wire word for "do not run the electrical fingerprint": HW-51 reads it as NVS fp/state. @req WEB-24
  const shareOff = () => !!$('shareOff').checked;   // @req WEB-30
  const setupLine = rec => setupBase(rec) + (skipFp() ? ' fp=skipped' : '') + (shareOff() ? ' share=0' : '');
  function setupBase(rec) {
    // A picked board's line comes whole from its board file (WEB-24).
    const mac = rec.mac ? 'mac=' + rec.mac + ' ' : '';
    if (rec.presetLine && !boardWordsOnly(rec.presetLine)) throw Object.assign(new Error(FP.say('page.line.foreign')), {refused: true});   // @req SEC-33 - a record saved before the check
    if (rec.presetLine) return 'setup ' + mac + rec.presetLine;
    const composed = window.BoardSetup.composeLine(probedFields(rec.config));
    if (!composed.ok) throw Object.assign(new Error(FP.say('page.line.refused', {why: composed.errors.join(' ')})), {refused: true});
    return 'setup ' + mac + composed.line;
  }
  const refusedCard = error => banner('warn', '<strong>' + esc(error.message) + '</strong>');
  // Each bus has its own roles in the `sig` slots; collapsing one into another wrote a pin's number into a slot the panel reads as another pin.
  const SIG_ROLES = {spi: ['sck', 'mosi', 'miso', 'cs', 'dc', 'rst', 'backlight'], i80: ['wr', 'rd', 'dc', 'cs', 'rst', 'backlight'],
    rgb: ['de', 'vsync', 'hsync', 'pclk', 'backlight'], qspi: ['sck', 'd0', 'd1', 'd2', 'd3', 'cs', 'rst', 'backlight'], dsi: ['rst', 'backlight']};
  // The probed record as the composer's fields; what it does not state stays out and the composer refuses what the bus requires.
  function probedFields(config) {
    const pins = config.pins || {}, panel = config.panel || {}, touch = config.touch || {}, timing = config.rgb;
    const parallel = config.bus === 'i80' || config.bus === 'rgb';
    const orMinusOne = value => (value === undefined || value === null) ? -1 : value;
    const spaceless = text => String(text === undefined || text === null ? '' : text).replace(/\s+/g, '_');
    const bit = on => on ? 1 : 0;
    const wiredPin = pin => (orMinusOne(pin) >= 0 ? pin : undefined);   // a placeholder -1 would read as a touch bus without its controller
    const slots = (SIG_ROLES[config.bus] || []).map(role => orMinusOne(pins[role]));
    while (slots.length < 7) slots.push(-1);
    return {id: spaceless(config.id), ctrl: spaceless(config.controller || 'unknown'), bus: config.bus, w: orMinusOne(config.width), h: orMinusOne(config.height),
      dw: orMinusOne(pins.data_width !== undefined ? pins.data_width : (parallel ? 16 : 0)), sig: slots,
      data: config.bus !== 'spi' && (pins.data || []).length ? pins.data.map(orMinusOne) : undefined,
      bl_low: bit(panel.bl_low), swap_xy: bit(panel.swap_xy), mirror_x: bit(panel.mirror_x), mirror_y: bit(panel.mirror_y),
      bgr: bit(panel.bgr), swap_bytes: bit(panel.swap_bytes), invert: bit(panel.invert),
      tsda: wiredPin(touch.sda), tscl: wiredPin(touch.scl), tctrl: touch.controller ? spaceless(touch.controller) : undefined,
      tcs: touch.bus === 'spi' ? orMinusOne(touch.cs) : undefined, tmiso: touch.bus === 'spi' ? orMinusOne(touch.miso) : undefined,   // @req HW-40
      dmm: panel.diagonal_mm > 0 ? Math.round(panel.diagonal_mm) : undefined,
      gap: panel.gap_x > 0 || panel.gap_y > 0 ? [orMinusOne(panel.gap_x), orMinusOne(panel.gap_y)] : undefined,
      // On an RGB bus the timing is the driver, not a setting of one: the numbers the run ended on have to travel.
      rgb: config.bus === 'rgb' && timing ? [timing.pclk_hz, timing.hpw, timing.hbp, timing.hfp, timing.vpw, timing.vbp, timing.vfp,
        bit(timing.hsync_idle_low) | bit(timing.vsync_idle_low) << 1 | bit(timing.de_idle_high) << 2 | bit(timing.pclk_neg) << 3].map(orMinusOne) : undefined,
      ispi: Array.isArray(pins.init_spi) && pins.init_spi.some(pin => pin >= 0) ? pins.init_spi : undefined,   // @req HW-31 @req HW-201: the init bus, -1 for a line on the expander
      pwr: config.power ? spaceless(config.power) : undefined};   // @req HW-83
  }

  // --- after the write: the panel says who it is, and its glass confirms (HW-73) --------------------------------
  async function handoverToPanel() {
    setPhase('handback');
    enter('work');
    banner('');
    prog(10, FP.say('page.port.back'));
    if (!(await openWhenFree(20000))) {
      prog(0, FP.say('page.port.lost'), true);
      portTrouble(() => handoverToPanel());
      return;
    }
    forgetPanel();
    if (portIsDeaf()) {
      prog(45, FP.say('page.image.written.reset'));
      askForTheButton(() => listenForPanel());
      return;
    }
    const pulse = !isEspressif(sigOf(port));   // native USB: the flasher's reset already ran it
    if (pulse) {
      prog(40, FP.say('page.restarting.written'));
      await pulseReset(true);
    }
    listenForPanel();
    // Checked as after the probe flash: a line written into a chip still in its ROM loader looks like a refusal.
    if (pulse) watchForBoot(() => saySignalsReachNothing(() => listenForPanel()));
  }

  // A panel that came up before the port did is asked `id` and `hello`; only `hello`'s answer names the firmware (`fwk`).
  // The wait ends on an answer, never on silence: a board with no settings answers every poll.
  const PANEL_WAIT_MS = 9000;
  function listenForPanel() {
    enter('work');
    S.probeGone = false;
    S.stopped = false;
    prog(50, FP.say('page.panel.waiting'));
    timeLeft(PANEL_WAIT_MS / 1000);
    clearTimeout(S.tp);
    S.tp = setTimeout(() => {
      dbg.event('timer', 'tpanel', panelAnswered() ? 'the panel answered' : 'nothing answered in 9 s');  // @dbg
      if (panelAnswered()) return;
      prog(50, FP.say('page.panel.silent'), true);
      renderSend(S.pending, WAITED_IN_SILENCE);
    }, PANEL_WAIT_MS);
    clearInterval(S.tid);
    let polls = 0;
    S.tid = setInterval(() => {
      if (panelAnswered() || !port || ++polls > 10) { clearInterval(S.tid); return; }
      write('id', false);
      write('hello', false);
    }, 3000);
  }
  // The panel said so itself: its announce or `needcfg` line, or a `hello` naming it. A MAC says nothing (SEC-24).
  const panelAnswered = () => !!S.panelHere || S.said === 'panel';

  const PAGE_LANG = pageLanguage();

  // A board on the port is forgotten: nothing it said before counts for the next wait.
  function forgetPanel() {
    S.panelHere = false;
    S.stopped = false;
    S.panelEcho = null;
    S.lastPanel = null;
    if (S.said === 'panel') S.said = S.hello = null;
  }

  // One port, one board: no line a firmware prints carries a MAC (SEC-24), so the open port names the board and the
  // page's own handover - probe written, test passed, `boot panel` - says it is the one it measured.
  // What the card shows of a board: redrawing it for the line repeated every five seconds closes More and wipes a Stop.
  const panelEcho = m => [m.cfg, m.chip, m.id, m.wifi, S.phase, !!S.sending, S.pending ? S.pending.board_id : ''].join(' ');

  function onPanelIdentity(m) {
    if (S.kept && m.cfg === 'none') unknownBoard();   // the board whose glass kept its settings holds them: this is another
    clearTimeout(S.tp);
    S.panelHere = true;
    WIFI.announced(m);
    if (S.stopped) return;   // the person pressed Stop: a board that goes on talking changes nothing
    const echo = panelEcho(m);
    if (echo === S.panelEcho) return;
    S.panelEcho = echo;
    if (shareOff() && !S.shareSent) { S.shareSent = true; write('screen share 0', false); }   // @req WEB-30
    // The check on the glass may be over, or the Wi-Fi asked, before the board first names itself after a write.
    if (S.oneGo && !S.settled && m.cfg === 'stored' && !S.sending && (S.wifiAsks || FP.glassKept())) nowSetUp();
    // A check that is over keeps its verdict: the board that comes back has nothing left to confirm.
    if (S.settled && m.cfg === 'stored' && !S.wifiAsks && FP.glassKept() && WIFI.phase() !== 'stored') { renderFleet(); return; }
    let rec = S.pending;
    // A board just written to announces cfg:"stored" as it restarts: offering its settings again here reads as an error after a success.
    if (S.settled && m.cfg === 'stored') {
      prog(100, FP.say('page.stored.restarted'));
      if (S.wifiAsks) { enter('wifi'); return; }   // the board came back while its network is asked: the question stands
      setPhase('complete');
      showResult('<div class="notice good"><strong>' + esc(FP.say('page.settings.on')) + '</strong></div>');
      renderFleet();
      FP.setupDone({trial: true});
      return;
    }
    // @req WEB-109 - a firmware's word about its own chip is the page's weakest source and may not overrule the ROM loader's read of the
    // silicon, which has already refused a board whose chip differs. Believing the self-report instead sent an M5Stack Tab5 back to
    // detection after its own write, on a name its panel image had no row for.
    if (S.pending && S.pending.preset && !S.pending.mac && !S.sending && S.pending.chip && !S.chipRead && chipNamed(m.chip) && m.chip !== S.pending.chip) {
      prog(60, FP.say('page.wrong.picked'), true);
      wrongChip(m.chip, S.pending);
      return;
    }
    // A record carries no MAC until one is known (WEB-24): the chip's own, read by the loader over the wire, since
    // no firmware prints one (SEC-24). The fleet list is keyed by it, so a record without one is not stored.
    if (S.pending && !S.pending.mac && !S.sending && S.mac) {
      rec = S.pending = Object.assign({}, S.pending, {mac: S.mac});
    }
    if (S.oneGo && m.cfg === 'stored' && !S.sending) {
      nowSetUp();
      prog(100, FP.say('page.flash.setup'));
      showResult('<p class="hint">' + esc(FP.say(m.wifi ? 'page.came.up.wifi' : 'page.came.up.nowifi')) + '</p>');
      setPhase('complete');
      FP.setupDone({trial: true});
      return;
    }
    if (RUN_CARDS.includes(cards.shown)) FP.stop();   // @req WEB-82 - the panel answered, so no probe run goes on: its card may not ask beside this one
    if (m.cfg === 'stored' && !S.sending) {
      prog(100, FP.say('page.already'));
      storedCard(rec, m);
      return;
    }
    if (!rec) {
      prog(60, FP.say('page.nothing.stored'), true);
      noSettingsCard();
      return;
    }
    // Here with no settings: the panel's own `needcfg` names a setup line as the next step, so the page says the same.
    if (m.cfg === 'none') prog(70, FP.say('page.panel.here'));
    if (m.cfg === 'none' && S.sending) return;   // its settings are on the way: the line it repeats meanwhile asks for nothing
    const ownSettings = !!S.mac && rec.mac === S.mac && (S.bootPanel || S.wroteBoard) && !S.boardLeft;   // @req WEB-115 - the board whose address was read, and that this page tested or wrote
    if (m.cfg === 'none' && ownSettings && !S.settled) { doSend(rec); return; }
    if (m.cfg === 'none' && rec.mac && S.mac && rec.mac !== S.mac) { whichBoard('<strong>' + esc(FP.say('page.other.unnamed')) + '</strong> ' + esc(FP.say('page.other.text'))); return; }   // the panel refuses a line with another address
    renderSend(rec, m);
  }

  // A panel without settings that this page knows nothing about: which board it is comes first, and the card holds both ways to say so.
  const noSettingsCard = () => whichBoard(esc(FP.say('page.nosettings')));
  function whichBoard(said) {
    $('sendBox').innerHTML = $('wifiStepHost').innerHTML = '';   // what stands there is an earlier board's
    banner('warn', said + '<p><button class="btn" id="nosettingsPick">' + esc(FP.say('notrec.choose')) + '</button> ' +
      '<button class="btn ghost" id="nosettingsDetect">' + esc(FP.say('page.detect.it')) + '</button></p>');
    $('nosettingsPick').onclick = () => { banner(''); showCard('select'); };
    $('nosettingsDetect').onclick = () => { banner(''); showDetect(); };
  }

  // The board holds its settings: it is listed, under the address the loader read, even where it never names itself again.
  function nowSetUp() {
    if (S.pending && !S.pending.mac && S.mac) S.pending = Object.assign({}, S.pending, {mac: S.mac});
    S.settled = true;
    keepRecord();
  }
  // @req WEB-115 - the browser's list names a board only once that board stored the settings.
  function keepRecord() { if (S.pending && S.pending.mac) { mem.put(S.pending); renderFleet(); } }

  // @req WEB-57 - settings the page did not just write are never kept or replaced silently: two buttons, nothing sent until one is pressed.
  function storedCard(rec, m) {
    banner('warn', '<strong>' + esc(FP.say('stored.head')) + '</strong> ' + esc(FP.say('stored.text', {id: m.id})) +
      '<p><button class="btn" id="storedUse">' + esc(FP.say('stored.use')) + '</button> ' +
      (rec ? '<button class="btn ghost" id="storedReplace">' + esc(FP.say('stored.replace', {board: rec.name || rec.board_id})) + '</button>' : '') + '</p>');
    $('storedUse').onclick = () => {
      banner('');
      S.settled = true;
      setPhase('complete');
      showResult('<div class="notice good">' + esc(FP.say('stored.using')) + '</div>');
      FP.setupDone();   // these settings are not new, so no panel asks to confirm them
    };
    if (rec) $('storedReplace').onclick = () => { banner(''); doSend(rec); };
  }

  // What the install came to, above the glass's verdict.
  function showResult(html, note) {
    $('fpCheck').dataset.state = 'active';
    $('sendNote').innerHTML = note || '';
    $('sendBox').innerHTML = html;
    enter('send');
    openSide();
  }

  // @req WEB-115 - a board's settings for a board the page could not tell by its address: they go on a press, and the card says why it asks.
  // `ident` is the panel's own line, `WAITED_IN_SILENCE` the wait that ended without one. Listening again helps only a
  // board that said nothing, so where it answered it waits inside More rather than beside the press that does help.
  const WAITED_IN_SILENCE = {};
  function renderSend(rec, ident) {
    if (!rec) { banner('warn', esc(FP.say('page.send.nothing'))); return; }
    if (FP.glassAsks() || S.wifiAsks) { FP.forgetVerdict(); WIFI.reset(); }   // its settings did not stand or it is silent: no old question may stand beside this offer
    const silent = ident === WAITED_IN_SILENCE, here = !silent && !!ident && ident.cfg === 'none', waited = silent || here;
    const listen = '<button class="btn ghost" id="listenAgain">' + esc(FP.say('page.send.listen')) + '</button>';
    const stop = '<button class="btn ghost" id="sendStop">' + esc(FP.say('page.send.stop')) + '</button>';
    try { debugView.preview(setupLine(rec)); } catch (error) { refusedCard(error); return; }   // the composer refused what the probe measured
    showResult(
      '<p><button class="btn" id="sendCfg">' + esc(FP.say('page.send.button', {name: rec.name || rec.board_id})) + '</button> ' +
      (silent ? listen + ' ' : '') +
      '<span id="sendMsg" class="hint"></span></p>' +
      (waited ? moreOptions(esc(FP.say('card.more')), (here ? listen + ' ' : '') + stop) : ''),
      silent ? '<div class="notice warn"><strong>' + esc(FP.say('page.send.unannounced.head')) + '</strong> ' + esc(FP.say('page.send.unannounced.text')) + '</div>'
      : here ? '<div class="notice"><strong>' + esc(FP.say('page.send.here.head')) + '</strong> ' + esc(FP.say(rec.mac && S.mac ? 'page.send.here.text' : 'page.send.here.unread')) + '</div>' : '');
    $('sendCfg').onclick = () => doSend(rec);
    if (waited) { $('listenAgain').onclick = () => { forgetPanel(); listenForPanel(); }; $('sendStop').onclick = stopWaiting; }
    drawView();
  }

  function doSend(rec) {
    if (!port) {
      $('sendMsg').textContent = FP.say('page.send.noport');
      return;
    }
    if (S.bootPanel && S.setupSends++ >= 3) {
      prog(80, FP.say('apply.stuck'), true);
      banner('warn', '<strong>' + esc(FP.say('apply.stuck')) + '</strong>');
      return;
    }
    S.handoverSent = !!S.bootPanel;
    if (!rec.mac && S.mac) rec = S.pending = Object.assign({}, rec, {mac: S.mac});   // so the panel can refuse a line for another board
    let sealed;
    try { sealed = sealSetup(setupLine(rec)); } catch (error) {   // the composer refused what the probe measured: nothing goes out
      prog(80, error.message, true);
      refusedCard(error);
      return;
    }
    S.sending = true;
    setPhase('sending');
    prog(80, FP.say('page.send.sent'));
    timeLeft(STORE_WAIT_MS / 1000);
    clearTimeout(S.tstore);
    S.tstore = setTimeout(() => { if (S.sending) storeLate(rec); }, STORE_WAIT_MS);
    restarting();
    write(sealed);   // no Wi-Fi on this line: it would pass the console's 512-byte line
  }

  // @req WEB-75 - the waits on the board end in an error with a way out; no timer runs where the person answers.
  const STORE_WAIT_MS = 15000;
  function storeLate(rec) {
    S.sending = false;
    prog(80, FP.say('page.send.late.head'), true);
    showResult('<p><button class="btn" id="sendAgain">' + esc(FP.say('page.send.again')) + '</button> <button class="btn ghost" id="sendStop">' + esc(FP.say('page.send.stop')) + '</button></p>',
      '<div class="notice warn"><strong>' + esc(FP.say('page.send.late.head')) + '</strong> ' + esc(FP.say('page.send.late.text', {seconds: STORE_WAIT_MS / 1000})) + '</div>');
    $('sendAgain').onclick = () => doSend(rec);
    $('sendStop').onclick = stopWaiting;
  }
  function stopWaiting() {
    clearTimeout(S.tp); clearInterval(S.tid); clearTimeout(S.tstore);
    S.sending = false; S.pending = null; S.stopped = true;   // a late or repeated line must not offer the send again
    prog(0, FP.say('page.send.stopped'));
    showResult('');
  }

  function onSetupResult(m) {
    if (WIFI.result(m)) { if (m.stored === true) restarting(); return; }   // the Wi-Fi step's own line, not the configuration's: its card says what became of it
    S.sending = false;
    clearTimeout(S.tstore);
    if (m.stored === true) {
      S.settled = true;
      keepRecord();
      prog(90, FP.say('page.send.stored'));
      forgetPanel();
      listenForPanel();
      return;
    }
    if (m.stored !== false) {
      return;
    }
    prog(80, FP.say('page.send.refused', {why: m.err || FP.say('page.unknown')}), true);
    // "wrong board" is not a fault, it is an answer: the board on the port has
    // just said which board it is. Two panels on one bench and a page holding
    // the record of whichever was probed last is all it takes, and it is the
    // ordinary case rather than a strange one. So the page looks the connected
    // board up and offers ITS configuration, instead of reporting a mismatch
    // and stopping - which leaves the operator holding the right answer for a
    // board the page will not send it to.
    // The refusal says it was another board; which one comes from the `id` of its own announce, the board file's id
    // and not identity (SEC-24), so the page names it when it heard the board and says the rest either way.
    const itSaysItIs = S.lastPanel && S.lastPanel.id;
    if (m.err === 'wrong board') {
      unknownBoard();
      whichBoard('<strong>' + esc(itSaysItIs ? FP.say('page.other.head', {board: itSaysItIs}) : FP.say('page.other.unnamed')) + '</strong> ' + esc(FP.say('page.other.text')));
      return;
    }
    banner('warn', '<strong>' + esc(FP.say('page.refused.head')) + '</strong> ' + esc(m.note || m.err || ''));
  }

  // --- the fleet ---------------------------------------------------------
  function renderFleet() {
    const all = mem.all();
    const body = $('fleetBody');
    if (!all.length) {
      body.innerHTML = '<p class="after" style="display:block">' +
        esc(FP.say(mem.ok ? 'page.fleet.empty' : 'page.fleet.nostore')) + '</p>';
      return;
    }
    body.innerHTML = '<table id="fleetTable"><thead><tr>' +
      ['page.fleet.mac', 'page.fleet.board', 'page.fleet.panel', 'page.fleet.probed'].map(key => '<th>' + esc(FP.say(key)) + '</th>').join('') + '<th></th>' +
      '</tr></thead><tbody>' +
      all.map(r => '<tr>' +
        '<td class="mono">' + esc(r.mac) + '</td>' +
        '<td>' + esc(r.board_id) + '<br><span class="after" style="display:block">' +
          esc(r.controller || '') + '</span></td>' +
        '<td class="mono">' + esc(r.config.width) + '×' + esc(r.config.height) + '</td>' +
        '<td class="mono">' + esc((r.probed_at || '').slice(0, 10)) + '</td>' +
        '<td><button class="mini" data-send="' + esc(r.mac) + '">' + esc(FP.say('page.fleet.send')) + '</button>' +
            '<button class="mini" data-copy="' + esc(r.mac) + '">' + esc(FP.say('page.fleet.copy')) + '</button>' +
            '<button class="mini" data-forget="' + esc(r.mac) + '">' + esc(FP.say('page.fleet.forget')) + '</button></td>' +
        '</tr>').join('') + '</tbody></table>';

    body.querySelectorAll('[data-send]').forEach(b => b.onclick = async () => {
      const rec = mem.get(b.dataset.send);
      if (!port) {
        const chosen = await choosePort(() => b.onclick());
        if (!chosen) return;
        try { await attach(chosen); } catch (error) { portBusy(() => b.onclick()); return; }
      }
      forgetBoard();
      S.pending = rec;
      setPhase('handback');
      renderSend(rec, WAITED_IN_SILENCE);
    });
    body.querySelectorAll('[data-copy]').forEach(b => b.onclick = () => {
      const rec = mem.get(b.dataset.copy);
      try { copy(setupLine(rec), FP.say('page.copied', {board: rec.board_id})); } catch (error) { refusedCard(error); }
    });
    body.querySelectorAll('[data-forget]').forEach(b => b.onclick = () => {
      if (confirm(FP.say('page.forget', {board: b.dataset.forget}))) {
        mem.forget(b.dataset.forget);
        renderFleet();
      }
    });
  }

  function copy(text, msg) {
    const done = () => banner('good', esc(msg));
    if (navigator.clipboard) navigator.clipboard.writeText(text).then(done, () => fallback());
    else fallback();
    function fallback() {
      $('io').hidden = false;
      $('io').value = text;
      $('io').select();
      banner('', esc(FP.say('page.copy.fallback')));
    }
  }

  $('expBtn').onclick = () => {
    const blob = JSON.stringify({exported: new Date().toISOString(),
                                 boards: mem.all()}, null, 2);
    $('io').hidden = false;
    $('io').value = blob;
    $('ioMsg').textContent = FP.say('page.export', {count: mem.all().length});
    const a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([blob], {type: 'application/json'}));
    a.download = 'display-fleet-boards.json';
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 1000);
  };
  $('impBtn').onclick = () => {
    const box = $('io');
    if (box.hidden || !box.value.trim()) {
      box.hidden = false;
      $('ioMsg').textContent = FP.say('page.import.paste');
      box.focus();
      return;
    }
    try {
      const data = JSON.parse(box.value);
      const list = Array.isArray(data) ? data : (data.boards || []);
      let n = 0;
      for (const r of list) if (r && r.mac && r.config && (!r.presetLine || boardWordsOnly(r.presetLine))) { mem.put(r); n++; }   // @req SEC-33
      $('ioMsg').textContent = FP.say('page.import.done', {count: n});
      renderFleet();
    } catch (e) {
      $('ioMsg').textContent = FP.say('page.import.bad', {why: e.message});
    }
  };

  // --- the list (WEB-24, WEB-33, WEB-35): drawn at once, searched and filtered in the browser --------------------
  // @req WEB-118 - a board the catalogue also holds under another id is listed under its own name with what the other one is and installs.
  const withTwins = list => list.map(b => {
    const other = b.installs_as && list.find(candidate => candidate.id === b.installs_as.id);
    return other && pickable(other) ? Object.assign({}, other, {id: b.id, name: b.name, maker: b.maker, installsAs: other}) : b;
  });
  let BOARDS = withTwins(firstBoards());
  // The board and the setup line a detected id is installed with: the other board's for a twin.
  function installsAs(id, line) {
    const found = BOARDS.find(candidate => candidate.id === id), other = found && found.installsAs;
    return other ? {board: other.id, line: line.split(' ').map(word => (word === 'id=' + id ? 'id=' + other.id : word)).join(' ')} : {board: id, line};
  }
  // The probe drives pins: said in plain words where detection starts. @req WEB-24
  function pickable(b) { return b.status === 'ready' || b.status === 'builtin'; }
  const SIZES = {'0-3': [0, 3], '3-4': [3, 4], '4-5': [4, 5], '5-7': [5, 7], '7-99': [7, 99]};
  const toggles = {round: false, touch: false};
  function filtered() {
    const chip = $('chipFilter').value, size = SIZES[$('sizeFilter').value];
    return searched(BOARDS, $('pickFilter').value).filter(b => (!chip || b.chip === chip) &&
      (!size || (b.inch >= size[0] && b.inch < size[1])) && (!toggles.round || b.shape === 'round') && (!toggles.touch || b.touch));
  }
  const factsOf = b => [b.inch ? b.inch + '″' : '', b.w && b.h ? b.w + '×' + b.h : '', b.chip || FP.say('page.chip.unknown'),
    b.touch ? FP.say('page.facts.touch') : '', b.installsAs ? FP.say('page.facts.twin', {board: b.installsAs.name}) : ''].filter(Boolean).map(esc).join(' · ');
  const badges = b => (b.id === S.detectedId ? ' <span class="badge found">' + esc(FP.say('page.badge.detected')) + '</span>' : '') +
    (b.unverified ? ' <span class="badge">' + esc(FP.say('page.badge.unverified')) + '</span>' : '');
  const pickButton = b => '<button class="bpick" aria-pressed="' + (b.id === S.shown) + '" data-pick="' + esc(b.id) + '" data-status="' +
    esc(b.status) + '"><b>' + esc(b.name) + badges(b) + '</b><span>' + factsOf(b) + '</span></button>';
  function drawFilters() {
    const between = {'': 'page.size.filter', '0-3': 'page.size.under', '7-99': 'page.size.over'};
    $('sizeFilter').innerHTML = ['', ...Object.keys(SIZES)].map(range => '<option value="' + range + '">' +
      esc(between[range] ? FP.say(between[range]) : range.replace('-', '–') + '″') + '</option>').join('');
    $('roundChip').textContent = FP.say('page.filter.round');
    $('touchChip').textContent = FP.say('page.filter.touch');
    $('pickFilter').placeholder = FP.say('page.search');
    for (const [id, key] of [['pickFilter', 'page.search.label'], ['chipFilter', 'page.chip.filter'], ['sizeFilter', 'page.size.filter']]) $(id).setAttribute('aria-label', FP.say(key));
  }
  function drawChips() {
    const chosen = $('chipFilter').value, chips = new Set(BOARDS.map(b => b.chip).filter(Boolean));
    $('chipFilter').innerHTML = '<option value="">' + esc(FP.say('page.chip.filter')) + '</option>' + [...chips].sort().map(chip =>
      '<option value="' + esc(chip) + '"' + (chip === chosen ? ' selected' : '') + '>' + esc(chip) + '</option>').join('');
  }
  // @req WEB-33 - a detected board, then verified ones, first; the rest behind one disclosure; no count anywhere.
  const LIST_SHOWN = 6, rankOf = b => (b.id === S.detectedId ? 0 : b.unverified ? 2 : 1);
  // @req WEB-117 - what stands around the cards, and the switch; a reload would lose a board that is being worked on, so the switch waits for it.
  const boardAtWork = () => !!busyKind() || FP.isRunning() || ownerWaits() || (!!port && !S.kept);
  function drawShell() {
    document.title = FP.say('page.tab');
    if (document.documentElement) document.documentElement.lang = PAGE_LANG;
    const siteLink = document.querySelector('.lumilang-bar');   // the site adds its link home to this page, always to /
    if (siteLink) siteLink.href = PAGE_LANG === 'de' ? '/de/' : '/';
    for (const [id, key] of [['pageHead', 'page.title'], ['fleetHead', 'page.fleet.head'], ['fleetKept', 'page.fleet.kept'], ['fleetAdvice', 'page.fleet.advice'],
                             ['expBtn', 'page.fleet.export'], ['impBtn', 'page.fleet.import'], ['fpDelete', 'delete'], ['ssMineHead', 'page.mine'], ['ssSummary', 'detect.session']]) $(id).textContent = FP.say(key);
    $('io').placeholder = FP.say('page.fleet.paste');
    $('languages').setAttribute('aria-label', FP.say('page.language'));
    for (const language of languageChoice().languages) {
      const link = $(language === 'de' ? 'languageDe' : 'languageEn');
      if (language === PAGE_LANG) link.setAttribute('aria-current', 'true');
      link.onclick = event => {
        if (event && event.preventDefault) event.preventDefault();
        if (language === PAGE_LANG) return;
        $('languageSaid').hidden = !boardAtWork();
        $('languageSaid').textContent = boardAtWork() ? FP.say('page.language.later') : '';
        if (boardAtWork()) return;
        try { localStorage.setItem(languageChoice().key, JSON.stringify(language)); } catch (blocked) { /* the address carries it */ }
        const query = new URLSearchParams(location.search || '');
        query.set('lang', language);
        location.assign((location.pathname || '') + '?' + query);
      };
    }
  }
  function drawList() {
    const here = filtered(), yes = here.filter(pickable).sort((a, b) => rankOf(a) - rankOf(b)), no = here.filter(b => !pickable(b));
    $('pickNote').hidden = service.up;
    $('pickNote').innerHTML = service.up ? '' : serviceNote();
    if (!service.up) $('serviceRetry').onclick = () => refreshBoards();
    $('detectOpen').textContent = FP.say('detect.open');
    $('pickUntested').textContent = FP.say('list.untested');   // @req WEB-114 - the word on the badge, explained before a board is chosen
    $('pickUntested').hidden = !yes.some(b => b.unverified);
    $('pickNeeds').hidden = !service.up;   // without the service there is no board to go on with: the notice below is what counts
    const more = yes.slice(LIST_SHOWN);
    $('boardList').innerHTML = yes.slice(0, LIST_SHOWN).map(pickButton).join('') + (more.length ? '<details id="pickMoreBox"' + (S.moreOpen ? ' open' : '') +
      '><summary>' + esc(FP.say('list.more')) + '</summary><div id="pickMore">' + more.map(pickButton).join('') + '</div></details>' : '') ||
      '<p class="hint">' + esc(FP.say('list.empty', {query: $('pickFilter').value})) + ' <button class="btn ghost" id="detectEmpty">' + esc(FP.say('detect.open')) + '</button></p>';
    if (!yes.length) $('detectEmpty').onclick = () => showDetect();
    if (more.length) $('pickMoreBox').ontoggle = () => { S.moreOpen = $('pickMoreBox').open; };
    $('pickUnsupported').innerHTML = no.map(pickButton).join('');
    $('pickUnsupportedBox').hidden = !no.length;
    $('pickUnsupportedCount').textContent = FP.say('list.unsupported');
    for (const list of [$('boardList'), $('pickUnsupported')]) {
      list.querySelectorAll('[data-pick]').forEach(el => { el.onclick = () => showBoard(el.dataset.pick); });
    }
  }
  // Chrome asks before a page reaches a device on the local network: the card says what to choose while it asks.
  async function localNetwork() {
    try { return (await navigator.permissions.query({name: 'local-network-access'})).state; } catch (error) { return null; }
  }
  async function refreshBoards() {
    let asked = false;
    const asking = setTimeout(async () => {
      if ((await localNetwork()) !== 'prompt') return;
      asked = true;
      banner('', '<strong>' + esc(FP.say('page.local.head')) + '</strong>' +
        '<p><button class="btn" id="networkGo">' + esc(FP.say('page.local.go')) + '</button></p>');
      $('networkGo').onclick = () => banner('');
    }, 1500);
    const list = await indexBoards();
    clearTimeout(asking);
    if (asked) banner('');
    if (!service.up && (await localNetwork()) === 'denied') {
      banner('warn', '<strong>' + esc(FP.say('page.local.blocked.head')) + '</strong> ' + esc(FP.say('page.local.blocked.text')));
    }
    if (list) BOARDS = withTwins(list);
    drawChips();
    drawList();
  }
  $('pickFilter').addEventListener('input', () => drawList());
  $('chipFilter').onchange = () => drawList();
  $('sizeFilter').onchange = () => drawList();
  for (const key of ['round', 'touch']) {
    $(key + 'Chip').onclick = () => { toggles[key] = !toggles[key]; $(key + 'Chip').setAttribute('aria-pressed', String(toggles[key])); drawList(); };
  }
  const markPicked = id => [$('boardList'), $('pickUnsupported')].forEach(list => list.querySelectorAll('[data-pick]').forEach(el =>
    el.setAttribute('aria-pressed', String(el.dataset.pick === id))));

  // @req WEB-30 @req WEB-119 - one choice, a box on each of the two cards that send something: what they say follows it.
  function drawSharing() {
    const off = shareOff();
    $('detectShareOff').checked = off;
    const report = FP.say(off ? 'share.report.off' : 'share.report'), beside = !!S.card && S.besideCard === S.card;   // @req WEB-102 - Use this board writes and sends nothing; beside it only Update does
    $('installSends').textContent = beside ? '' : report;
    if (beside) $('updateHint').textContent = FP.say('flash.update.hint') + ' ' + report;
    $('detectNote').textContent = FP.say('probe.note') + ' ' + FP.say(off ? 'probe.sends.unshared' : 'probe.sends');   // @req WEB-39 - what detection sends, in one line
    $('detectHow').textContent = FP.say(off ? 'choice.how.unshared' : 'choice.how');
  }

  // Can't find your board? Detect it (WEB-35): the detect panel, beside the list or in its place on a phone.
  function showDetect() {
    S.shown = null;
    markPicked(null);
    banner('');
    $('fpBox').innerHTML = '';
    $('probeWarn').innerHTML = '<div class="notice"><strong>' + esc(FP.say('probe.warn.head')) + '</strong><ul>' +
      ['probe.warn.usb', 'probe.warn.external', 'probe.warn.mains'].map(key => '<li' + (key === 'probe.warn.mains' ? ' class="mains">' : '>') + esc(FP.say(key)) + '</li>').join('') + '</ul></div>';
    drawSharing();
    $('ssSummary').textContent = FP.say('detect.session');
    $('detectWrites').textContent = FP.say('choice.writes');
    showCard('detect');
    channel(false);   // @req WEB-94 - a run starts on Production, whatever the last one picked
  }
  $('detectOpen').onclick = () => showDetect();

  function presetRecord(b, line) {
    return {preset: true, presetLine: line || null, mac: null, chip: b.chip, name: b.name, status: b.status,
            board_id: b.id, controller: b.controller, bus: b.bus, width: b.w, height: b.h, borrowed: !!b.borrowed,   // @req HW-164
            probed_at: null, manifest: b.manifest, devManifest: b.devManifest || null,
            config: {id: b.id, controller: b.controller, bus: b.bus, width: b.w, height: b.h,
                     pins: {}, panel: {}, rgb: null, touch: null}};
  }
  function showBoard(id) {
    const b = BOARDS.find(x => x.id === id);
    if (!b) return;
    sayOutcome('');
    if (S.settled || !S.beside) forgetBoard();   // the board now on the cable may be another; only detection's probe with its panel still waits for this pick
    S.shown = id;
    const installed = b.installsAs || b;
    if (!S.detectedId || S.detectedId !== installed.id) FP.picked(installed.id);
    cards.twin = b.installsAs ? FP.say('card.twin', {chosen: b.name}) : '';
    openCard(installed, presetRecord(installed, null));
  }
  // Where an unverified board's pins come from: the host of its source as a link, else the maker's sources (WEB-29).
  const sourceOf = source => {
    const text = String(source || '');
    if (!/^https:\/\/[^\/\s]+/.test(text)) return FP.say('card.source.maker');
    return FP.say('card.source.link', {host: '<a href="' + esc(text) + '" target="_blank" rel="noopener noreferrer">' + esc(text.split('/')[2]) + '</a>'});
  };
  // The board card (WEB-24): its facts, the Update and Install buttons of equal weight, and Advanced closed.
  function openCard(b, rec, note) {
    S.card = rec;
    banner('');
    enter('plan');
    markPicked(b.id);
    cards.titles.board = '<span class="head-name">' + esc(b.name) + '</span>' + badges(b);   // the name gives way, never its badges
    showCard('board');
    const ok = pickable(b) || !rec.preset, untried = (D.untried || {})[b.id];   // @req HW-274
    $('installRow').hidden = !ok;
    for (const [id, key] of [['updateGo', 'flash.update.button'], ['updateHint', 'flash.update.hint'], ['installGo', 'flash.install.button'], ['installHint', 'flash.install.hint'], ['installFront', 'flash.front']]) $(id).textContent = FP.say(key);
    // DEC-145: one press covers both writes of a chip with no combined first image, so the button says so.
    if (D.probeFamilies.includes(rec.chip) && !D.firstFamilies.includes(rec.chip)) $('installHint').textContent += ' ' + FP.say('flash.install.twice');
    S.besideCard = null;
    drawSharing();
    if (S.beside && port) offerBeside(rec, S.beside);
    $('chanRow').hidden = !rec.devManifest;
    if (!rec.devManifest && S.dev) channel(false);
    $('boardPick').innerHTML = '<p class="facts">' + factsOf(b) +
      '</p>' +
      (note ? '<p class="hint">' + esc(note) + '</p>' : '');
    $('boardNote').innerHTML = (ok ? '' : '<div class="notice warn"><strong>' + esc(FP.say('card.unsupported')) + '</strong> ' + esc(b.why || '') +
        ' <button class="btn ghost" id="cardDetect">' + esc(FP.say('card.detect')) + '</button></div>') +
      // @req HW-162 - one callout: a borrowed init is also unverified, so its sentence stands in for the unverified one.
      (ok && untried ? '<div class="notice warn" id="untriedNotice"><strong>' + esc(FP.say('board.untried.badge')) + '.</strong> ' +
          esc([untried.unlikely[PAGE_LANG], untried.comparedWith && FP.say('board.untried.compared', {count: untried.comparedWith})].filter(Boolean).join(' ')) + '</div>'
        : ok && b.borrowed ? '<div class="notice warn"><strong>' + esc(FP.say('card.borrowed')) + '</strong> ' + esc(FP.say('card.borrowed.text')) + '</div>'
        : ok && b.unverified ? '<div class="notice warn"><strong>' + esc(FP.say('card.unverified')) + '</strong> ' + FP.say('card.unverified.text', {source: sourceOf(b.source)}) + '</div>' : '');
    $('boardMore').textContent = ok ? [(D.flashNote || {})[b.id], untried && FP.say('board.untried.notice', {drivers: untried.drivers.join(', ')}),
      untried && untried.lookFor[PAGE_LANG] && FP.say('board.untried.look', {look: untried.lookFor[PAGE_LANG]}), untried && FP.say('board.untried.back')].filter(Boolean).join(' ') : '';   // @req HW-54
    drawView();
    if (!ok) $('cardDetect').onclick = () => showDetect();
    else prefetchFor(rec);
    if (!CAN_SERIAL) browserCard();   // @req WEB-82 - Install and Update cannot work in this browser: the one card that says which does, in place of their buttons
    debugView.testButton(b, rec);  // @dbg
  }
  // @req WEB-39 - a chosen or detected board's firmware downloads at once and unseen; the press waits for what is not there yet.
  let prefetchTurn = 0;
  async function prefetchFor(rec) {
    const turn = ++prefetchTurn;
    try {
      const manifest = await fileJson(manifestOf(rec));
      const tested = rec.status === 'ready' && FP.testPlan(rec.chip, 'bus=' + (rec.bus === 'mipi_dsi' ? 'dsi' : rec.bus) + ' ctrl=' + rec.controller, D.probeFamilies).lines;   // the press tests it on the probe first
      const first = tested ? await fileJson('first-manifest.json') : null;
      if (turn === prefetchTurn) prefetched.start(likelyParts(manifest, first, rec.chip));
    } catch (unreachable) { /* the press says so */ }
  }
  $('installGo').onclick = () => (S.besideCard === S.card ? useBeside(S.card) : installBoard(S.card, true));
  // @req WEB-39 - the panel the first flash left beside the probe is the image this board needs: the button says Use this board and flashes nothing; if not, the card says which image differs.
  async function offerBeside(rec, beside) {
    let verdict, ready;
    try {
      verdict = besideImage(await fileJson(manifestOf(rec)), beside);
      const known = (await installLine(rec)).rec;
      ready = FP.passed(known.board_id, known.presetLine) || !!FP.testPlan(known.chip, testLine(known), D.probeFamilies).lines;   // a board the probe cannot test keeps the install
    } catch (unreadable) { return; }
    if (S.card !== rec) return;
    if (verdict.same && ready) {
      S.besideCard = rec;
      drawSharing();
      $('installGo').textContent = FP.say('flash.use');
      $('installHint').textContent = FP.say('flash.beside.hint');
    } else if (!verdict.same) $('installHint').textContent += ' ' + FP.say('flash.beside.other', verdict);
  }
  // The probe tests the board unless it has passed, then `boot panel` and the settings follow; the network is asked after the glass.
  const useBeside = chosenRec => exclusive(testBeside, chosenRec);
  async function testBeside(chosenRec) {
    const refused = busyReason() || devRefusal();
    if (refused) return refused;
    let rec;
    try { rec = (await installLine(chosenRec)).rec; } catch (error) { if (error.refused) refusedCard(error); else serviceCard(() => useBeside(chosenRec)); return; }
    if (S.bootPanel) {
      if (!S.settled && !S.sending && panelAnswered()) doSend(S.pending = Object.assign({}, rec, {mac: S.mac}));
      return;
    }
    if (FP.passed(rec.board_id, rec.presetLine)) { bootPanel(rec, rec.presetLine); return; }
    const line = testLine(rec), plan = FP.testPlan(rec.chip, line, D.probeFamilies);
    S.detected = S.fpHold = true;
    FP.testBoard({rec, board: rec.board_id, name: rec.name || rec.board_id, line, plan, combined: true});
  }
  $('updateGo').onclick = () => installBoard(S.card, false);
  // @req WEB-16 - the channel is the key the board will trust; Production is the default.
  // @req WEB-96 - Development writes nothing until its consent is ticked; every change of channel unticks it.
  const drawConsent = () => { for (const part of ['detect', 'chan']) { $(part + 'Consent').hidden = !S.dev; $(part + 'Agree').checked = !!S.devAgreed; } };
  const devRefusal = () => {
    if (!S.dev || S.devAgreed) return null;
    const why = FP.say('channel.consent.needed');
    banner('warn', esc(why));
    return why;
  };
  const channel = dev => {
    S.dev = dev; S.devAgreed = false;
    drawConsent();
    $('chanProd').classList.toggle('on', !dev); $('chanDev').classList.toggle('on', dev);
    $('detectProd').checked = !dev; $('detectDev').checked = dev;
    if (S.card && !$('boardCard').hidden) prefetchFor(S.card);
  };
  $('chanProd').onclick = $('detectProd').onclick = () => channel(false);
  $('chanDev').onclick = $('detectDev').onclick = () => channel(true);
  for (const part of ['detect', 'chan']) $(part + 'Agree').onclick = () => {
    S.devAgreed = $(part + 'Agree').checked; drawConsent();
    if ($('banner').textContent.includes(FP.say('channel.consent.needed'))) banner('');
  };
  channel(false);

  function choose(found, fromDetection) {
    const b = found.installsAs || found;
    const line = b.status === 'ready' ? fetchSetup(b.id).then(rec => rec.setup) : Promise.resolve(null);
    line.then(text => chosen(b, fromDetection, text), () => serviceCard(() => choose(b, fromDetection)));
  }
  // A board detection settled on lands in the list selected and badged; the probe's flash may already hold its panel.
  function chosen(found, fromDetection, line) {
    const b = found.installsAs || found;
    cards.twin = '';
    clearTimeout(S.t2); clearInterval(S.tsync);
    S.fpHold = false;
    probeRunning(false);
    const rec = presetRecord(b, line);
    S.pending = rec;
    if (!fromDetection) WIFI.reset();   // @req WEB-57 - another board: nothing has been asked about its network yet
    if (fromDetection) {
      S.detectedId = S.shown = b.id;
      drawList();
    }
    const booting = fromDetection && !!port;   // detection ran on the probe, which is on the port
    openCard(b, rec, booting && S.dev && !rec.devManifest ? FP.say('card.channel.none') : booting && S.panelBeside ? FP.say('card.detected') : null);
    // @req WEB-94 - Dev boots the dev panel beside the probe; any other there, or none known, makes the dev image a second write.
    const devMissing = S.dev && rec.devManifest && !(S.beside && S.beside.directory.endsWith('-dev'));
    if (booting && FP.passed(b.id, line)) afterProbeTest(rec, line, !devMissing);
    else if (booting) bootPanel(rec, line);
  }
  // @req WEB-39 - the probe's flash wrote the panel beside it: restart into it and send the settings, nothing flashed again.
  function bootPanel(rec, line, retry) {
    // A guard, not a verdict: it used to stop here with a log line nobody reads, which is a dead end on a screen that says
    // nothing. It says which board it has no pass for, so the card's own buttons are the way on.
    if (!FP.passed(rec.board_id, line)) {
      raw('[no panel started: the probe has not passed this board]');
      banner('warn', esc(FP.say('page.notpassed', {name: rec.name || rec.board_id})));
      return;
    }
    if (!retry) S.handoverRetries = 0;
    S.bootArgs = {rec, line};
    S.handoverSent = false;
    S.setupSends = 0;
    S.bootPanel = true;
    S.pending = rec;
    forgetPanel();
    prog(60, FP.say(S.panelBeside ? 'apply.progress' : 'apply.start'));
    if (S.boardLeft) { readAgain(); return; }
    restarting();
    write('boot panel', false);
    listenForPanel();
  }
  // The board answered as the probe after settings were sent: the panel was rolled back, not started. One more start, then the owner is told.
  function probeBack() {
    if (!S.handoverSent) return;
    S.handoverSent = S.sending = false;
    S.settled = null;
    FP.forgetVerdict(); WIFI.reset();   // what was asked or said of these settings is no longer so
    if (S.handoverRetries++ >= 1) {
      prog(60, FP.say('apply.rolledback.final'), true);
      showResult('');
      banner('warn', '<strong>' + esc(FP.say('apply.rolledback.final')) + '</strong><p><button class="btn" id="rolledDetect">' + esc(FP.say('detect.open')) + '</button></p>');
      $('rolledDetect').onclick = () => { banner(''); showDetect(); };
      return;
    }
    const earlier = unprovenSaid();
    sayOutcome((earlier && earlier + ' ') + FP.say('apply.rolledback'), !!earlier);   // the start below writes its own progress line at once
    bootPanel(S.bootArgs.rec, S.bootArgs.line, true);
  }
  // The probe has no panel beside it: the card's Install writes one.
  function bootRefused(why) {
    S.bootPanel = false;
    clearTimeout(S.tp); clearInterval(S.tid);
    raw('[' + why + ']');
    prog(60, FP.say('apply.refused'), true);
    banner('', '<strong>' + esc(FP.say('apply.refused')) + '</strong>');
  }

  // The tooltip opens on hover, keyboard focus and a tap (a click pins it), and closes on Escape. @req WEB-24
  function wireTip() {
    const btn = $('fpTipBtn');
    let pinned = false;
    const show = on => { $('fpTip').hidden = !on; btn.setAttribute('aria-expanded', String(on)); };
    ['mouseenter', 'focus'].forEach(ev => btn.addEventListener(ev, () => show(true)));
    ['mouseleave', 'blur'].forEach(ev => btn.addEventListener(ev, () => show(pinned)));
    btn.onclick = () => { pinned = !pinned; show(pinned); };
    btn.onkeydown = e => { if (e.key === 'Escape') { pinned = false; show(false); } };
  }
  wireTip();

  // --- identification, the identify session, the screen proof (WEB-25, WEB-26)
  // An imported configuration gets a card of its own: only its pin mapping is used.
  function useImported(rec) {
    rec.mac = S.mac || null;
    S.pending = rec;
    S.fpHold = false;
    cards.twin = '';
    probeRunning(false);
    openCard({id: 'imported', name: FP.say('page.imported'), chip: rec.chip, w: rec.width, h: rec.height, controller: rec.controller,
      bus: rec.bus, status: 'ready'}, rec, FP.say('page.imported.note'));
  }
__SESSION_INIT__
  const FP = makeFingerprint({
    setup: SS, hardware: boardNumber, $, esc, win: window, store: localStorage, fetch: (u, o) => fetch(u, o), within,
    page: D.fp && D.fp.page, panelVersion: D.panelVersion, probeBuilds: (D.fp && D.fp.probeBuilds) || [], probeCurrent: (D.fp && D.fp.probeCurrent) || [],
    idb: window.indexedDB, rand: n => window.crypto.getRandomValues(new Uint8Array(n)),
    sha256: async text => [...new Uint8Array(await window.crypto.subtle.digest('SHA-256', new TextEncoder().encode(text)))]
      .map(b => b.toString(16).padStart(2, '0')).join(''), lib: D.fp && D.fp.lib, get boards() { return BOARDS; },
    portInfo: () => { try { return port && port.getInfo ? port.getInfo() : null; } catch (e) { return null; } },
    api: D.fp && D.fp.api,
    strings: D.fp && D.fp.strings, lang: PAGE_LANG,
    FormData: typeof FormData === 'undefined' ? function () {} : FormData,
    thumb: setupThumbnail,
    qr: qrSvg, hidden: () => document.hidden === true, objectUrl: blob => URL.createObjectURL(blob), revokeUrl: url => URL.revokeObjectURL(url),
    boardNow: () => { const rec = S.pending || S.card; return rec && !rec.imported ? rec.board_id : null; },
    probedBoard: () => (S.pending && !S.pending.preset && !S.pending.imported ? S.pending.board_id : null),
    chosen: () => { try { return S.pending ? {board: S.pending.board_id, line: setupBase(S.pending)} : null; } catch (unreadable) { return null; } },
    send: line => write(line, false), log: raw, detail: romLog,
    // @req WEB-91: `change` turns the line the panel was given into the one to send now; false when there is nothing to send it to.
    orientLine: change => {
      const rec = S.pending;
      let line;
      try { line = rec && port ? setupBase(rec).replace(/^setup (?:mac=\S+ )?/, '') : null; } catch (error) { return false; }
      if (!line) return false;
      const next = change(line);
      if (!next) return false;
      rec.presetLine = next;
      if (S.bootArgs) S.bootArgs.line = rec.presetLine;
      S.setupSends = 0;
      doSend(rec);
      return true;
    },
    tap: (kind, data) => dbg.event('state', 'fp.' + kind, data),  // @dbg
    testFor: () => { const id = S.testFor; S.testFor = null; return id; },  // @dbg
    testResult: result => debugView.testResult(result),  // @dbg
    left: timeLeft, status: m => prog(null, m), bar: pct => prog(pct, $('progress').querySelector('.msg').textContent), warn: line => console.warn(line), waiting, working,
    setTimeout: (f, ms) => setTimeout(f, ms), clearTimeout: t => clearTimeout(t),
    shareOff, locks: navigator.locks, recordsChanged: () => SS.renderMine(),
    panelBeside: () => !!S.panelBeside, installsAs, use: b => choose(b, true), useLine: (b, line) => chosen(b, true, line), useImported, runProbe: () => rerun(),
    showPicker: () => showCard('select'), step: stepCard, card: () => cards.shown,
    wifiStep: (done, kept) => { S.kept = kept;   // @req WEB-115 - the person may take minutes to answer, and another board may come meanwhile
      $('fpCheck').dataset.state = 'active'; enter('wifi'); WIFI.step($('wifiStepHost'), () => { sayOutcome([unprovenSaid(), WIFI.said()].filter(Boolean).join(' '), true); done(); }); },
    enter, stoppable, timeLeft,
    startIdentify: () => startDetection(), busy: busyKind, holding: () => ownerWaits(),
    runChanged: () => drawStatus(), testing: on => { if (on) { sayOutcome(''); showBusy('testing'); } else { probeRunning(false); if (S.busy === 'testing') showBusy(null); } }, passedTest: testPassed,
    notice: text => banner('good', esc(text)), finished: kept => { waiting(false); if (kept) { sayOutcome(WIFI.said(), true); if (S.oneGo && !S.settled) nowSetUp(); } S.kept = kept; S.handoverSent = false; markFlow(null); },
    troubleshoot: (anyway, why) => {
      banner('warn', '<strong>' + esc(FP.say('page.kept.not')) + '</strong>' + (why ? ' ' + esc(why) : '') + '<p><button class="btn" id="againInstall">' + esc(FP.say('flash.again')) + '</button> ' +
        '<button class="btn ghost" id="againDetect">' + esc(FP.say('page.detect.it')) + '</button></p>' + (anyway ? moreOptions(esc(FP.say('card.more')), '<button class="btn ghost" id="againAnyway">' + esc(FP.say('confirm.anyway')) + '</button>') : ''));
      $('againInstall').onclick = () => installBoard(S.card || S.pending, true);
      $('againDetect').onclick = () => showDetect();
      if (anyway) $('againAnyway').onclick = () => { FP.keepUnverified(); installBoard(S.card || S.pending, true); };   // @req HW-106
    },
  });
  heldSession = FP.session; holdSession = FP.adopt;
  // @req WEB-57 - the one Wi-Fi card, drawn in the step after the glass kept the setup and on no card before it.
  const WIFI = makeWifiCard({$, esc, say: (key, params) => FP.say(key, params), encode: encodeWord, address: () => S.mac, send: line => write(line, false),
    setTimeout: (f, ms) => setTimeout(f, ms), asks: on => {
      S.wifiAsks = on;
      dbg.event('state', 'wifi', on ? 'asking' : 'decided');  // @dbg
      drawStatus();
    }});
  $('detectChannel').hidden = !D.panelDev;
  for (const [id, key] of [['detectChannelLabel', 'channel.label'], ['detectProdText', 'channel.production'], ['detectDevText', 'channel.dev'], ['detectChannelNote', 'channel.note'],
                           ['advancedHead', 'card.more'], ['fpHelpHead', 'card.help'], ['shareOffText', 'share.off'], ['shareReport', 'share.report.box'], ['detectShareText', 'share.off.short'], ['detectConsentText', 'channel.consent'], ['detectAgreeText', 'channel.agree'], ['chanConsentText', 'channel.consent'], ['chanAgreeText', 'channel.agree'],
                           ['skipIdentText', 'advanced.skip'], ['fpTip', 'advanced.tip'], ['chanLabel', 'channel.label'], ['chanProd', 'channel.production'], ['chanDev', 'channel.dev'], ['chanNote', 'channel.note']]) $(id).textContent = FP.say(key);
  $('fpTipBtn').setAttribute('aria-label', FP.say('advanced.tip.label'));
  $('shareOff').addEventListener('change', () => { drawSharing(); FP.shareChanged(); });   // @req WEB-119
  $('detectShareOff').addEventListener('change', () => { $('shareOff').checked = $('detectShareOff').checked; drawSharing(); FP.shareChanged(); });
  window.addEventListener('pageshow', drawSharing);   // the browser's Back restores ticks after this script and fires no change
  FP.init();
  WIFI.reset();
  refreshState = drawStatus;
__DEBUG_JS__
  setPhase('ready');
  $('pickHead').textContent = FP.say('cards.select');
  $('pickNeeds').textContent = FP.say('page.needs');
  $('cardBack').textContent = FP.say('cards.back');
  $('detectMoreHead').textContent = FP.say('choice.link');
  cards.titles.detect = esc(FP.say('detect.head'));
  drawShell();
  drawFilters();
  drawChips();
  drawList();
  const reloadedDuring = takeFlow();
  showCard('select');
  if (!CAN_SERIAL) browserCard();
  if (location.hash === '#identify') showDetect();
  if (reloadedDuring) resumeCard(reloadedDuring);
  const linkedBoard = new URLSearchParams(location.search || '').get('board');   // @req WEB-38 - a board page's Install link names its board
  refreshBoards().then(() => { if (linkedBoard && !S.shown && S.view === 'plan' && cards.shown === 'select') showBoard(linkedBoard); });
  renderFleet();
})();
</script>
"""


# The bring-up console (log, command box, pin map): only `mksite.py --debug` adds it, never the published build (WEB-35).
DEBUG_HTML = r"""
<style>
  #debugView{margin:30px 0 0;border-top:1px solid var(--line-2);padding-top:14px}
  #debugView summary{color:var(--muted);cursor:pointer}
  #linkNow{font-family:"IBM Plex Mono",monospace;font-size:.76rem;color:var(--muted);margin:10px 0}
  #linkNow[data-link="live"]{color:#8fc9a3} #linkNow[data-link="retry"]{color:var(--warn)} #linkNow[data-link="gone"]{color:#e0473c}
  #stageNow{font-family:"IBM Plex Mono",monospace;font-size:.8rem;color:var(--muted);border-left:2px solid var(--line-2);
    padding:2px 0 2px 12px;margin:0 0 12px;min-height:2.4em}
  #disclaimer{background:#2a1d14;border:1px solid var(--warn);border-radius:3px;padding:10px 14px;margin:0 0 12px;font-size:.9rem}
  #pinGrid{display:grid;grid-template-columns:repeat(auto-fill,minmax(52px,1fr));gap:6px}
  .pin{position:relative;background:var(--surface-2);border:1px solid var(--line);border-radius:3px;padding:6px 4px 5px;text-align:center}
  .pin .n{font-family:"IBM Plex Mono",monospace;font-size:.82rem;color:var(--ink-2)}
  .pin .r{font-size:.58rem;text-transform:uppercase;color:var(--faint);margin-top:2px;height:1em;overflow:hidden;white-space:nowrap}
  .pin::after{content:"";position:absolute;left:0;right:0;bottom:0;height:2px;background:var(--line-2)}
  .pin.free::after{background:#4ea36a} .pin.held_high::after{background:#d1a24e} .pin.held_low::after{background:#4e7fd1}
  .pin.analog::after{background:#9a6ad1} .pin.active::after{background:#d15a5a} .pin.reserved{opacity:.38}
  .pin.role .r{color:var(--accent)} .pin.struck{outline:2px solid #e0473c;outline-offset:-2px} .pin.slow{outline:2px dashed #d1a24e;outline-offset:-2px}
  .pin.pulled{border-color:#5f7fae;background:rgba(95,127,174,.14)} .pin.driving{border-color:var(--accent);background:var(--accent-wash)}
  #pinLegend{display:flex;flex-wrap:wrap;gap:12px;margin-top:12px;font-size:.74rem;color:var(--muted)}
  #pinLegend i{display:inline-block;width:16px;height:3px;border-radius:2px;margin-right:5px;vertical-align:middle}
  #linePreview{font-family:"IBM Plex Mono",monospace;font-size:.72rem;word-break:break-all;color:var(--muted)}
</style>
<details id="debugView" open><summary>Debug view (not published)</summary>
  <div id="linkNow" data-link="idle">not connected</div>
  <p><button class="btn ghost" id="justConnect">Already flashed — just connect</button>
    <label><input type="checkbox" id="probeErase"> Erase the board first: also wipes what it stored</label></p>
  <div id="disclaimer" hidden></div>
  <div id="stageNow">Waiting for the probe…</div>
  <div id="question" hidden><div id="qText"></div><div id="qControls" class="qrow"></div></div>
  <div id="pinGrid"></div>
  <div id="pinLegend">
    <span><i style="background:#4ea36a"></i>free</span><span><i style="background:#d1a24e"></i>held high</span>
    <span><i style="background:#4e7fd1"></i>held low</span><span><i style="background:#9a6ad1"></i>analog (divider)</span>
    <span><i style="background:#d15a5a"></i>active</span><span><i style="background:#5a3a3a"></i>reserved</span>
    <span>red outline: refused a drive</span><span>dashed: slow to follow</span><span>accent: driven now, 5 mA</span><span>blue: pulled, ~73 µA</span>
  </div>
  <pre id="log" aria-live="polite"></pre>
  <div class="qrow">
    <input id="typed" placeholder="type an answer or a command, then Enter" autocomplete="off" spellcheck="false">
    <button id="send" class="btn">Send</button>
    <button id="resync" class="btn ghost">Where is it?</button>
    <button id="resetBoard" class="btn ghost">Reset the board</button>
    <button id="rerunRun" class="btn ghost">Run the detection again</button>
  </div>
  <p id="linePreview"></p>
</details>
"""


DEBUG_JS = r"""
  // @req WEB-66 - the test of the method on a known board: debug build only, started like an unknown board's run, the result on the done card.
  debugView.testButton = (b, rec) => {
    S.testFor = null;
    if (rec.imported || b.id === 'imported') return;
    const button = document.createElement('button');
    button.className = 'btn ghost'; button.id = 'testMethod'; button.textContent = 'Test the method on this board';
    button.onclick = () => {
      S.testFor = b.id; S.card = S.pending = S.shown = S.detectedId = S.beside = S.besideCard = null;
      try { window.sessionStorage.removeItem('df.current'); } catch (blocked) { /* none */ }
      showDetect();
      if ($('fpIdentify')) $('fpIdentify').click(); else raw('[test: the identify service is not reachable]');
    };
    $('boardPick').append(button);
  };
  let testBox = null;
  debugView.testResult = result => {
    if (!testBox) { testBox = document.createElement('div'); testBox.id = 'testResult'; $('fpCheck').append(testBox); }
    $('fpCheck').dataset.state = 'active';
    testBox.innerHTML = '<h3>Test of the method</h3><pre>' + esc(JSON.stringify(result, null, 2)) + '</pre>';
  };
  // --- the debug view (`mksite.py --debug` only; never published): the raw log, the pin map, the console --------
  const log = $('log'), qBox = $('question'), qText = $('qText'), qCtl = $('qControls');
  // Bounded: a board that repeats itself must not grow the page without end.
  const LOG_LINES = 4000;
  const logLines = [];
  debugView.raw = line => {
    logLines.push(line);
    if (line[0] === '[') dbg.event(line.startsWith('[rom] ') ? 'flasher' : 'state', 'note', line.replace('[rom] ', ''));
    if (logLines.length > LOG_LINES) logLines.splice(0, logLines.length - LOG_LINES);
    log.textContent = logLines.join('\n') + '\n';
    log.scrollTop = log.scrollHeight;
  };
  debugView.clearAsk = () => { qBox.hidden = true; qCtl.replaceChildren(); };
  // probe_ask() emits a "your turn" line with no question first; only the second carries the options.
  debugView.ask = msg => {
    if (msg.q === undefined && !(msg.opts && msg.opts.length)) { qText.textContent = msg.msg || 'Your turn.'; qBox.hidden = false; return; }
    askUi(msg);
  };
  debugView.preview = line => { $('linePreview').textContent = shown(line); };
  debugView.message = msg => {
    switch (msg.t) {
      case 'observe':
      case 'pin':   // `observe` says {"pin":n}, the guided run's inventory {"gpio":n}
        setState(typeof msg.gpio === 'number' ? msg.gpio : msg.pin, msg.state, msg.mv);
        break;
      case 'driving': {
        const up = msg.up || [], down = msg.down || [];
        const all = msg.pins || up.concat(down);
        setDriving(all, msg.how, down);
        for (const p of (msg.driven || [])) {   // a pin pushed at 5 mA inside a pull arrangement is drawn as driven
          if (chip[p]) { chip[p].classList.remove('pulled', 'dn'); chip[p].classList.add('driving'); }
        }
        const what = msg.how === 'pull'
          ? '<b>pulling ' + up.join(', ') + ' up' + (down.length ? ' and ' + down.join(', ') + ' down' : '') +
            '</b> through the internal ' + (msg.ohms ? (msg.ohms / 1000) + 'k' : 'pull') + ' \u2014 about ' + (msg.ua || 73) +
            ' \u00b5A a pin, no output driver' + ((msg.driven || []).length ? ', except ' + msg.driven.join(', ') + ' at ' + (msg.ma || 5) + ' mA' : '')
          : '<b>driving ' + all.join(', ') + '</b> ' + (msg.level ? 'high' : 'low') + ' at ' + (msg.ma || 5) + ' mA' +
            (msg.checked ? ', reading each pad back' : '');
        $('stageNow').innerHTML = what + ' \u2014 ' + esc(msg.why || '');
        break;
      }
      case 'released':
        setDriving([]);
        break;
      case 'contention':
        setDriving([]);
        setStruck(msg.pin, 'REFUSED \u2014 driven ' + (msg.drove ? 'high' : 'low') + ' and read back ' + (msg.read ? 'high' : 'low') +
          '. Something else is holding it. Not driven again this run.', 'struck');
        raw('[GPIO ' + msg.pin + ' refused \u2014 ' + (msg.msg || '') + ']');
        break;
      case 'drive_slow':
        setStruck(msg.pin, 'loaded \u2014 took ' + msg.after_us + ' us to follow a 5 mA drive: load, not contention.', 'slow');
        break;
      case 'stage':
        $('stageNow').innerHTML = '<b>' + esc(msg.name || '') + '</b> \u2014 ' + esc(msg.doing || '');
        break;
      case 'roles': {
        const named = {wr: 'WR', rd: 'RD', dc: 'DC', cs: 'CS', rst: 'RST', backlight: 'BL', sck: 'SCK', mosi: 'MOSI', miso: 'MISO'};
        for (const k in named) if (typeof msg[k] === 'number') setRole(msg[k], named[k]);
        (msg.data || []).forEach((p, i) => setRole(p, 'D' + i));
        break;
      }
      case 'i2c':
        setRole(msg.sda, 'SDA'); setRole(msg.scl, 'SCL');
        break;
      case 'verdict':
        if (typeof msg.backlight === 'number') setRole(msg.backlight, 'BL');
        if (typeof msg.reset === 'number') setRole(msg.reset, 'RST');
        break;
      case 'disclaimer':
        $('disclaimer').innerHTML = '<strong>Before it drives anything.</strong> ' + esc(msg.msg);
        $('disclaimer').hidden = false;
        break;
    }
  };

  // --- questions ---------------------------------------------------------
  // A question carries its own options, so this never needs updating when the
  // probe grows a new one.
  // The answers that describe an appearance are drawn as well as named. The
  // probe fills the panel with red and then puts four vertical bars on it -
  // red, green, blue, white - so "what do you see" is really "which of these
  // is it", and a picture settles that far better than a sentence. An
  // operator looking at a white screen with a dark band rolling down it
  // should not have to decide whether that counts as "blank" or as "a picture
  // that rolls"; the two are side by side, and one of them is moving.
  //
  // Keyed by the option's value, which is stable across questions, so the
  // firmware can add an answer without this page hearing about it: a value
  // with no swatch renders as a plain button, which is what every yes / no /
  // stop / again already is.
  const SWATCH = new Set(['red', 'blue', 'white', 'dark', 'nothing', 'none',
    'lit', 'blank', 'on', 'bars', 'rgbw', 'stripes', 'colours', 'garbled',
    'other', 'backlight', 'band', 'rolling', 'shifted', 'torn', 'flicker',
    'flash', 'blink']);
  // Those whose whole distinguishing feature is movement, which a still
  // picture cannot show. They carry a child element that animates.
  const SWEEP = new Set(['band', 'rolling', 'flash', 'blink', 'flicker']);

  // @req HW-3: an answer names the question it answers, so the probe refuses
  // one that arrives after that question has closed. Untagged for an older probe.
  const tag = msg => (msg.seq === undefined ? '' : '@' + msg.seq + ' ');

  const askUi = msg => {
    qText.textContent = msg.q || '';
    qCtl.replaceChildren();
    const opts = msg.opts || [];
    if (msg.ui === 'text' || opts.length === 0) {
      const box = document.createElement('input');
      box.placeholder = 'type your answer, then Send (empty is an answer too)';
      const go = document.createElement('button');
      go.className = 'btn'; go.textContent = 'Send';
      go.onclick = () => write(tag(msg) + box.value);
      box.onkeydown = e => { if (e.key === 'Enter') go.click(); };
      qCtl.append(box, go);
      qBox.hidden = false;
      box.focus();
      return;
    }
    // Every option is a button, however many of them there are. A drop-down
    // was the obvious way to fit ten answers into one row and it was the
    // wrong one: it hides nine of the ten behind a click, at the exact moment
    // the operator is trying to match what is on the glass against what is on
    // offer. `ui: 'select'` from the firmware is honoured as a hint about the
    // number of options, not as an instruction to hide them.
    for (const o of opts) {
      const shown = SWATCH.has(o.v);
      const b = document.createElement('button');
      b.className = shown ? 'opt' : 'opt plain';
      b.dataset.v = o.v;
      b.title = o.l || o.v;
      if (shown) {
        const sw = document.createElement('div');
        sw.className = 'sw sw-' + o.v;
        if (SWEEP.has(o.v)) sw.append(document.createElement('i'));
        b.append(sw);
      }
      const l = document.createElement('span');
      l.className = 'l';
      l.textContent = o.l || o.v;
      b.append(l);
      b.onclick = () => write(tag(msg) + o.v);
      qCtl.append(b);
    }
    qBox.hidden = false;
  };

  // --- the pin map -------------------------------------------------------
  const grid = $('pinGrid'), chip = [];
  for (let i = 0; i <= 48; i++) {
    const d = document.createElement('div');
    d.className = 'pin';
    d.innerHTML = '<div class="n">' + i + '</div><div class="r"></div>';
    grid.append(d);
    chip[i] = d;
  }
  const setState = (pin, state, mv) => {
    const c = chip[pin];
    if (!c) return;
    c.classList.remove('free', 'held_high', 'held_low', 'analog', 'active', 'reserved');
    if (state) c.classList.add(state);
    c.title = 'GPIO ' + pin + ' — ' + state + (mv >= 0 ? ' (' + mv + ' mV)' : '');
  };
  const setRole = (pin, role) => {
    const c = chip[pin];
    if (!c || pin < 0) return;
    c.querySelector('.r').textContent = role;
    c.classList.add('role');
  };
  // Pins the firmware's drive check refused, and pins that only just made it.
  //
  // These are never unmarked. A pin something else was driving at 10:04 is a
  // pin something else is driving, the firmware will not touch it again for
  // the rest of the run, and a map that quietly went back to calling it free
  // would be hiding the most useful thing on it. So the mark outlives every
  // later observation - setState() does not clear these classes - and carries
  // the board's own explanation in its tooltip.
  const struck = new Map();
  const setStruck = (pin, why, cls) => {
    const c = chip[pin];
    if (!c) return;
    if (cls === 'struck') { c.classList.remove('slow'); struck.set(pin, why); }
    else if (struck.has(pin)) { return; }   // refused beats loaded
    c.classList.add(cls);
    c.title = 'GPIO ' + pin + ' — ' + why;
  };

  const drivingNow = new Set();
  // `how` is the part that matters and the part a pin map cannot infer. The
  // firmware moves a pin in one of two ways that are three orders of
  // magnitude apart - about 5 mA out of a push-pull driver, or about 73 uA
  // through the chip's own ~45k pull - and only one of them can contend with
  // something else on the board. Drawing them the same way throws away the
  // distinction that decides whether the operator needed to be asked.
  const setDriving = (pins, how, down) => {
    for (const p of drivingNow) {
      if (chip[p]) chip[p].classList.remove('driving', 'pulled', 'dn');
    }
    drivingNow.clear();
    const dn = new Set(down || []);
    for (const p of (pins || [])) {
      if (!chip[p]) continue;
      chip[p].classList.add(how === 'pull' ? 'pulled' : 'driving');
      if (how === 'pull' && dn.has(p)) chip[p].classList.add('dn');
      drivingNow.add(p);
    }
  };

  // --- the console's own controls ---------------------------------------
  $('justConnect').onclick = async () => {
    if (busyReason()) return;
    if (port) { banner('', 'Already connected.'); return; }
    // Two attach() calls against one port is two readers on one stream. The
    // page is already looking, and openWhenFree holds the only claim on it.
    if (relinking) {
      banner('', 'Already looking for the board — this page takes the port ' +
        'back by itself as soon as it reappears.');
      return;
    }
    try {
      const chosen = await choosePort(() => $('justConnect').click());
      if (!chosen) return;
      await attach(chosen);
      S.restarted = false;
      banner('', 'Connected. If the board is running the probe it will report ' +
        'itself; if it is running the panel application it will say who it is.');
      startRunWatch();
    } catch (e) {
      banner('warn', 'Could not open the port: ' + esc(e.message));
    }
  };

  $('send').onclick = () => { write($('typed').value); $('typed').value = ''; };
  $('resync').onclick = () => {
    banner('', 'Asked the probe where it is. If it is waiting on a question, ' +
      'it will repeat it here.');
    sync();
  };
  $('typed').onkeydown = e => { if (e.key === 'Enter') $('send').click(); };
  // Asked for by hand. On an adapter already established to reach nothing,
  // saying so is more use than sending a pulse that will not arrive - but it
  // still sends one, because this is the operator asking, and a pulse that
  // works is how the page finds out it was wrong.
  $('resetBoard').onclick = async () => {
    if (portIsDeaf()) {
      banner('warn', '<strong>This board does not reset over DTR/RTS</strong> — ' +
        'that was established on it before. Sending the pulse anyway in case ' +
        'that has changed; if nothing happens, press the board’s own RESET ' +
        'button.');
      await pulseReset(true);
      watchForBoot(() => banner('warn', 'Still nothing. Press the board’s ' +
        'RESET button.'));
      return;
    }
    pulseReset(false);
  };
  $('rerunRun').onclick = () => rerun();

"""


PAGE = """<!doctype html>
<html lang="en"><head>
{head}
<title>Install the panel software · LumiLang</title>
<link rel="preconnect" href="https://fonts.googleapis.com">
<link rel="preconnect" href="https://fonts.gstatic.com" crossorigin>
<link rel="stylesheet" href="https://fonts.googleapis.com/css2?family=Archivo:wght@600;700&family=IBM+Plex+Mono:wght@400;500&family=IBM+Plex+Sans:wght@400;500;600&display=swap">
<style>
  :root{{
    --ground:#0e1218; --surface:#161b23; --surface-2:#1d242e;
    --ink:#e7ecf3; --ink-2:#c0c9d6; --muted:#8b95a5; --faint:#6d7787;
    --line:#262e3a; --line-2:#36404e; --accent:#e2915a; --accent-wash:#2a1d14;
    --warn:#d1a24e;
  }}
  *{{box-sizing:border-box}}
  body{{margin:0;background:var(--ground);color:var(--ink);
    font-family:"IBM Plex Sans",system-ui,sans-serif;font-size:15.5px;line-height:1.6;
    -webkit-font-smoothing:antialiased}}
  .page{{max-width:1080px;margin-inline:auto;padding:16px 24px 90px}}
  @media (max-width:480px){{.page{{padding-inline:10px}}}}
  h1,h2,h3{{font-family:Archivo,system-ui,sans-serif;letter-spacing:-.018em;margin:0}}
  h1{{font-size:1.5rem;line-height:2rem;font-weight:700;margin:0}}
  h2{{font-size:1.25rem;font-weight:600;margin:0 0 14px}}
  p{{margin:0 0 1em}}
  a{{color:var(--accent)}}
  header.top{{display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:0 16px;border-bottom:2px solid var(--ink);padding-bottom:10px;margin-bottom:14px}}
  #languages{{display:flex;gap:14px;font-size:.94rem;line-height:2rem}} #languages [aria-current]{{color:inherit;font-weight:700;text-decoration:none}} #languageSaid{{flex-basis:100%;margin:0}}
  @media (max-width:480px){{h1{{line-height:1.6rem}}}}
  /* The site puts its link home on this line: the same box and size as the switch, so both share a baseline. */
  @media (min-width:481px){{#languages{{font-size:1.15rem;margin-right:24px}} html body .lumilang-bar{{top:16px;line-height:2rem;min-height:2rem}}}}
  footer details{{margin:0 0 12px}} footer summary{{cursor:pointer}}
  .lede{{color:var(--ink-2);max-width:56ch}}
  .boards{{display:grid;gap:14px;grid-template-columns:repeat(auto-fit,minmax(260px,1fr))}}
  .board{{background:var(--surface);border:1px solid var(--line);border-radius:3px;padding:16px 18px}}
  .board header{{display:flex;justify-content:space-between;align-items:baseline;gap:10px;margin-bottom:12px}}
  .board h3{{font-size:1rem;font-weight:600;line-height:1.25}}
  .sku{{font-family:"IBM Plex Mono",monospace;font-size:.72rem;color:var(--faint);white-space:nowrap}}
  .specs{{display:grid;grid-template-columns:auto 1fr;gap:4px 14px;font-size:.86rem}}
  .k{{color:var(--muted)}}
  .v{{font-family:"IBM Plex Mono",monospace}}
  .v.unknown{{color:var(--faint);font-style:italic}}
  .tag{{font-family:"IBM Plex Mono",monospace;font-size:.62rem;letter-spacing:.06em;
    text-transform:uppercase;color:var(--warn);border:1px solid var(--warn);
    border-radius:2px;padding:0 4px;margin-left:4px;opacity:.75}}
  .classes{{margin:12px 0 0;font-size:.8rem;color:var(--muted)}}
  code{{font-family:"IBM Plex Mono",monospace;background:var(--surface-2);
    padding:1px 5px;border-radius:2px;font-size:.85em}}
  .chan button{{font:inherit;border:1px solid var(--accent);background:none;color:inherit;border-radius:6px;padding:2px 10px}}
  .chan button.on{{background:var(--accent);color:#0e1218}}
  .btn{{font:inherit;font-weight:600;background:var(--accent);color:#0e1218;border:0;
    border-radius:3px;padding:7px 14px;cursor:pointer;margin-right:8px}}
  .btn:disabled{{opacity:.45;cursor:default}}
  .qrow{{display:flex;flex-wrap:wrap;gap:8px;align-items:stretch;margin-top:10px}}
  .qrow input{{font:inherit;background:var(--surface-2);color:var(--ink);
    border:1px solid var(--line-2);border-radius:3px;padding:7px 10px;flex:1 1 220px}}
  .opt{{font:inherit;background:var(--surface-2);color:var(--ink);text-align:left;
    border:1px solid var(--line-2);border-radius:4px;padding:0 0 9px;cursor:pointer;
    flex:0 1 174px;display:flex;flex-direction:column;gap:8px;overflow:hidden}}
  .opt:hover{{border-color:var(--accent)}}
  .opt .l{{padding:0 10px;font-size:.85rem;line-height:1.35}}
  .opt.plain{{flex:0 0 auto;padding:7px 14px;background:var(--accent);color:#0e1218;
    border:0;font-weight:600;justify-content:center}}
  .opt.plain .l{{padding:0}}
  /* A swatch is the answer's own appearance, at the size of a thumbnail. The
     bar colours are the ones the firmware actually writes - red, green, blue,
     white - so the comparison is with the pattern on the glass, not with an
     illustration of it. */
  .sw{{--bars:linear-gradient(90deg,#e8402c 0 25%,#27bb63 0 50%,#3b8ef0 0 75%,#fff 0);
    height:42px;width:100%;background:#0a0a0a;position:relative;overflow:hidden}}
  .sw i{{position:absolute;left:0;right:0;display:block}}
  .sw-red{{background:#e8402c}}
  .sw-blue{{background:#3b8ef0}}
  .sw-white,.sw-lit,.sw-blank,.sw-on,.sw-band,.sw-blink{{background:#fff}}
  .sw-backlight{{background:radial-gradient(120% 150% at 50% 50%,#fff,#c9d2dc)}}
  .sw-dark,.sw-nothing,.sw-none{{background:#0a0a0a}}
  .sw-bars,.sw-rgbw,.sw-stripes,.sw-rolling,.sw-flicker,.sw-flash{{background:var(--bars)}}
  .sw-colours{{background:linear-gradient(90deg,#27bb63 0 25%,#fff 0 50%,#e8402c 0 75%,#3b8ef0 0)}}
  .sw-shifted{{background:linear-gradient(90deg,#3b8ef0 0 12%,#fff 0 37%,#e8402c 0 62%,
    #27bb63 0 87%,#3b8ef0 0)}}
  .sw-torn{{background:
    linear-gradient(90deg,#e8402c 0 25%,#27bb63 0 50%,#3b8ef0 0 75%,#fff 0) 0 0/100% 52% no-repeat,
    linear-gradient(90deg,#fff 0 15%,#e8402c 0 40%,#27bb63 0 65%,#3b8ef0 0 90%,#fff 0) 0 100%/100% 48% no-repeat}}
  .sw-garbled{{background:
    repeating-linear-gradient(90deg,#9aa 0 3px,#111 3px 5px,#dde 5px 9px,#445 9px 13px),
    repeating-linear-gradient(0deg,#0006 0 2px,#fff2 2px 4px)}}
  .sw-other{{background:linear-gradient(90deg,#f0a,#fa0,#0fa,#0af)}}
  /* A band crossing a lit panel from top to bottom is what a real 7-inch
     board did when its pins were right and its frame geometry was not, and it
     is the one answer no still image can convey. */
  .sw-band i,.sw-rolling i{{height:38%;top:-40%;
    background:linear-gradient(#0000,#000d 40%,#000d 60%,#0000);
    animation:fleetSweep 2.2s linear infinite}}
  @keyframes fleetSweep{{from{{top:-40%}}to{{top:100%}}}}
  .sw-flash i,.sw-blink i,.sw-flicker i{{top:0;bottom:0;background:#0a0a0a}}
  .sw-flash i{{animation:fleetFlash 2s linear infinite}}
  @keyframes fleetFlash{{0%,9%{{opacity:0}}16%,100%{{opacity:1}}}}
  .sw-blink i{{animation:fleetBlink 1.1s steps(1,end) infinite}}
  @keyframes fleetBlink{{0%,49%{{opacity:0}}50%,100%{{opacity:1}}}}
  .sw-flicker i{{animation:fleetFlicker .45s steps(1,end) infinite}}
  @keyframes fleetFlicker{{0%,58%{{opacity:0}}59%,100%{{opacity:.7}}}}
  @media (prefers-reduced-motion:reduce){{
    .sw i{{animation:none}}
    .sw-band i,.sw-rolling i{{top:32%}}
    .sw-flash i,.sw-blink i,.sw-flicker i{{opacity:.5}}
  }}
  #qText{{font-weight:600;margin-top:6px}}
  #log{{font-family:"IBM Plex Mono",monospace;font-size:.78rem;line-height:1.5;
    background:var(--ground);border:1px solid var(--line);border-radius:3px;
    color:var(--ink-2);max-height:300px;overflow:auto;padding:12px;margin:16px 0 0;
    white-space:pre-wrap;word-break:break-word}}
  footer{{border-top:1px solid var(--line-2);margin-top:46px;padding-top:20px;
    color:var(--muted);font-size:.86rem}}
</style></head>
<body><div class="page">

<header class="top">
  <h1 id="pageHead">Install the panel software</h1>
  <nav id="languages" aria-label="Language"><a id="languageEn" lang="en" hreflang="en" href="?lang=en">English</a><a id="languageDe" lang="de" hreflang="de" href="?lang=de">Deutsch</a></nav>
  <p class="hint" id="languageSaid" role="status" hidden></p>
</header>

<script>window.FLEET = {data};</script>

{flow}

<footer>
  {fleet}
  <details id="boardFiles" lang="en"><summary>The {n_boards} board files ({n_unknown} still to be identified)</summary>
  <p>Fields marked <span class="tag">unverified</span> were inferred from the SKU.</p>
  <div class="boards">
{cards}
  </div>
  <p>Built from <code>boards/*.yml</code> on every push to <code>main</code>.
  Correcting a board is an edit to its file — this page, the manifests and the
  build matrix all follow from it. Probe images for {families}; panel
  application for {next_families}.</p></details>
</footer>

{js}

</div></body></html>
"""

ROOT_PAGE = """<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="robots" content="noindex,nofollow">
<title></title>
<style>html,body{background:#0e1218;color:#0e1218;margin:0;height:100%}</style>
</head><body></body></html>
"""


if __name__ == "__main__":
    # One flag, because this file grew a second job: reading a built image.
    # It is the same code the page assembly runs, so a build job can refuse an
    # empty set at the point it is built rather than after it is published.
    if sys.argv[1:2] in (["-h"], ["--help"]):
        sys.exit(print("usage: mksite.py [OUT] [--identify-api URL] [--debug] [--every-image]  write the pages and manifests "
                       "into OUT (default: site); URL is the identify service (WEB-25); --debug adds the bring-up "
                       "console (log, command box, pin map) to the flashing page, never for a publish (WEB-35); "
                       "--every-image refuses a site without a first flash for every published chip and class (WEB-39); "
                       "--no-board-pages writes no page per board and no link to one\n"
                       "       mksite.py --inspect APP.BIN [MAP] [--target T]  what a built "
                       "image carries, and whether it fits"))
    if len(sys.argv) > 1 and sys.argv[1] == "--inspect":
        sys.exit(cmd_inspect(sys.argv[2:]))
    main()