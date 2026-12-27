#!/usr/bin/env python3
"""Is everything the published site should hold there? One line per missing or broken thing; exit 1 on any.

    python3 tools/sitecheck.py SITE_DIR          # the tree the pages job is about to push
    python3 tools/sitecheck.py --url BASE_URL    # a published site, e.g. https://lumilang.ai/firmware

Checked: every page; a board page for every board the install page lists (boards/index.json, WEB-38) and its internal links; every manifest the pages name parses, and each part it names exists with a plausible size at
the offset its flasher_args.json gives; a probe image per chip the probe job builds and a panel image per target;
firmware.json's images, and an entry for every published target that updates itself; every script, stylesheet, link and module import a page names resolves (external ones by
HTTP); no page or script loads a script from another origin; only the one install page installs boards. It reads files by name, so a published site is checked
the same way as a local tree, except that a local one has every page and script of the tree read for that.

@req WEB-16
@req WEB-36
@req SEC-34
"""
import argparse
import html.parser
import json
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import mksite  # noqa: E402 - the writer's own names: slug, chip families, class targets

HIDDEN = mksite.SLUG
# build.yml's probe matrix and the panel job's flash-parts directories besides the class images.
PROBE_TARGETS = ("esp32", "esp32c3", "esp32s3", "esp32p4")
PANEL_TARGETS = ("esp32s3", "esp32s3-dev", "esp32p4")
INSTALL_PAGE = "install/index.html"
PAGES = ("index.html", "robots.txt", f"{HIDDEN}/index.html", INSTALL_PAGE, "boards/index.html", "support/expired/index.html",
         f"{HIDDEN}/sim/index.html", f"{HIDDEN}/sim/render.wasm", f"{HIDDEN}/docs/index.html")
MANIFESTS = (f"{HIDDEN}/probe-manifest.json", f"{HIDDEN}/first-manifest.json", f"{HIDDEN}/panel-manifest.json",
             f"{HIDDEN}/panel-dev-manifest.json")
OTA = f"{HIDDEN}/firmware/firmware.json"
DATA = re.compile(r"window\.FLEET = (\{.*?\});</script>", re.S)
MODULE_IMPORT = re.compile(r"""(?:\bfrom|\bimport)\s*\(?\s*["'](\.{1,2}/[^"']+)["']""")
OTHER_ORIGIN = re.compile(r"\s*(?:[a-z][a-z0-9+.-]*:|//)", re.I)
FOREIGN_IMPORT = re.compile(r"""(?:\bfrom\s*|\bimport\s*\(?\s*|\bimportScripts\s*\(\s*)["']((?:https?:)?//[^"'\s]+)["']""")
# What installs a board: a flasher or a flash manifest, or a serial port that is sent settings. The store page's `follow` line is neither.
FLASHES = re.compile(r"\bESPLoader\b|esp-web-(?:tools|install-button)|\b(?:first|probe|panel)(?:-dev)?-manifest\.json")
OPENS_SERIAL = re.compile(r"\brequestPort\b|\bnavigator\s*(?:\?\.\s*|\.\s*|\[\s*['\"])serial\b")
SENDS_SETTINGS = re.compile(r"['\"`](?:setup|wifi|keep) ")
SCRIPTED = (".html", ".js", ".mjs")
IMAGE_MAGIC = 0xE9
MINIMUM_APP_BYTES = 64 * 1024
MERGED_BOOTLOADER = {"ESP32": 0x1000, "ESP32-P4": 0x2000}


class Site:
    """Files by site-relative path, from a directory or a base URL; None when absent."""

    def __init__(self, where):
        self.where, self.cache = where, {}
        self.remote = where.startswith(("http://", "https://"))

    def read(self, relative):
        if relative not in self.cache:
            self.cache[relative] = fetch(self.where.rstrip("/") + "/" + relative) if self.remote else local(Path(self.where) / relative)
        return self.cache[relative]


def local(path):
    return path.read_bytes() if path.is_file() else None


def fetch(url, attempts=3):
    """The body at `url`, or None once every attempt failed: a CDN drops a request now and then."""
    request = urllib.request.Request(url, headers={"User-Agent": "LumiLang sitecheck"})
    for attempt in range(attempts):
        try:
            with urllib.request.urlopen(request, timeout=60) as response:
                return response.read()
        except urllib.error.HTTPError as error:
            if error.code == 404:
                return None
        except (urllib.error.URLError, TimeoutError, ConnectionError):
            pass
        time.sleep(2 * (attempt + 1))
    return None


