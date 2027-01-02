#!/usr/bin/env python3
# @req OTA-5
# @req OTA-20
# @req PLG-5
# @req PLG-104
# @req PLG-105
# @req PLG-79
# @req PLG-108
# @req OTA-2
# @req OTA-18
"""
What the store publishes about an image, checked against the image.

tools/mkstore.py writes a channel per composed set, and panel_ota.c strcmps
the channel's `version` against esp_app_desc_t.version once a minute. Since
OTA-5 that string carries the build after the set - `<base>+<set>.<sha7>` from
CI, `.dev` from anywhere else - so the store has two ways to be wrong that a
green publish would hide: naming the arithmetic version (base+set) beside an
image that says more, which is every panel downloading the same image forever;
and filing the image under `<set>.<build>` instead of `<set>`, which is a
panel that cannot see itself in the catalogue.

Both are asked here with stand-in images, in a second, with no toolchain:

    python3 tools/test_store.py

The image is the smallest thing the image readers accept (tools/imagefixtures.py
owns that fixture), and the set is the first one plugin/store/store.json
offers that resolves, hashed by the composer itself - so the id under test is
the id CI would compute, not one written down here.

A third thing is asked directly against plugc, with no store in the loop at
all: that composing one set twice with two different builds - which is what
two commits differing only in panel/ look like to plugc, since it never reads
panel/'s tree to make this decision - moves the version while the set id
stays put (issue #54).
"""
import contextlib
import datetime
import functools
import hashlib
import http.server
import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "plugin"))
import plugc  # noqa: E402
import mkstore  # noqa: E402
from imagefixtures import SITE_SLUG, app_image, signed, throwaway_key  # noqa: E402

failures = []


def check(name, ok, detail=""):
    print(f"  {'ok  ' if ok else 'FAIL'}  {name}" + (f"  - {detail}" if detail else ""))
    if not ok:
        failures.append(name)


@functools.lru_cache(maxsize=1)
def first_resolvable():
    """Name, resolved composition and target of the first set that resolves.

    Cached: three tests in this file now call it (directly or through
    first_resolvable_set()), and re-parsing store.json and re-running
    plugc.resolve() each time is repeated work for the same answer, not a
    fresh check - the store's contents do not change mid-run."""
    spec = json.loads(mkstore.STORE.read_text())
    for s in spec["sets"]:
        try:
            res = plugc.resolve(s["plugins"])
        except plugc.Refused:
            continue
        return s["name"], res, s["target"]
    raise SystemExit("no set in plugin/store/store.json resolves")


def first_resolvable_set():
    name, res, target = first_resolvable()
    return name, plugc.set_id(res, target)


def publish(images, require=None, follows=None):
    """mkstore on `images`; `follows`, when given, is filled with {set id: (the address the page sends as `follow`, the file the store wrote there)}."""
    with tempfile.TemporaryDirectory() as t:
        img = Path(t) / "img"
        img.mkdir()
        for name, version in images.items():
            (img / f"set-{name}.bin").write_bytes(
                version if isinstance(version, bytes) else app_image(version))
        out = Path(t) / "site"
        cmd = [sys.executable, str(ROOT / "tools" / "mkstore.py"), str(out),
               "--images", str(img)]
        if require:
            cmd += ["--require-set", require]
        r = subprocess.run(cmd, capture_output=True, text=True)
        channels = {}
        for f in (out / mkstore.SLUG / "sets").glob("*/firmware.json") \
                if (out / mkstore.SLUG / "sets").exists() else []:
            channels[f.parent.name] = mkstore.imagefacts.manifest_json(f.read_text())
        if follows is not None and (out / mkstore.SLUG / "catalogue.json").exists():
            for entry in json.loads((out / mkstore.SLUG / "catalogue.json").read_text())["sets"]:
                if entry.get("follow"):
                    follows[entry["set_id"]] = (entry["follow"], (out / mkstore.SLUG / entry["follow"].removeprefix(mkstore.ORIGIN)).is_file())
        return r, channels


def test_the_channel_names_what_the_image_says():
    name, sid = first_resolvable_set()
    base = plugc.base_version()
    for build in ("4dfa0c7", "dev"):
        version = f"{base}+{sid}.{build}"
        r, channels = publish({sid: version}, require=sid)
        check(f"a store with a .{build} image of {name} ({sid}) publishes",
              r.returncode == 0,
              "" if r.returncode == 0 else (r.stderr or r.stdout).strip()[-300:])
        if r.returncode != 0:
            continue
        check(f"the channel names the image's own version, build included "
              f"({version})", channels.get(sid, {}).get("version") == version,
              str(channels.get(sid, {}).get("version")))
        check("and the channel is filed under the set alone",
              sid in channels and f"{sid}.{build}" not in channels,
              ", ".join(sorted(channels)))


def test_a_dev_board_gets_the_dev_image():
    """OTA-2: the channel names one image per key; the release one stays `url`."""
    sys.path.insert(0, str(ROOT / "tools"))
    name, sid = first_resolvable_set()
    app = app_image(f"{plugc.base_version()}+{sid}.4dfa0c7")
    with tempfile.TemporaryDirectory() as scratch:
        os.environ[plugc.SIGN_ENV] = throwaway_key(scratch)   # @req OTA-7: a channel of signed images is signed
        try:
            result, channels = publish({sid: signed(app, 1), f"{sid}-dev": signed(app, 2)}, require=sid)
        finally:
            os.environ.pop(plugc.SIGN_ENV)
    channel = channels.get(sid, {})
    keys = {image["key"]: image["url"] for image in channel.get("images", [])}
    check("a set with a dev twin publishes", result.returncode == 0,
          (result.stderr or result.stdout).strip()[-300:])
    check("its channel names both keys' images",
          keys == {"release": f"../../img/{sid}.bin", "dev": f"../../img/{sid}-dev.bin"},
          str(channel))
    check("and the twin is no set of its own", f"{sid}-dev" not in channels,
          ", ".join(sorted(channels)))


def test_an_image_of_another_set_is_refused():
    name, sid = first_resolvable_set()
    r, _ = publish({sid: f"{plugc.base_version()}+deadbeef.4dfa0c7"},
                   require=sid)
    check("an image composed as a different set is refused under this one",
          r.returncode != 0 and "deadbeef" in (r.stderr + r.stdout),
          (r.stderr or r.stdout).strip()[-200:])


def test_a_commit_that_only_touches_panel_moves_the_version():
    """OTA-5 exists because a commit to panel/ alone left the version - base
    plus set id - unchanged, so panel_ota.c's once-a-minute check saw
    nothing to install (issue #54). The set id answers "which plugins";
    PLUG_BUILD answers "which commit", and it is that second question the
    version has to move on. plugc never reads panel/'s tree to decide the
    build - only PLUG_BUILD, which CI sets from the commit sha - so two
    different values of it are exactly two commits differing only in
    panel/, as far as this code can tell."""
    name, res, target = first_resolvable()
    sid = plugc.set_id(res, target)
    with _plug_build("aaa1111"):
        first = plugc.image_version(res, target)
        second = plugc.image_version(res, target)
    with _plug_build("bbb2222"):
        third = plugc.image_version(res, target)
    check(f"composing {name} twice with the same build publishes the same "
          "version - no false-positive churn", first == second,
          f"{first!r} vs {second!r}")
    check("a different build - standing in for a commit that only touched "
          "panel/ - moves the version", first != third,
          f"{first!r} == {third!r}")
    check("but the set id the store keys channels on does not",
          first.rsplit(".", 1)[0] == third.rsplit(".", 1)[0] ==
          f"{plugc.base_version()}+{sid}",
          f"{first} / {third} / set {sid}")


def test_a_rebuild_with_another_build_configures_again():
    """OTA-5: the version is read at configure time, so a set tree configured for one build is made to configure
    again for another (the image kept the old version while plugc printed the new one), and left alone for its own."""
    with tempfile.TemporaryDirectory(prefix="restamp-") as scratch:
        setdir = Path(scratch)
        listfile = setdir / "components" / "plug" / "CMakeLists.txt"
        listfile.parent.mkdir(parents=True)
        listfile.write_text("")
        os.utime(listfile, (1, 1))
        (setdir / "build").mkdir()
        (setdir / "build" / "project_description.json").write_text(json.dumps({"project_version": "0.1.2+aa.abc1234"}))
        plugc.restamp_if_stale(setdir, "0.1.2+aa.abc1234")
        check("the build it was configured for leaves the tree alone", listfile.stat().st_mtime == 1)
        check("another build touches the set's CMake files",
              plugc.restamp_if_stale(setdir, "0.1.2+aa.def5678") == "0.1.2+aa.def5678" and listfile.stat().st_mtime > 1)
        check("a tree never configured is left to its first configure", plugc.restamp_if_stale(setdir / "none", "v") == "v")
        (setdir / "build" / "CMakeCache.txt").write_text("")
        plugc.restamp_if_stale(setdir, "0.1.2+aa.abc1234")
        check("a configure cut short (a cache and no build.ninja) is configured again", not (setdir / "build" / "CMakeCache.txt").exists())
        (setdir / "build" / "CMakeCache.txt").write_text("")
        (setdir / "build" / "build.ninja").write_text("")
        plugc.restamp_if_stale(setdir, "0.1.2+aa.abc1234")
        check("a configured tree keeps its cache", (setdir / "build" / "CMakeCache.txt").exists())


def _image(version):
    """A one-segment app image as esptool lays it out: header, the descriptor, checksum, appended SHA-256."""
    import hashlib
    desc = (0xABCD5432).to_bytes(4, "little") + bytes(12) + version.encode().ljust(32, b"\0") + bytes(208)
    data = desc + bytes(range(256)) * 3
    body = bytes([0xE9, 1]) + bytes(21) + b"\x01" + (0x3C000020).to_bytes(4, "little") + len(data).to_bytes(4, "little") + data
    checksum = 0xEF
    for byte in data:
        checksum ^= byte
    body += bytes(15 - len(body) % 16) + bytes([checksum])
    return body + hashlib.sha256(body).digest()


def test_a_new_build_is_stamped_into_the_built_image():
    """OTA-5: the build id is written into the linked image, its checksum and hash with it, so a new commit
    configures nothing; the result is byte for byte what esptool would have produced for that version."""
    with tempfile.TemporaryDirectory(prefix="stamp-") as scratch:
        app = Path(scratch) / "panel.bin"
        app.write_bytes(_image("0.1.2+aa.dev"))
        plugc.stamp_version(app, "0.1.2+aa.def5678")
        check("the stamped image is the one built with that version", app.read_bytes() == _image("0.1.2+aa.def5678"))
        built = _image("0.1.2+aa.dev")
        app.write_bytes(built + b"\xff" * (-len(built) % 4096) + b"\xe7\x02" + bytes(4094))
        plugc.stamp_version(app, "0.1.2+aa.def5678")
        check("a signature an earlier build left is dropped for sign() to add again", app.read_bytes() == _image("0.1.2+aa.def5678"))
        app.write_bytes(_image("0.1.2+aa.dev"))
        plugc.stamp_version(app, "0.1.2+aa.def5678", built=datetime.datetime(2026, 11, 4, 17, 20, 3, tzinfo=datetime.timezone.utc))
        stamped = app.read_bytes()
        check("the commit's date and time go into the descriptor, as __DATE__ and __TIME__ lay them out",
              stamped[plugc.DATE_FIELD].rstrip(b"\0") == b"Nov  4 2026" and stamped[plugc.TIME_FIELD].rstrip(b"\0") == b"17:20:03")
        check("the date and time stamp leaves the image valid: checksum and SHA-256 match",
              stamped[-32:] == hashlib.sha256(stamped[:-32]).digest()
              and functools.reduce(lambda total, byte: total ^ byte, stamped[32:32 + int.from_bytes(stamped[28:32], "little")], 0xEF) == stamped[-33])
        check("a commit this tree does not hold has no time, so the descriptor is left as built",
              plugc.commit_time("0000000000000000000000000000000000000000") is None)
        app.write_bytes(b"\x00" * 64)
        try:
            plugc.stamp_version(app, "v")
            refused = False
        except plugc.Refused:
            refused = True
        check("a file that is no app image is refused, not stamped", refused)