def joined(base, reference):
    """`reference` as a site-relative path from the page or manifest at `base`; a directory reads its index.html."""
    path = urllib.parse.urljoin("/" + base, urllib.parse.urlsplit(reference).path)
    path = path.lstrip("/")
    return path + "index.html" if path.endswith("/") or not path else path


class References(html.parser.HTMLParser):
    """What a page loads or links (src/href/manifest attributes, import-map targets), where its scripts come from, and the scripts written into it."""

    SKIP_RELATIONS = {"preconnect", "dns-prefetch"}

    def __init__(self):
        super().__init__()
        self.found, self.scripts, self.inline, self.kind = [], [], [], None

    def handle_starttag(self, tag, attrs):  # namecheck: ok HTMLParser names it
        named = dict(attrs)
        if tag == "script":
            self.kind = None if named.get("src") else named.get("type") or "script"
            self.scripts += [named["src"]] if named.get("src") else []
        elif tag == "link" and (named.get("rel") == "modulepreload" or named.get("as") == "script"):
            self.scripts.append(named.get("href") or "")
        if tag == "link" and self.SKIP_RELATIONS & set((named.get("rel") or "").split()):
            return
        self.found += [named[key] for key in ("src", "href", "manifest") if named.get(key)]

    def handle_endtag(self, tag):  # namecheck: ok HTMLParser names it
        if tag == "script":
            self.kind = None

    def handle_data(self, data):  # namecheck: ok HTMLParser names it
        if self.kind:
            self.inline.append(data)
        if self.kind == "importmap":
            maps = json.loads(data)
            self.found += list(maps.get("imports", {}).values())
            self.scripts += [address for mapping in [maps.get("imports", {}), *maps.get("scopes", {}).values()] for address in mapping.values()]


def foreign_scripts(name, text):
    """Every script the page or script `name` loads from another origin."""
    loaded = []
    if name.endswith(".html"):
        page = References()
        page.feed(text)
        loaded = [address for address in page.scripts if OTHER_ORIGIN.match(address)]
        text = "\n".join(page.inline)
    return loaded + FOREIGN_IMPORT.findall(text)


def scripted_files(site):
    """Every page and script of a local tree; of a remote site, which cannot be listed, those the checks have read."""
    root = None if site.remote else Path(site.where)
    names = list(site.cache) if root is None else sorted(path.relative_to(root).as_posix() for path in root.rglob("*") if path.is_file())
    return [name for name in names if name.endswith(SCRIPTED)]


def check_scripts(site, problems):
    """No script from another origin in any page or script: all of a local tree, else every file the checks above read."""
    for name in scripted_files(site):
        body = site.read(name)
        if body is not None:
            problems += [f"{name}: loads a script from another origin: {address}" for address in foreign_scripts(name, body.decode(errors="replace"))]


def installs_boards(name, text):
    """Whether the page or script `name` does; a page's prose may name a flasher, its tags and scripts may not."""
    if name.endswith(".html"):
        page = References()
        page.feed(text)
        text = "\n".join(page.inline + re.findall(r"<[a-z][^>]*>", text))
    return bool(FLASHES.search(text) or OPENS_SERIAL.search(text) and SENDS_SETTINGS.search(text))


def check_one_install_page(site, problems):
    """Only the install page and its copy under the slug install a board, so no second page can miss a fix. @req WEB-16"""
    install_page = site.read(INSTALL_PAGE)
    for name in scripted_files(site):
        body = site.read(name)
        copy = name in (INSTALL_PAGE, f"{HIDDEN}/index.html") and body == install_page
        if body is not None and not copy and "/third-party/" not in name and installs_boards(name, body.decode(errors="replace")):
            problems.append(f"{name}: a second page that installs boards; {INSTALL_PAGE} is the only one")


def references(text):
    parser = References()
    parser.feed(text)
    return [reference for reference in parser.found if not reference.startswith(("#", "data:", "mailto:", "javascript:", "blob:"))]


def check_links(site, page, text, problems, seen):
    foreign = set(foreign_scripts(page, text))   # check_scripts names these; they are not fetched
    for reference in (reference for reference in references(text) if reference not in foreign):
        if reference.startswith(("http://", "https://")):
            if reference not in seen and fetch(reference) is None:
                problems.append(f"{page}: {reference} does not load")
            seen.add(reference)
        else:
            check_module(site, page, joined(page, reference), problems, seen)