def _set_variable(name, value):
    """Environment variable `name` to `value`, or unset for None."""
    if value is None:
        os.environ.pop(name, None)
    else:
        os.environ[name] = value


@contextlib.contextmanager
def _environment_variable(name, value):
    """`name` set to `value` (None: unset) for the block, then put back."""
    old = os.environ.get(name)
    _set_variable(name, value)
    try:
        yield
    finally:
        _set_variable(name, old)


def _plug_build(value):
    """PLUG_BUILD set to `value` (None: unset) for the block, then put back."""
    return _environment_variable("PLUG_BUILD", value)


class _QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *_):
        pass


@contextlib.contextmanager
def _published_site(files):
    """`files` (name: bytes) served over loopback HTTP; yields the site's base url."""
    with tempfile.TemporaryDirectory(prefix="floor-") as root:
        for name, data in files.items():
            Path(root, name).write_bytes(data)
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(_QuietHandler, directory=root))
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            yield f"http://127.0.0.1:{server.server_address[1]}/"
        finally:
            server.shutdown()
            server.server_close()


def test_a_signed_build_not_above_the_published_one_is_refused():
    """OTA-2: a numbered signed build at or below the newest image the published manifest names is refused before it
    is signed, so a renamed workflow's restarted run count fails CI instead of every panel refusing the update."""
    manifest = json.dumps({"version": "0.1.0+aa.b", "url": "panel-ota-esp32s3.bin",
                           "chips": {"esp32p4": {"version": "0.1.0+bb.b", "url": "panel-ota-esp32p4.bin"}}}) + "\nsig 00\n"
    site = {"firmware.json": manifest.encode(), "panel-ota-esp32s3.bin": app_image(number=500),
            "panel-ota-esp32p4.bin": app_image(number=700), "lost.json": b'{"version": "x", "url": "gone.bin"}',
            "page.json": b"<html>"}

    def verdict(number, floor_url, key="throwaway-key-never-used"):
        environment = {} if floor_url is None else {plugc.FLOOR_VARIABLE: floor_url}
        with _environment_variable("PLUG_BUILD_NUMBER", str(number)):
            try:
                plugc.sign_both(Path("/nonexistent-set"), key, environment, "0.1.0+aa.b")
            except plugc.Refused as refused:
                return str(refused)
            except FileNotFoundError:
                pass   # stamping the absent image is the step after the floor
        return "past the floor"

    with socket.socket() as closed:
        closed.bind(("127.0.0.1", 0))
        unreachable = f"http://127.0.0.1:{closed.getsockname()[1]}/firmware.json"
    with _published_site(site) as base:
        published = base + "firmware.json"
        check("a build below the newest chip's image is refused, naming it", "not above 700" in verdict(650, published))
        check("a build equal to it is refused", "not above 700" in verdict(700, published))
        check("a build above it goes on to be signed", verdict(701, published) == "past the floor")
        check("an unsigned build is not held to it", verdict(1, published, key="") == "past the floor")
        check("a numbered signed build with no manifest to outnumber is refused", plugc.FLOOR_VARIABLE in verdict(701, None))
        check("a site that never published lets the build go ahead", verdict(1, base + "never.json") == "past the floor")
        check("an image the manifest names but the site lacks is refused", "gone.bin" in verdict(701, base + "lost.json"))
        check("a page that is no manifest is refused", "not an update manifest" in verdict(701, base + "page.json"))
    refused = verdict(701, unreachable)
    check("an unreachable site is refused, naming the error", "cannot read" in refused and "Connection refused" in refused, refused)


def test_a_shipped_set_without_lumilang_remote_is_refused():
    """PLG-100: the composer refuses a stamped build - the one CI publishes -
    and the store refuses a row for a shipping target, without lumilang-remote;
    both pass with it, and neither holds a `.dev` build or the bench target
    to it. Asked on a set composed without it, so the refusal has been seen
    to fire rather than inferred from a green on the shipped set."""
    def rows(ids, target):
        return {"sets": [{"name": "t", "target": target, "plugins": ids}]}
    without, with_it = ["launcher", "mqtt-link"], ["launcher", "mqtt-link", "lumilang-remote"]
    composer = (plugc.refuse_unshippable, plugc.Refused)
    store = (mkstore.check_sets_shippable, mkstore.Broken)
    cases = [
        ("abc1234", composer, plugc.resolve(without), True,
         "a stamped build without lumilang-remote is refused by the composer"),
        ("abc1234", composer, plugc.resolve(with_it), False, "and passes with it"),
        (None, composer, plugc.resolve(without), False, "a .dev build is not held to it"),
        (None, store, rows(without, "esp32s3"), True,
         "a store row for a shipping target without lumilang-remote is refused"),
        (None, store, rows(with_it, "esp32s3"), False, "and the row passes with it"),
        (None, store, rows(["launcher"], "esp32c3"), False,
         "the bench target's rows are not held to it"),
    ]
    for build, (fn, exc), arg, refused, name in cases:
        why = None
        with _plug_build(build):
            try:
                fn(arg)
            except exc as e:
                why = str(e)
        ok = ("lumilang-remote" in (why or "")) if refused else why is None
        check(name, ok, why or "returned")


def test_a_hardware_grant_is_compiled_and_shown():
    """PLG-104/105/110: a manifest's `hardware` grant becomes plugin_set.c's tables and the store card's words, and a
    grant whose capability the plugin does not require is refused rather than compiled unenforced."""
    sensor = {"id": "sensor-echo", "requires": [{"cap": "i2c", "range": "^0.1.0"}, {"cap": "uart", "range": "^0.1.0"}],
              "hardware": {"i2c": {"bus": 0, "addresses": ["0x44"]}, "uart": {"port": 0, "baud_max": 115200, "rx_ring": 256}}}
    plugs, components = [sensor], {"cap_i2c", "cap_uart"}
    lines = "\n".join(plugc.hardware_grants(plugs, components))
    check("the i2c grant is compiled", '{"sensor-echo", 0, 1, {0x44}},' in lines, lines)
    check("the uart grant is compiled", '{"sensor-echo", 0, 115200, 256},' in lines, lines)
    words = mkstore.hardware_text(sensor["hardware"])
    check("the store says what it may open",
          words == "I2C bus 0 at 0x44; UART 0 up to 115200 baud, a 256-byte receive ring", words)
    check("a plugin with no grant shows none", mkstore.hardware_text(None) is None)
    ungranted = dict(plugs[0], requires=[need for need in plugs[0]["requires"] if need["cap"] != "uart"])
    why = None
    try:
        plugc.hardware_grants([ungranted], components)
    except plugc.Refused as refusal:
        why = str(refusal)
    check("a grant without its capability is refused", why is not None and "hardware.uart" in why, why or "returned")
    ble = {"target": "ATC_*", "services": ["181a", "180f"]}
    connecting = dict(plugs[0], hardware={"ble": ble}, requires=[{"cap": "ble", "range": "^0.2.0"}])
    lines = "\n".join(plugc.hardware_grants([connecting], {"cap_ble"}))
    check("a BLE grant is compiled as the text cap_ble_grant_parse reads (PLG-110)",
          'const cap_ble_grant_entry_t ble_grants[] = {' in lines and '{"sensor-echo", "ATC_*/181a,180f"},' in lines,
          lines)
    words = mkstore.hardware_text({"ble": ble})
    check("and the store names the device and its services", words == "BLE device ATC_*, services 181a, 180f", words)
    two = [{"port": 0, "baud_max": 256000, "rx_ring": 1024}, {"port": 1, "baud_max": 115200, "rx_ring": 512}]
    lines = "\n".join(plugc.hardware_grants([dict(plugs[0], hardware={"uart": two})], components))
    check("a list grants each of its ports (PLG-105)",
          '{"sensor-echo", 0, 256000, 1024},' in lines and '{"sensor-echo", 1, 115200, 512},' in lines
          and "uart_grant_count = 2" in lines, lines)
    words = mkstore.hardware_text({"uart": two})
    check("and the store names both", words == "UART 0 up to 256000 baud, a 1024-byte receive ring; "
                                              "UART 1 up to 115200 baud, a 512-byte receive ring", words)
    why = None
    try:
        plugc.hardware_grants([dict(plugs[0], hardware={"uart": [two[0], dict(two[1], port=0)]})], components)
    except plugc.Refused as refusal:
        why = str(refusal)
    check("a port granted twice is refused", why is not None and "twice" in why, why or "returned")


def test_the_page_follow_address_is_served_and_accepted():
    """OTA-20: `follow <url>` pins a panel to the page's address; it must be inside the store origin compiled into the panel,
    within the 240 bytes the pin is stored in, free of `..`, and a manifest the store wrote, or the pin answers 404."""
    name, set_id = first_resolvable_set()
    follows = {}
    result, _ = publish({set_id: f"{plugc.base_version()}+{set_id}.4dfa0c7"}, require=set_id, follows=follows)
    address, written = follows.get(set_id, ("", False))
    header = (ROOT / "panel" / "main" / "store_url.h").read_text()
    check(f"the store publishes {name} ({set_id})", result.returncode == 0, (result.stderr or result.stdout).strip()[-300:])
    check("its follow address is under the origin the build setting compiles in", address.startswith(mkstore.ORIGIN), address)
    check("and a host build's origin is store_url.h's", f'"{mkstore.TEST_STORE_ORIGIN}"' in header, mkstore.TEST_STORE_ORIGIN)
    check("is https, under 240 bytes and has no `..`", address.startswith("https://") and len(address) < 240 and ".." not in address, address)
    check("and names the manifest file the store wrote", written, address)


def test_the_development_channel_is_the_default_manifest():
    """OTA-18: the one fixed development manifest the channel option adds is the address panel_ota.c already follows by
    default, which sits under the firmware site the installer publishes; three copies of one address, compared."""
    header = (ROOT / "panel" / "main" / "store_url.h").read_text()
    site = (header.split("#else", 2)[2].split("PANEL_FW_ORIGIN", 1)[1].split('"')[1]
            if "PANEL_FW_ORIGIN" in header else "")
    ota = (ROOT / "panel" / "main" / "panel_ota.c").read_text()
    check("the development manifest is the firmware site's firmware.json", '#define PANEL_DEV_MANIFEST PANEL_FW_ORIGIN "firmware/firmware.json"' in header)
    check("under the slug the firmware site is published at", site.endswith(f"/{SITE_SLUG}/"), site)
    check("and panel_ota.c's default is that address", '#define DEFAULT_MANIFEST PANEL_FW_ORIGIN "firmware/firmware.json"' in ota)


def _write(path, obj):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(obj))


def _assert_duplicate_refused(name, dup_key, write_pair):
    """Point plugc at a scratch tree, write_pair() a colliding manifest
    pair into it, and check plugc.load() refuses naming `dup_key`. Shared
    by both cases below so the PLUGINS/CAPS monkeypatch and its restore
    live in exactly one place - two hand-written copies of this is how one
    of them ends up restoring the wrong attribute unnoticed."""
    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        old_plugins, old_caps = plugc.PLUGINS, plugc.CAPS
        plugc.PLUGINS, plugc.CAPS = t / "plugins", t / "caps"
        try:
            write_pair(t)
            plugc.load()
            check(name, False, "load() returned instead of raising")
        except plugc.Refused as e:
            check(name, dup_key in str(e), str(e))
        finally:
            plugc.PLUGINS, plugc.CAPS = old_plugins, old_caps