def check_module(site, page, relative, problems, seen):
    """An internal file a page names, and for a script every relative module it imports."""
    if relative in seen:
        return
    seen.add(relative)
    body = site.read(relative)
    if body is None:
        problems.append(f"{page}: {relative} is missing")
    elif relative.endswith((".js", ".mjs")):
        for reference in MODULE_IMPORT.findall(body.decode(errors="replace")):
            check_module(site, relative, joined(relative, reference), problems, seen)


def page_manifests(text):
    """Every manifest a page's data names, and installable boards with none.

    Boards carry `manifest`/`devManifest`; ids in `installable`/`dev` have theirs named as the page's boardOf() does (WEB-33).
    """
    match = DATA.search(text)
    data = json.loads(match.group(1)) if match else {}
    found = [f"install-{board}.json" for board in data.get("installable", [])]
    found += [f"install-{board}-dev.json" for board in data.get("dev", [])]
    unnamed = []
    for board in data.get("boards", []):
        found += [board[key] for key in ("manifest", "devManifest") if isinstance(board.get(key), str)]
        if board.get("status") in ("ready", "builtin") and not board.get("manifest"):
            unnamed.append(board.get("id"))
    return found, unnamed


def part_problem(name, body, offset, next_offset, magic_at=0):
    """Why one flashed part is implausible, or None."""
    if body is None:
        return "is missing"
    size = len(body)
    if next_offset is not None and offset + size > next_offset:
        return f"overruns the next part at {next_offset:#x}"
    if name.endswith("partition-table.bin"):
        return None if size == 3072 and body[:2] == b"\xaa\x50" else f"is not a partition table ({size} bytes)"
    if name.endswith(("ota_data_initial.bin", "/otadata.bin")):
        return None if size == 8192 else f"is {size} bytes, not 8192"
    if size <= magic_at or body[magic_at] != IMAGE_MAGIC:
        return f"has no ESP image at {magic_at:#x}"
    floor = 4096 if "bootloader" in name else MINIMUM_APP_BYTES
    return None if size >= floor else f"is {size} bytes, under {floor}"


def check_parts(site, where, build, problems):
    parts = sorted(build.get("parts") or [], key=lambda part: part.get("offset", 0))
    if not parts:
        problems.append(f"{where}: {build.get('chipFamily')} names no parts")
    # A merged image starts with the chip's bootloader, which ESP32 and ESP32-P4 place past 0x0.
    merged_magic = MERGED_BOOTLOADER.get(build.get("chipFamily"), 0) if len(parts) == 1 else 0
    for index, part in enumerate(parts):
        following = parts[index + 1]["offset"] if index + 1 < len(parts) else None
        relative = joined(where, part["path"])
        why = part_problem(relative, site.read(relative), part["offset"], following, merged_magic)
        if why:
            problems.append(f"{where}: {relative} at {part['offset']:#x} {why}")
    directory = re.match(r"firmware/([^/]+)/", parts[0]["path"]) if parts else None
    if directory and "flash" not in build:   # a first flash (WEB-39) is composed across directories; mksite checks its spans
        check_offsets(site, where, directory.group(1), parts, problems)


def check_offsets(site, where, build_name, parts, problems):
    """The manifest's parts are exactly the flash_files of the build they come from, as the pages job published it."""
    arguments_path = f"{HIDDEN}/firmware/{build_name}/flasher_args.json"
    flasher_arguments = site.read(arguments_path)
    if flasher_arguments is None:
        problems.append(f"{where}: {arguments_path} is missing")
        return
    built = {int(offset, 16): f"firmware/{build_name}/{relative}" for offset, relative in json.loads(flasher_arguments)["flash_files"].items()}
    named = {part["offset"]: part["path"] for part in parts}
    if built != named:
        problems.append(f"{where}: parts {sorted((hex(offset), path) for offset, path in named.items())} are not "
                        f"{arguments_path}'s {sorted((hex(offset), path) for offset, path in built.items())}")


def check_manifest(site, relative, problems):
    """Returns the chip families the manifest offers."""
    body = site.read(relative)
    if body is None:
        problems.append(f"{relative} is missing")
        return set()
    try:
        builds = json.loads(body)["builds"]
    except (ValueError, KeyError, TypeError) as error:
        problems.append(f"{relative} does not parse as a manifest: {error}")
        return set()
    if not builds:
        problems.append(f"{relative} offers no build")
    for build in builds:
        check_parts(site, relative, build, problems)
    return {build.get("chipFamily") for build in builds}


def probe_classes():
    """The class targets with a probe of their own: those booting only some revisions of their chip (HW-208)."""
    return [target for target, record in mksite.class_targets().items() if record.get("chip_revisions")]