def test_a_duplicate_plugin_id_or_capability_name_is_refused():
    """plugc.load() reads plugin/plugins/*/plugin.json and
    plugin/caps/*/capability.json into dicts keyed by id and by name. Two
    sources claiming the same key used to be decided by glob order, not by
    anyone's intent, silently: the composer's own resolution, the generated
    set plug_find() searches on a real board, and this file's own catalogue
    would each have kept whichever manifest sorted last and dropped the
    other with no signal. Built here rather than against the real tree -
    the real tree has no duplicate to exercise, by construction, and should
    not grow one just to be a fixture."""
    def two_plugins(t):
        _write(t / "plugins" / "a" / "plugin.json", {"id": "dup", "version": "0.1.0"})
        _write(t / "plugins" / "b" / "plugin.json", {"id": "dup", "version": "0.1.0"})

    def two_caps(t):
        cap = {"name": "dup.cap", "version": "1.0.0", "component": "x",
               "header": "x.h", "exposes": []}
        _write(t / "caps" / "a" / "capability.json", cap)
        _write(t / "caps" / "b" / "capability.json", cap)

    _assert_duplicate_refused(
        "two plugin.json files naming the same id are refused", "dup", two_plugins)
    _assert_duplicate_refused(
        "two capability.json files naming the same capability are refused",
        "dup.cap", two_caps)

    # And the real tree, unpatched, still loads clean - the point of the
    # check above is a refusal on a deliberately broken fixture, not a
    # standing refusal on this repo's own plugins.
    plugc.load()
    check("the real tree has no such collision", True)


def test_a_python_app_is_listed_as_pushed_and_experimental():
    """PLG-103: a python app is in the catalogue with what it needs, the panels whose PSRAM tier carries
    python, its bytes and the experimental tag, and offers no compose checkbox, since no set holds it."""
    with tempfile.TemporaryDirectory() as scratch:
        catalogue = mkstore.build(Path(scratch))
        page = (Path(scratch) / mkstore.SLUG / "index.html").read_text()
    rows = {row["id"]: row for row in catalogue["plugins"]}
    app = rows.get("scarf-hare", {})
    check("scarf-hare is listed", app.get("state") == "listed", str(app.get("state")))
    check("as a pushed python app", app.get("kind") == "python" and app.get("install") == "pushed", str(app))
    check("marked experimental", "experimental" in app.get("tags", []), str(app.get("tags")))
    check("naming the panels that run it", "esp32s3" in app.get("runs_on", [])
          and "esp32c3" not in app.get("runs_on", []), str(app.get("runs_on")))
    check("with its bytes", app.get("bytes") == len(plugc.python_app_bytes("scarf-hare")), str(app.get("bytes")))
    check("and no compose checkbox", 'data-plugin="scarf-hare"' not in page)
    try:
        plugc.resolve(["scarf-hare"])
        check("plugc refuses to compose it", False, "it composed")
    except plugc.Refused as refusal:
        check("plugc refuses to compose it", "python app" in str(refusal), str(refusal))


def sonos_stored_and_lead():
    """The Sonos app's stored bytes, and the grant lead they must start with: its script's sha256. @req PLG-124"""
    stored = plugc.python_app_bytes("sonos-app")
    script = (plugc.python_apps()["sonos-app"]["dir"] / "sonos_app.py").read_text()
    return stored, b'{"hardware":{"network":"' + hashlib.sha256(script.encode()).hexdigest().encode() + b'"},"'


def test_an_app_requires_its_python():
    """PLG-209: a script with a coroutine, or a name an older panel lacks, adds python-1.1 to the row, whose name that
    panel then refuses; the word in a comment or a string does not. Such an app runs only where the session worker is."""
    base = {"kind": "python", "id": "x", "script": "x.py", "requires": [{"cap": "python", "range": "^0.1.0"}], "hardware": {"network": True}}
    with tempfile.TemporaryDirectory() as scratch:
        manifest = dict(base, dir=Path(scratch))
        for script, wants in (("async def go():\n    pass\n", True), ("import asyncio\n", True), ("import lumilang, time\n", True),
                              ("from calendar import timegm\n", True), ("from datetime import date\n", True), ("from lumilang import storage\n", True), ("import lumilang\nlumilang.storage['a'] = 1\n", True),
                              ("import lumilang\nlumilang.set(a='Ä'.casefold())\n", True), ("storage = {}\nstorage['a'] = 'casefold'\n", False),
                              ("import lumilang\nlumilang.json.stream('.a[]')\n", True), ("import lumilang\nWANTED = '.a[]'\nlumilang.json.stream(WANTED)\n", True), ("import lumilang\nopens = lumilang.json.stream\n", True), ("import lumilang\nlumilang.json.stream(['/a'])\nlumilang.xml.stream(P)\n", False),
                              ("# async\ntext = 'await time'\nimport lumilang, json\n", False)):
            (Path(scratch) / "x.py").write_text(script)
            wanted = ["python ^0.1.0", "python-net ^0.1.0"] + ["python-1.1 ^0.1.0"] * wants
            check(f"{script!r}: python-1.1 {'required' if wants else 'not required'}", mkstore.row_requires(manifest) == wanted, str(mkstore.row_requires(manifest)))
        (Path(scratch) / "x.py").write_text("import asyncio\n")
        shipped = sorted(app for app, its in plugc.python_apps().items() if "python-1.1" in plugc.python_needs(its))
        check("no shipped app from before asks for it, so each stays on the panels that run it", not shipped, str(shipped))
        check("the manifest's own version stands, in the row too", "python-1.4 ^0.1.0" in mkstore.row_requires(dict(manifest, python="1.4")), "")
        try:
            mkstore.row_requires(dict(manifest, python="one"))
            check("a version that is none is refused", False, "taken")
        except plugc.Refused as refusal:
            check("a version that is none is refused", "major.minor" in str(refusal), str(refusal))
        check("it runs where the session worker is", "esp32s3-4mb-quad" not in mkstore.python_runs_on(dict(manifest, hardware={}))
              and "esp32s3" in mkstore.python_runs_on(dict(manifest, hardware={})), "")