def check_images(site, families, problems):
    """A probe per chip the probe job builds; a panel per target; the OTA manifest's images."""
    for target in PROBE_TARGETS:
        if mksite.CHIP_FAMILY[target] not in families.get(f"{HIDDEN}/probe-manifest.json", set()):
            problems.append(f"{HIDDEN}/probe-manifest.json offers no probe for {target}")
    offered = json.loads(site.read(f"{HIDDEN}/probe-manifest.json") or b"{}").get("builds", [])
    for target in probe_classes():   # @req HW-208 - a revision class's own probe: its chip's does not boot it
        if not any(build.get("class") == target for build in offered):
            problems.append(f"{HIDDEN}/probe-manifest.json offers no probe for {target}")
    for target in (*PANEL_TARGETS, *mksite.class_targets()):
        directory = f"{HIDDEN}/firmware/panel-{target}"
        flasher_arguments = site.read(directory + "/flasher_args.json")
        if flasher_arguments is None:
            problems.append(f"{directory}/flasher_args.json is missing: no panel image for {target}")
            continue
        build = {"chipFamily": target, "parts": [{"path": f"firmware/panel-{target}/{relative}", "offset": int(offset, 16)}
                                                 for offset, relative in json.loads(flasher_arguments)["flash_files"].items()]}
        check_parts(site, f"{HIDDEN}/panel-{target}", build, problems)
    check_ota(site, problems)


def check_ota(site, problems):
    body = site.read(OTA)
    if body is None:
        problems.append(f"{OTA} is missing")
        return
    manifest = json.loads(body.split(b"\nsig ")[0])   # the JSON before mksite's signature line
    problems += [f"{OTA} offers no update for {target}" for target in mksite.missing_updates(manifest)]
    entries = [manifest, *manifest.get("chips", {}).values()]
    urls = {entry.get("url") for entry in entries}
    urls |= {image.get("url") for entry in entries for image in entry.get("images", [])}
    for url in urls - {None}:
        image = site.read(joined(OTA, url))
        if image is None or len(image) < MINIMUM_APP_BYTES or image[0] != IMAGE_MAGIC:
            problems.append(f"{OTA}: {url} is missing or not an app image")


def check_board_pages(site, problems, seen):
    """Every listed board has its page, the index links it, and each page's internal links resolve. @req WEB-38"""
    listed, index = site.read("boards/index.json"), site.read("boards/index.html")
    if listed is None or index is None:
        problems.append("boards/index.json or boards/index.html is missing")
        return
    ids = json.loads(listed)
    if not ids:
        problems.append("boards/index.json lists no board")
    linked = set(references(index.decode(errors="replace")))
    for board in ids:
        page = f"boards/{board}/index.html"
        body = site.read(page)
        if body is None:
            problems.append(f"{page} is missing")
            continue
        if f"{board}/" not in linked:
            problems.append(f"boards/index.html does not link {board}")
        # Internal links only: a source link per board would be hundreds of fetches of upstream repositories.
        for reference in references(body.decode(errors="replace")):
            if not reference.startswith(("http://", "https://")):
                check_module(site, page, joined(page, reference), problems, seen)


def check(where):
    site, problems, seen, families = Site(where), [], set(), {}
    manifests = list(MANIFESTS)
    for page in PAGES:
        body = site.read(page)
        if body is None:
            problems.append(f"{page} is missing")
            continue
        if page.endswith(".html"):
            text = body.decode(errors="replace")
            check_links(site, page, text, problems, seen)
            named, unnamed = page_manifests(text)
            manifests += [joined(page, relative) for relative in named]
            problems += [f"{page}: {board} is installable and names no manifest" for board in unnamed]
    check_board_pages(site, problems, seen)
    for relative in dict.fromkeys(manifests):
        families[relative] = check_manifest(site, relative, problems)
    check_images(site, families, problems)
    check_scripts(site, problems)
    check_one_install_page(site, problems)
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__.strip().split("\n\n")[0])
    parser.add_argument("site", nargs="?", help="the generated site directory")
    parser.add_argument("--url", help="a published site's base URL instead")
    arguments = parser.parse_args()
    if bool(arguments.site) == bool(arguments.url):
        parser.error("give SITE_DIR or --url, one of them")
    where = arguments.url or arguments.site
    problems = check(where)
    for problem in problems:
        print("FAIL " + problem)
    print(f"sitecheck: {len(problems)} problem(s) in {where}")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