def test_the_sonos_app_is_listed_with_its_network_grant():
    """PLG-124, PLG-125: the Sonos app is listed beside Scarf Hare as a pushed python app; its stored bytes lead with the
    network grant, bound to its script's sha256, in the one shape python-host lends; its card names the grant; any other
    hardware key on a python app is refused at build time; apps.json carries it for the plugin-manager to install."""
    stored, lead = sonos_stored_and_lead()
    check("its bytes lead with the grant, the script's sha256", stored.startswith(lead), stored[:96].decode())
    check("scarf-hare's carry none", b'"hardware"' not in plugc.python_app_bytes("scarf-hare"))
    apps = plugc.python_apps()
    original = plugc.python_apps
    plugc.python_apps = lambda: {**apps, "sonos-app": dict(apps["sonos-app"], hardware={"network": True, "i2c": {"bus": 0, "addresses": ["0x29"]}})}
    try:
        plugc.python_app_bytes("sonos-app")
        check("a python app asking for more than the network is refused", False, "it was joined")
    except plugc.Refused as refusal:
        check("a python app asking for more than the network is refused, naming it", "i2c" in str(refusal), str(refusal))
    finally:
        plugc.python_apps = original
    with tempfile.TemporaryDirectory() as scratch:
        out = Path(scratch)
        catalogue = mkstore.build(out)
        listing = json.loads((out / mkstore.SLUG / "apps.json").read_text())
    row = next((row for row in catalogue["plugins"] if row["id"] == "sonos-app"), {})
    check("it is listed as a pushed python app", row.get("state") == "listed" and row.get("install") == "pushed", str(row.get("state")))
    check("its card names the network grant", "network" in (row.get("hardware") or "")
          and "network" in mkstore.plugin_card(row), str(row.get("hardware")))
    entry = next((app for app in listing["apps"] if app["id"] == "sonos-app"), {})
    check("apps.json offers it with its bytes", entry.get("bytes") == len(stored)
          and entry.get("sha256") == hashlib.sha256(stored).hexdigest(), str(entry))
    scarf = next((app for app in listing["apps"] if app["id"] == "scarf-hare"), {})
    check("it requires python-net beside python, so a panel without the worker never offers it",
          entry.get("requires") == ["python ^0.1.0", "python-net ^0.1.0"], str(entry.get("requires")))
    check("scarf-hare requires python alone, so older panels keep installing it",
          scarf.get("requires") == ["python ^0.1.0"], str(scarf.get("requires")))
    check("it runs only where the image class carries the worker (PLG-134), scarf-hare on the quad class too",
          entry.get("targets") == ["esp32p4", "esp32p4-rev3", "esp32s3", "esp32s3-4mb"] and "esp32s3-4mb-quad" in scarf.get("targets", []),
          f"{entry.get('targets')} / {scarf.get('targets')}")


# @req PLG-180
def test_the_world_globe_is_offered_where_python_runs():
    """PLG-180: the World globe's script only gives the drag key a value; the document's every turn adds that key, in
    degrees; apps.json offers it with no network grant on every class with PSRAM and python, and no other."""
    app = plugc.python_apps()["world-globe"]
    script = (app["dir"] / app["script"]).read_text()
    code = [line for line in script.splitlines() if line.strip() and not line.startswith("#")]
    check("its script is the one call that gives spin a value", code == ["import lumilang", "lumilang.set(spin=0)"], str(code))
    text = (app["dir"] / app["document"]).read_text()
    drag = json.loads(text)["root"].get("drag", {})
    check("a relative drag on the root writes spin, 0 to 360 and cyclic", drag.get("mode") == "relative"
          and {key: drag.get("x", {}).get(key) for key in ("set", "min", "max", "cyclic")} == {"set": "spin", "min": 0, "max": 360, "cyclic": True},
          str(drag))
    turns = re.findall(r"g\.uptime%60000\*0\.006([^}\"]*)", text)
    check("all six turns of the globe add spin to the clock's angle", len(turns) == 6 and all(turn.startswith("+spin") for turn in turns), str(turns))
    with tempfile.TemporaryDirectory() as scratch:
        mkstore.build(Path(scratch))
        listing = json.loads((Path(scratch) / mkstore.SLUG / "apps.json").read_text())
    entry = next((row for row in listing["apps"] if row["id"] == "world-globe"), {})
    check("apps.json asks for python alone: no network worker", entry.get("requires") == ["python ^0.1.0"], str(entry.get("requires")))
    check("it targets every class with PSRAM and python, none without", entry.get("targets") == mkstore.python_runs_on(app)
          and entry.get("targets") and all(plugc.target(name).get("psram_bytes", 0) > 0 for name in entry["targets"]), str(entry.get("targets")))


def test_python_host_reads_the_lead_plugc_writes():
    """PLG-124: python-host's parser (HEAD, NETWORK, a 64-hex digest, TAIL) matches the lead plugc writes byte for byte;
    a test string written by hand once agreed with a parser plugc never fed."""
    stored, lead = sonos_stored_and_lead()
    host = (mkstore.ROOT / "plugin" / "plugins" / "python-host" / "python_host.c").read_text()
    shape = re.search(r'HEAD\[\] = "(.*?)", NETWORK\[\] = "(.*?)", TAIL\[\] = "(.*?)";', host)
    expected = shape and (shape[1] + shape[2]).replace('\\"', '"').encode() + b"0" * 64 + shape[3].replace('\\"', '"').encode()
    written = stored[:len(lead)] if stored.startswith(lead) else b""
    check("python-host reads the lead exactly as plugc writes it",
          bool(expected) and len(written) == len(expected) and written[:23] == expected[:23] and written[-4:] == expected[-4:],
          f"{expected!r} vs {written!r}")


# @req PLG-181
def test_the_sailboat_is_offered_where_python_runs():
    """PLG-181: the Sailboat's script runs no code and its stored file fits python-host's bound; apps.json offers it
    with no network grant on every class with PSRAM and python, and no other."""
    app = plugc.python_apps()["sailboat"]
    script = (app["dir"] / app["script"]).read_text()
    code = [line for line in script.splitlines() if line.strip() and not line.startswith("#")]
    check("its script runs no code", code == [], str(code))
    bound = int(re.search(r"CAP_PYTHON_SOURCE_MAX\s+(\d+)u", (mkstore.ROOT / "plugin/caps/cap_python/include/cap_python.h").read_text())[1]) * 4
    check("its stored file is under python-host's document bound", len(plugc.python_app_bytes("sailboat")) < bound,
          f"{len(plugc.python_app_bytes('sailboat'))} of {bound} B")
    with tempfile.TemporaryDirectory() as scratch:
        mkstore.build(Path(scratch))
        listing = json.loads((Path(scratch) / mkstore.SLUG / "apps.json").read_text())
    entry = next((row for row in listing["apps"] if row["id"] == "sailboat"), {})
    check("apps.json asks for python alone: no network worker", entry.get("requires") == ["python ^0.1.0"], str(entry.get("requires")))
    check("it targets every class with PSRAM and python, none without", entry.get("targets") == mkstore.python_runs_on(app)
          and {"esp32s3", "esp32s3-4mb", "esp32s3-4mb-quad", "esp32p4"} <= set(entry["targets"])
          and all(plugc.target(name).get("psram_bytes", 0) > 0 for name in entry["targets"]), str(entry.get("targets")))


def test_a_psram_set_names_the_image_its_target_builds():
    """PLG-103: a PSRAM set's id and version are those of the image its target builds (python-host composed in),
    and it lists every python app; a no-PSRAM set resolves exactly as before and lists no app."""
    store = json.loads(mkstore.STORE.read_text())
    for row in store["sets"]:
        entry = mkstore.set_entry(row, {}, {})
        plain = plugc.set_id(plugc.resolve(row["plugins"]), row["target"])
        psram = plugc.target(row["target"]).get("psram_bytes", 0) > 0
        if psram:
            check(f"{row['name']} ({row['target']}) lists every python app", entry.get("apps") == sorted(name for name, app in plugc.python_apps().items() if not app.get("android_only")),
                  str(entry.get("apps")))
            check(f"{row['name']} names the image python-host is composed into", entry.get("set_id") != plain
                  and "python-host" in " ".join(entry["resolved"]["plugins"]), str(entry.get("set_id")))
        else:
            check(f"{row['name']} ({row['target']}) is unchanged and lists no app",
                  entry.get("set_id") == plain and "apps" not in entry, str(entry.get("apps")))


def test_an_esp32p4_channel_names_its_table_and_no_other_does():
    """OTA-11: a set channel for the P4 names the P4's table, so a P4 on the S3's table refuses it before any download;
    every other target's names none, as every channel did before."""
    store = json.loads(mkstore.STORE.read_text())
    entries = [entry for entry in (mkstore.set_entry(row, {}, {}) for row in store["sets"]) if entry.get("set_id")]
    tables = [(entry["target"], mkstore.channel(entry).get("table")) for entry in entries]
    check("every store row for the P4 names `esp32p4` and no other row names a table",
          ("esp32p4", "esp32p4") in tables and all(table == ("esp32p4" if target == "esp32p4" else None) for target, table in tables), str(tables))


def test_apps_json_is_bounded_and_matches_the_bundle_bytes():
    """PLG-79, PLG-126: apps.json lists the python app with the bytes and sha256 of its former file and of its bundle, the
    page points to the plugin-manager with no button, and verify() refuses each way an entry or a file can lie."""
    import hashlib
    with tempfile.TemporaryDirectory() as scratch:
        out = Path(scratch)
        catalogue = mkstore.build(out)
        hidden = out / mkstore.SLUG
        listing = json.loads((hidden / "apps.json").read_text())
        entry = next((app for app in listing["apps"] if app["id"] == "scarf-hare"), {})
        former, bundle = plugc.python_app_bytes("scarf-hare"), plugc.python_app_bundle("scarf-hare")
        packed = entry.get("bundle", {})
        check("apps.json lists scarf-hare with its former file's bytes and sha256",
              entry.get("bytes") == len(former) and entry.get("sha256") == hashlib.sha256(former).hexdigest(), str(entry))
        check("and its bundle's", packed.get("bytes") == len(bundle) and packed.get("sha256") == hashlib.sha256(bundle).hexdigest(), str(packed))
        check("the per-app files are the former form and the bundle",
              (hidden / entry.get("url", "x")).read_bytes() == former and (hidden / packed.get("url", "x")).read_bytes() == bundle)
        check("as a python row that names what it requires", entry.get("kind") == "python" and entry.get("requires"), str(entry))
        check("with targets", "esp32s3" in entry.get("targets", []), str(entry.get("targets")))
        page = (hidden / "index.html").read_text()
        check("the page sends the user to the panel", "Install from the panel's plugin-manager" in page)
        card = mkstore.plugin_card(next(row for row in catalogue["plugins"] if row["id"] == "scarf-hare"))
        check("and its card has no install button", "<button" not in card and "<input" not in card, card)
        mkstore.verify(out)

        apps_path = hidden / "apps.json"
        good = apps_path.read_text()
        former_path, bundle_path = hidden / entry["url"], hidden / packed["url"]

        def refused(name, words):
            try:
                mkstore.verify(out)
                check(name, False, "verify() passed")
            except mkstore.Broken as broken:
                check(name, words in str(broken), str(broken))
            apps_path.write_text(good)
            former_path.write_bytes(former)
            bundle_path.write_bytes(bundle)

        def listing_with(**changes):
            apps_path.write_text(json.dumps({"apps": [dict(entry, **changes)]}))

        apps_path.write_text(json.dumps({"apps": [{"kind": entry["kind"], **entry}]}))
        refused("an entry that does not start with its id is refused", "start with its id")
        for path, body, what in ((former_path, former, "former file"), (bundle_path, bundle, "bundle")):
            path.write_bytes(body + b" ")
            refused(f"a {what} of other length is refused", "says")
            path.write_bytes(body[:-1] + bytes([body[-1] ^ 1]))
            refused(f"a {what} of the same length and another hash is refused", "sha256")
        apps_path.write_text(json.dumps({"apps": [{key: value for key, value in entry.items() if key != "sha256"}]}))
        refused("an entry without a sha256 is refused", "sha256")
        listing_with(url="../../x")
        refused("a url leaving the store is refused", "inside the store")
        listing_with(bundle={key: value for key, value in packed.items() if key != "sha256"})
        refused("a bundle without its sha256 is refused (PLG-126)", "no bundle")
        other_former = former.replace(b"scarf_hare", b"scarf_hard", 1)
        former_path.write_bytes(other_former)
        listing_with(bytes=len(other_former), sha256=hashlib.sha256(other_former).hexdigest())
        refused("a former file that is not the app is refused (PLG-126)", "not the app's document")
        bundle_path.write_bytes(bundle[:-1])
        listing_with(bundle=dict(packed, bytes=len(bundle) - 1, sha256=hashlib.sha256(bundle[:-1]).hexdigest()))
        refused("a cut bundle whose row names its bytes and sha256 is refused (PLG-126)", "does not read back")
        other = mkstore.lumibundle.pack([mkstore.lumibundle.Entry("scarf_hare.py", "script", b"pass\n")])
        bundle_path.write_bytes(other)
        listing_with(bundle=dict(packed, bytes=len(other), sha256=hashlib.sha256(other).hexdigest()))
        refused("a whole bundle that is not the plugin's files is refused (PLG-126)", "not the plugin's")
        apps_path.unlink()
        refused("a store without apps.json is refused", "not written")


def test_a_native_row_is_signed_and_verify_checks_it():
    """PLG-108: a key signs exactly SIGNED_FIELDS of a non-python row; no key signs nothing; verify() refuses a bad sig, a bad shape, a tampered field."""
    with tempfile.TemporaryDirectory() as scratch:
        keys = []
        for name in ("a", "b"):
            path = Path(scratch) / f"{name}.pem"
            subprocess.run(["openssl", "genrsa", "-out", str(path), "3072"], check=True, capture_output=True)
            keys.append(path.read_text().strip())
        app = {"id": "demo", "kind": "wasm", "version": "1", "requires": ["display ^1"], "runs_on": ["esp32s3"],
               "bytes": 3, "sha256": "ab" * 32}
        row = mkstore.app_entry(app, keys[0])
        check("a key signs a wasm row with a 768-hex sig", bool(mkstore.SIGNATURE_PATTERN.fullmatch(row.get("sig", ""))), str(row.get("sig"))[:20])
        check("no key signs nothing", "sig" not in mkstore.app_entry(app))
        check("a python row stays unsigned even with a key", "sig" not in mkstore.app_entry(dict(app, kind="python"), keys[0]))
        check("the matching key verifies it", mkstore.row_signature_verifies(row, keys[0]))
        check("another key does not", not mkstore.row_signature_verifies(row, keys[1]))
        for field in mkstore.SIGNED_FIELDS:
            tampered = dict(row, **{field: ([*row[field], "x"] if isinstance(row[field], list) else f"{row[field]}x")})
            check(f"changing {field} breaks the sig", not mkstore.row_signature_verifies(tampered, keys[0]))
        check("the url is not covered", mkstore.row_signature_verifies(dict(row, url="apps/other.json"), keys[0]))

        out = Path(scratch) / "store"
        mkstore.build(out)
        hidden = out / mkstore.SLUG
        listing = json.loads((hidden / "apps.json").read_text())
        python_row = listing["apps"][0]
        native = dict(python_row, kind="wasm")
        native["sig"] = mkstore.sign_row(native, keys[0])
        previous = os.environ.get(plugc.SIGN_ENV)

        def verdict(entry, key):
            (hidden / "apps.json").write_text(json.dumps({"apps": [entry]}))
            os.environ.pop(plugc.SIGN_ENV, None)
            if key:
                os.environ[plugc.SIGN_ENV] = key
            try:
                mkstore.verify(out)
                return "accepted"
            except mkstore.Broken as broken:
                return str(broken)

        try:
            accepted = verdict(native, keys[0])
            check("verify() accepts a signed row given the key", accepted == "accepted", accepted)
            check("and checks only its shape without one", verdict(native, None) == "accepted")
            check("verify() refuses a row signed by another key", "does not verify" in verdict(native, keys[1]))
            check("verify() refuses a tampered version", "does not verify" in verdict(dict(native, version="2"), keys[0]))
            check("verify() refuses a sig of the wrong shape", "768 lowercase hex" in verdict(dict(native, sig="ab" * 10), None))
            check("verify() refuses an uppercase sig", "768 lowercase hex" in verdict(dict(native, sig=native["sig"].upper()), None))
        finally:
            os.environ.pop(plugc.SIGN_ENV, None)
            if previous is not None:
                os.environ[plugc.SIGN_ENV] = previous


def main():
    os.environ.pop(plugc.SIGN_ENV, None)   # a lab's own key would sign every fixture; the tests that sign bring a throwaway one
    for fn in (test_the_channel_names_what_the_image_says,
               test_a_dev_board_gets_the_dev_image,
               test_an_image_of_another_set_is_refused,
               test_a_commit_that_only_touches_panel_moves_the_version,
               test_a_rebuild_with_another_build_configures_again,
               test_a_new_build_is_stamped_into_the_built_image,
               test_a_signed_build_not_above_the_published_one_is_refused,
               test_a_duplicate_plugin_id_or_capability_name_is_refused,
               test_a_shipped_set_without_lumilang_remote_is_refused,
               test_a_hardware_grant_is_compiled_and_shown,
               test_a_python_app_is_listed_as_pushed_and_experimental,
               test_an_app_requires_its_python,
               test_the_sonos_app_is_listed_with_its_network_grant,
               test_the_world_globe_is_offered_where_python_runs,
               test_python_host_reads_the_lead_plugc_writes,
               test_the_sailboat_is_offered_where_python_runs,
               test_a_psram_set_names_the_image_its_target_builds,
               test_an_esp32p4_channel_names_its_table_and_no_other_does,
               test_apps_json_is_bounded_and_matches_the_bundle_bytes,
               test_a_native_row_is_signed_and_verify_checks_it,
               test_the_development_channel_is_the_default_manifest,
               test_the_page_follow_address_is_served_and_accepted):
        print(f"{fn.__name__}:")
        fn()
    print()
    if failures:
        print(f"FAILED: {len(failures)}")
        for f in failures:
            print(f"  {f}")
        return 1
    print("ok - the store says what the image says, and files it under the set")
    return 0


if __name__ == "__main__":
    sys.exit(main())
