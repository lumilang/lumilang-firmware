#!/usr/bin/env python3
"""releasecheck - a release image carries no broker, no broker credential and no push receiver. @req DEV-14 @req DEV-13

    python3 tools/releasecheck.py check BUILD... [--secret-env NAME...] [--accounts ACL|github] [--expect-found]
    python3 tools/releasecheck.py served SITE [--secret-env NAME...] [--accounts ACL|github] [--dev-channel]
    python3 tools/releasecheck.py selftest

A release image takes its broker only from what the install page or the setup link writes into NVS. Each BUILD is an
ESP-IDF build directory (panel/sets/<chip>/<name>/build) and is refused when
  - its compile_commands.json defines a debug-broker or push-receiver macro (DEBUG_DEFINES),
  - its linker map holds a receiver function (RECEIVER_SECTIONS), or
  - a .bin under it holds a broker URI, the push receiver's topic, a development host, the name MQTT_DEBUG, an account
    of the broker ACL, or the value of an environment variable named by --secret-env (a secret, or the host of a URI held
    in one); a finding names the variable and the file, never the value.
`--expect-found` exits 1 unless every BUILD has a finding: CI runs it on the dev image to show the check can fail.
`served` reads a site as it is published (no defines or map left): it is refused when any file or folder is a dev build's
(a `-dev` name under firmware/, or a dev manifest; `--dev-channel` allows the dev-key-signed copies the dev channel serves),
when it holds no image, or when a .bin under it holds what `check` refuses in an image, or a broker scheme followed within
1 KB by a credential-shaped string. `--accounts github` reads the deployed ACL (ACCOUNTS_SOURCE) with $GH_TOKEN; an ACL
is read at check time and never printed or kept. When GitHub refuses the read over a request limit, it is asked again for
QUOTA_WAIT_SECONDS at most; a read that still fails, or fails for another reason, fails the check.
"""
import argparse
import contextlib
import email.message
import io
import json
import os
import re
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

DEBUG_DEFINES = ("PANEL_MQTT_OTA", "PANEL_MQTT_PLUG", "PANEL_MQTT_URI", "PANEL_MQTT_USER", "PANEL_MQTT_PASS",
                 "MQTT_LINK_URI", "MQTT_LINK_ID", "MQTT_LINK_PASS", "MQTT_LINK_BUILD_WINS")
# Functions only the push receivers' bodies define (the OTA and plugin push sources under PANEL_MQTT_OTA /
# PANEL_MQTT_PLUG); their #else stubs keep only the public panel_*_mqtt_* names.
RECEIVER_OBJECTS = ("panel_ota_mqtt.c.obj", "panel_plug_mqtt.c.obj")
RECEIVER_FUNCTIONS = ("approval_read", "approval_write", "image_ok", "write_bytes", "do_approve", "do_revoke", "do_begin",
                      "do_data", "do_end")
# A map line names an input section, and the object it came from on the same line or, for a long name, the next one.
MAP_SECTION = re.compile(r"^ \.(?:text|literal)\.([A-Za-z0-9_]+)(?:\s+0x[0-9a-f]+\s+0x[0-9a-f]+\s+(\S+))?", re.M)
# A host a broker URI names: [IPv6], a dotted name or address, or a name with its port. The 8-byte "mqtts://" a scheme
# compare leaves in rodata, unterminated and followed by whatever the linker put next, is none of these.
BROKER_URI = re.compile(rb"mqtts?://(?:\[[0-9A-Fa-f:.]+\]|[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)+|[A-Za-z0-9-]+:[0-9]{2,5})")
SHORTEST_SECRET = 4
# Strings only a development image holds: the push receiver's approval topic, the CI secrets' name, and hosts of the
# development network (a private network's names, cluster services, a GitHub Pages development site).
DEV_MARKERS = ((re.compile(rb"ota/approve"), "the push receiver's approval topic"),
               (re.compile(rb"MQTT_DEBUG"), "the name MQTT_DEBUG"),
               (re.compile(rb"[A-Za-z0-9-]+\.ts\.net|\.svc\.cluster\.local|[A-Za-z0-9-]+\.github\.io"), "a development host"),
               (re.compile(rb"(?<![0-9.])100\.(?:6[4-9]|[7-9][0-9]|1[01][0-9]|12[0-7])\.[0-9]{1,3}\.[0-9]{1,3}(?![0-9])"),
                "a private network address"))
LIMIT_HEADERS = ("Retry-After", "X-RateLimit-Limit", "X-RateLimit-Remaining", "X-RateLimit-Reset", "X-RateLimit-Resource")
# The longest wait for GitHub's request limit. Every step that runs the check allows five minutes more (.github/workflows*).
QUOTA_WAIT_SECONDS = 20 * 60
ACCOUNTS_SOURCE = "https://api.github.com/repos/lumilang/private-infra/contents/base/mosquitto/acl"


def defines(build):
    """Every -D name the build's compile commands pass."""
    commands = build / "compile_commands.json"
    if not commands.is_file():
        return None
    names = set()
    for entry in json.loads(commands.read_text()):
        names.update(re.findall(r"(?:^|[\s\"'])-D([A-Za-z_][A-Za-z0-9_]*)", entry.get("command") or " ".join(entry.get("arguments", []))))
    return names


def secret_needles(names):
    """(variable name, bytes) for each named variable's value, and the host of a URI held in one; for an http(s) URI with a
    path, its host and path instead: a dev site may share its host with the release site under another path."""
    needles = []
    for name in names:
        value = os.environ.get(name, "")
        if len(value) >= SHORTEST_SECRET:
            needles.append((name, value.encode()))
            uri = re.match(r"([a-z]+)://(?:[^@/]*@)?(\[[^\]]+\]|[^:/]+)(:\d+)?(/[^?#]*)?", value)
            if uri and uri.group(1) in ("http", "https") and (uri.group(4) or "/").strip("/"):
                needles.append((name + " (its host and path)", (uri.group(2) + (uri.group(3) or "") + uri.group(4).rstrip("/")).encode()))
            elif uri and len(uri.group(2)) >= SHORTEST_SECRET:
                needles.append((name + " (its host)", uri.group(2).encode()))
    return needles


def receiver_functions(map_text):
    """The receiver-only functions a linker map places, by the object each came from."""
    hits = set()
    for match in MAP_SECTION.finditer(map_text):
        source = match.group(2) or map_text[match.end():].split("\n", 2)[1].split()[-1:]
        source = source if isinstance(source, str) else (source[0] if source else "")
        if match.group(1) in RECEIVER_FUNCTIONS and source.rstrip(")").endswith(RECEIVER_OBJECTS):
            hits.add(match.group(1))
    return hits


def findings(build, needles, accounts=frozenset()):
    found = []
    names = defines(build)
    if names is None:
        found.append(f"{build}: no compile_commands.json, so the build's defines cannot be read")
    else:
        found += [f"{build}: compiled with -D{name}" for name in DEBUG_DEFINES if name in names]
    maps = sorted(build.glob("*.map"))
    if not maps:
        found.append(f"{build}: no linker map, so the receiver cannot be looked for")
    for map_file in maps:
        hits = sorted(receiver_functions(map_file.read_text(errors="replace")))
        if hits:
            found.append(f"{map_file}: links the push receiver ({', '.join(hits)})")
    images = sorted(path for path in build.rglob("*.bin") if path.is_file())
    found += [f"{build}: no .bin image under it"] if not images else image_findings(images, needles, accounts)
    if any(line.endswith("holds a broker URI") for line in found):
        found += [f"{hit}: an object that holds a broker URI" for hit in uri_objects(build)]
    return found


def shape(data):
    """Bytes with every letter as a, digit as 9 and any other unprintable byte as ~: where a match ends, never what it says."""
    return "".join("a" if chr(byte).isalpha() and byte < 128 else "9" if chr(byte).isdigit() else chr(byte) if 32 < byte < 127 else "~"
                   for byte in data).replace("aaaaa", "a+")


def uri_objects(build, most=8):
    """The objects and archives of a build whose bytes hold a broker URI: where it came from, by file name only."""
    hits = []
    for path in sorted(build.rglob("*")):
        match = path.suffix in (".obj", ".o", ".a") and path.is_file() and BROKER_URI.search(path.read_bytes())
        if match:
            data, scheme_end = path.read_bytes(), match.group(0).index(b"//") + 2
            hits.append(f"{path} (shape {match.group(0)[:scheme_end].decode()}{shape(data[match.start() + scheme_end:match.start() + 40])})")
            if len(hits) == most:
                break
    return hits


BROKER_SCHEME = re.compile(rb"mqtts?://")
# A printable run between two unprintable bytes: the strings an image holds.
IMAGE_STRING = re.compile(rb"[\x20-\x7e]{4,}")
CREDENTIAL_WINDOW = 1024


def credential_shaped(text):
    """A secret's shape: 12 to 64 characters of one token, with an upper and a lower case letter and a digit."""
    return (12 <= len(text) <= 64 and re.fullmatch(rb"[A-Za-z0-9_+=!@#$%^&*-]+", text) is not None
            and re.search(rb"[A-Z]", text) and re.search(rb"[a-z]", text) and re.search(rb"[0-9]", text))


def refusal(error):
    """What GitHub says with an error: (its message, the headers about its request limits as one text). Never the token."""
    headers = error.headers or {}
    try:
        message = str(json.loads(error.read() or b"{}").get("message", ""))[:160]
    except (AttributeError, OSError, ValueError):   # no body, a broken one, or no JSON object
        message = ""
    named = [f"{name}: {headers[name]}" for name in LIMIT_HEADERS if headers.get(name)]
    return re.sub(r"user ID \d+", "user ID", message), ", ".join(named) or "no limit headers"


def limit_pause(error, message, asked, now):
    """Seconds until the next try after a 403 or 429 that speaks of a request limit, None for any other error. `Retry-After` is
    kept; else the pauses grow from 15 s to two minutes and end at the reset GitHub names: it was seen refusing one read and
    answering the next long before that time (2026-12-26)."""
    headers = error.headers or {}
    if error.code not in (403, 429) or not (headers.get("Retry-After") or headers.get("X-RateLimit-Remaining") == "0"
                                            or "rate limit" in message.lower()):
        return None
    pause = min(120, 15 * 2 ** asked)
    try:
        if headers.get("Retry-After"):
            return max(pause, float(headers["Retry-After"]) + 5)
        until_reset = float(headers.get("X-RateLimit-Reset")) - now + 5
    except (TypeError, ValueError):   # a date, or no reset time
        return max(60, pause)
    return min(pause, until_reset) if until_reset > 15 else pause


def read_within_limit(request, read=None, sleep=time.sleep, now=time.time):
    """The answer to `request`. A used-up limit is waited out, QUOTA_WAIT_SECONDS in all, and asked again; what is refused after
    that, and every other error, is raised: an ACL that was not read never counts as one without accounts."""
    read = read or (lambda asked: urllib.request.urlopen(asked, timeout=30).read())
    deadline, tries = now() + QUOTA_WAIT_SECONDS, 0
    while True:
        try:
            return read(request)
        except urllib.error.HTTPError as error:
            message, limits = refusal(error)
            pause, left = limit_pause(error, message, tries, now()), deadline - now()
            print(f"releasecheck: GitHub refused the broker's account list: {error.code} {message!r} ({limits})", flush=True)
            if pause is None or left <= 0:
                raise
            pause, tries = min(pause, left), tries + 1
            print(f"releasecheck: a request limit: asking again in {pause:.0f} s", flush=True)
            sleep(pause)


def account_names(access_list):
    """The account names of a mosquitto ACL file (`user NAME` lines), or of the deployed one for `github`; only compared,
    never printed or written down."""
    if not access_list:
        return set()
    if access_list == "github":
        request = urllib.request.Request(ACCOUNTS_SOURCE, headers={"Accept": "application/vnd.github.raw",
                                                                   "Authorization": "Bearer " + os.environ["GH_TOKEN"]})
        text = read_within_limit(request).decode()
    else:
        text = Path(access_list).read_text()
    return {line.split()[1].encode() for line in text.splitlines() if len(line.split()) == 2 and line.split()[0] == "user"}


LONG_ACCOUNT = 8   # a name this long is no common word: it counts anywhere; a shorter one only beside a URI or a secret


def accounts_held(data, accounts):
    """How many ACL accounts the image holds as a whole string: a long name anywhere, a short one only within 1 KB of a broker
    URI or a credential-shaped string."""
    strings = [(text.start(), text.group(0)) for text in IMAGE_STRING.finditer(data)]
    anchors = [match.start() for match in BROKER_URI.finditer(data)] + [at for at, text in strings if credential_shaped(text.strip())]
    held = set()
    for at, text in strings:
        if text in accounts and (len(text) >= LONG_ACCOUNT or any(abs(at - anchor) <= CREDENTIAL_WINDOW for anchor in anchors)):
            held.add(text)
    return len(held)


def image_findings(images, needles, accounts=frozenset()):
    """A broker URI, a scheme with a secret behind it, an ACL account or a named value in any image's bytes; a finding names
    the file and the kind, never the value."""
    found = []
    for image in images:
        data = image.read_bytes()
        if BROKER_URI.search(data):
            found.append(f"{image}: holds a broker URI")
        for scheme in BROKER_SCHEME.finditer(data):
            window = data[scheme.end():scheme.end() + CREDENTIAL_WINDOW]
            if any(credential_shaped(text.group(0).strip()) for text in IMAGE_STRING.finditer(window)):
                found.append(f"{image}: a broker scheme at {scheme.start():#x} has a credential-shaped string within 1 KB")
                break
        found += [f"{image}: holds {what}" for pattern, what in DEV_MARKERS if pattern.search(data)]
        held = accounts_held(data, accounts)
        if held:
            found.append(f"{image}: holds {held} account name(s) of the broker ACL")
        found += [f"{image}: holds the value of {name}" for name, needle in needles if needle in data]
    return found


def served_findings(site, needles, accounts=frozenset(), dev_channel=False):
    """What a published site may not carry: a dev build's file (unless it is the dev channel), no image at all, or an image
    that names a broker."""
    found = [] if dev_channel else [
        f"{path}: a dev build's file" for path in sorted(site.rglob("*"))
        if path.name.endswith("-dev-manifest.json") or ("firmware" in path.relative_to(site).parts[:-1] and "-dev" in path.name)]
    images = sorted(path for path in site.rglob("*.bin") if path.is_file())
    return found + ([f"{site}: no .bin image under it"] if not images else image_findings(images, needles, accounts))


def served(site, secret_envs, access_list=None, dev_channel=False):
    unread = unread_secrets(secret_envs)
    if unread:
        print(f"REFUSED: {', '.join(unread)} is unset or shorter than {SHORTEST_SECRET} characters, so no image can be searched for it")
        return 1
    needles, accounts = secret_needles(secret_envs), account_names(access_list)
    if access_list and not accounts:
        print(f"REFUSED: {access_list} names no account, so the account check cannot run")
        return 1
    found = served_findings(Path(site), needles, accounts, dev_channel)
    for line in found:
        print("REFUSED: " + line)
    print(f"releasecheck: {site} served, {len(needles)} value(s) and {len(accounts)} account(s) looked for, " + ("refused" if found else "ok"))
    return 1 if found else 0


def unread_secrets(names):
    """The named variables this run holds no usable value of: their absence from an image would prove nothing."""
    return [name for name in names if len(os.environ.get(name, "")) < SHORTEST_SECRET]


def check(builds, secret_envs, expect_found, access_list=None):
    unread = unread_secrets(secret_envs)
    if unread:
        print(f"REFUSED: {', '.join(unread)} is unset or shorter than {SHORTEST_SECRET} characters, so no image can be searched for it")
        return 1
    needles, accounts = secret_needles(secret_envs), account_names(access_list)
    if access_list and not accounts:
        print(f"REFUSED: {access_list} names no account, so the account check cannot run")
        return 1
    print(f"releasecheck: {len(builds)} build(s), {len(needles)} secret value(s) and {len(accounts)} account(s) to look for")
    failed = False
    for build in map(Path, builds):
        found = findings(build, needles, accounts)
        for line in found:
            print(("expected: " if expect_found else "REFUSED: ") + line)
        if expect_found and not found:
            print(f"REFUSED: {build}: --expect-found, but nothing was found, so the check cannot be shown to fail")
        failed |= bool(found) != expect_found
    if not failed:
        print("releasecheck: ok")
    return 1 if failed else 0


def quota_cases():
    """The names of the request-limit cases read_within_limit() answers wrongly."""
    def refused(code, message="", **named):
        headers = email.message.Message()   # what urllib hands over: any case of a name finds it
        for name, value in named.items():
            headers[name.replace("_", "-")] = value
        return lambda: urllib.error.HTTPError("acl", code, "refused", headers, io.BytesIO(json.dumps({"message": message}).encode()))

    def run(*answers):
        """(the answer or the error's code, the pauses taken) of a read that meets `answers` in turn, the last one for good."""
        clock, pauses, left = [1000.0], [], list(answers)

        def read(_request):
            answer = left.pop(0) if len(left) > 1 else left[0]
            if callable(answer):
                raise answer()
            return answer

        def sleep(seconds):
            pauses.append(seconds)
            clock[0] += seconds
        try:
            with contextlib.redirect_stdout(said):
                return read_within_limit(None, read, sleep, lambda: clock[0]), pauses
        except urllib.error.HTTPError as error:
            return error.code, pauses

    said = io.StringIO()
    acl, no_calls = b"user x", {"x_ratelimit_remaining": "0"}
    far, near, past = (refused(403, **no_calls, x_ratelimit_reset=at) for at in ("9999999", "1035", "900"))
    message = refused(403, "API rate limit exceeded for user ID 12345678.", x_ratelimit_remaining="4253", x_ratelimit_reset="9999999")
    endless = run(far)
    cases = {
        "a used-up limit is asked again, each pause longer": run(far, far, far, far, far, acl) == (acl, [15, 30, 60, 120, 120]),
        "no pause goes past the reset": run(near, near, acl) == (acl, [15, 25]),
        "a reset time gone by does not hurry it": run(past, past, acl) == (acl, [15, 30]),
        "Retry-After is kept": run(refused(429, retry_after="400"), acl) == (acl, [405]),
        "a Retry-After of nothing does not hurry it": run(refused(429, retry_after="-9"), acl) == (acl, [15]),
        "a limit with no time is asked again after a minute": run(refused(403, **no_calls), acl) == (acl, [60]),
        "GitHub's message alone names a limit": run(refused(403, "You have exceeded a secondary rate limit."), acl) == (acl, [60]),
        "its message counts though calls are said to be left": run(message, acl) == (acl, [15]),
        "another 403 fails at once": run(refused(403, "Resource not accessible", x_ratelimit_remaining="4000", x_ratelimit_reset="1300"), acl) == (403, []),
        "a 403 that says nothing fails at once": run(lambda: urllib.error.HTTPError("acl", 403, "refused", None, None), acl) == (403, []),
        "another error fails at once": run(refused(500, "rate limit", **no_calls), acl) == (500, []),
        "a limit that lasts fails at the bound": endless[0] == 403 and sum(endless[1]) == QUOTA_WAIT_SECONDS,
        "a Retry-After past the bound fails at it": run(refused(429, retry_after="9999")) == (429, [QUOTA_WAIT_SECONDS]),
        "the log holds GitHub's words and headers": "403 'Resource not accessible' (X-RateLimit-Remaining: 4000" in said.getvalue()
                                                    and "12345678" not in said.getvalue(),
    }
    return [name for name, right in cases.items() if not right]


def selftest():
    """A clean build passes; each kind of finding fails it on its own."""
    secret = "stand-in-secret-0123"
    os.environ["RELEASECHECK_SELFTEST_SECRET"] = secret
    os.environ["RELEASECHECK_SELFTEST_URI"] = "mqtt://broker.example.test:1883"
    with tempfile.TemporaryDirectory() as scratch:
        def build(name, define="", map_text="", image=b"app"):
            directory = Path(scratch) / name
            directory.mkdir()
            command = f"cc -DESP_PLATFORM {define} -c panel.c"
            (directory / "compile_commands.json").write_text(json.dumps([{"command": command, "file": "panel.c"}]))
            (directory / "panel.map").write_text(map_text or " .text.panel_ota_mqtt_available\n  0x0 0x4 panel_ota_mqtt.c.obj\n")
            (directory / "panel.bin").write_bytes(image)
            return str(directory)
        os.environ["RELEASECHECK_SELFTEST_SITE"] = "https://site.example.test/firmware/cvsfl/"
        names = ["RELEASECHECK_SELFTEST_SECRET", "RELEASECHECK_SELFTEST_URI", "RELEASECHECK_SELFTEST_SITE"]
        cases = {
            "clean": (build("clean"), False),
            "define": (build("define", define="-DPANEL_MQTT_OTA=1"), True),
            "quoted define": (build("quoted", define='"-DPANEL_MQTT_PASS=\\"x\\""'), True),
            "receiver": (build("receiver", map_text=" .literal.approval_write\n                0x4200 0x8 esp-idf/main/libmain.a(panel_ota_mqtt.c.obj)\n"), True),
            "receiver, one line": (build("receiver1", map_text=" .text.do_begin 0x4200 0x80 esp-idf/main/libmain.a(panel_plug_mqtt.c.obj)\n"), True),
            "same name elsewhere": (build("elsewhere", map_text=" .text.do_begin 0x4200 0x80 esp-idf/main/libmain.a(other.c.obj)\n"), False),
            "uri": (build("uri", image=b"\0mqtts://198.51.100.4:8883\0"), True),
            "uri, name and port": (build("uriport", image=b"\0mqtt://core-mosquitto:1883\0"), True),
            "uri, ipv6": (build("uri6", image=b"\0mqtt://[2001:db8::1]:1883\0"), True),
            "scheme compare": (build("scheme", image=b"\0mqtts://a\x01\x02\x00\x00mqtt://\0"), False),
            "secret": (build("secret", image=b"\0" + secret.encode() + b"\0"), True),
            "host": (build("host", image=b"\0broker.example.test\0"), True),
            "receiver topic": (build("topic", image=b"\0disp/%s/dn/ota/approve\0"), True),
            "debug secret name": (build("debugname", image=b"\0MQTT_DEBUG_USER\0"), True),
            "private network host": (build("privatenet", image=b"\0https://lab.example1234" + b".ts" + b".net/x\0"), True),
            "cluster host": (build("cluster", image=b"\0mosquitto.dev.svc.cluster.local\0"), True),
            "old dev site": (build("devsite", image=b"\0https://maintainer.github.io/project/dev/\0"), True),
            "release site": (build("release", image=b"\0https://lumilang.ai/install/firmware/firmware.json\0"), False),
            "dev site's host, another path": (build("sitehost", image=b"\0https://site.example.test/install/firmware.json\0"), False),
            "dev site's path": (build("sitepath", image=b"\0https://site.example.test/firmware/cvsfl/firmware/firmware.json\0"), True),
            "dev site's path, no scheme": (build("sitebare", image=b"\0site.example.test/firmware/cvsfl\0"), True),
            "private network address": (build("privatenetip", image=b"\0mqtt broker 100.101.7.12\0"), True),
            "version, not an address": (build("version", image=b"\0v1.100.64.1.5\0esp-idf 5.100.70.1\0"), False),
        }
        wrong = [name for name, (path, should_find) in cases.items()
                 if bool(findings(Path(path), secret_needles(names))) != should_find]
        def site(name, files):
            directory = Path(scratch) / "site" / name
            for relative, data in files.items():
                (directory / relative).parent.mkdir(parents=True, exist_ok=True)
                (directory / relative).write_bytes(data)
            return directory
        clean = {"firmware/panel-esp32s3/panel.bin": b"app", "firmware/probe-esp32s3.bin": b"probe", "index.html": b"<p>"}
        sites = {
            "site clean": (site("clean", clean), False),
            "site dev file": (site("dev", {**clean, "firmware/panel-esp32s3-dev/panel.bin": b"app"}), True),
            "site dev manifest": (site("devmanifest", {**clean, "first-dev-manifest.json": b"{}"}), True),
            "site no image": (site("empty", {"index.html": b"<p>"}), True),
            "site receiver topic": (site("topic", {**clean, "firmware/panel-esp32s3/panel.bin": b"\0ota/approve\0"}), True),
            "site uri": (site("uri", {**clean, "firmware/probe-esp32s3.bin": b"\0mqtt://198.51.100.4\0"}), True),
            "site host": (site("host", {**clean, "firmware/panel-esp32s3/panel.bin": b"\0broker.example.test\0"}), True),
        }
        sites.update({
            "site scheme and secret": (site("cred", {**clean, "firmware/probe-esp32s3.bin": b"\0mqtts://\0\x01\x02k7Qm2xVb9LpZ\0"}), True),
            "site scheme and words": (site("words", {**clean, "firmware/probe-esp32s3.bin": b"\0mqtts://\0version 1.2\0https://x\0"}), False),
            "site account": (site("account", {**clean, "firmware/probe-esp32s3.bin": b"\0benchpanel\0"}), True),
            "site account inside a word": (site("inword", {**clean, "firmware/probe-esp32s3.bin": b"\0the benchpanels\0"}), False),
            "site short word alone": (site("shortword", {**clean, "firmware/probe-esp32s3.bin": b"\0relay\0" + b"\1" * 2048 + b"k7Qm2xVb9LpZ\0"}), False),
            "site short account by a secret": (site("shortsecret", {**clean, "firmware/probe-esp32s3.bin": b"\0relay\0\1\1k7Qm2xVb9LpZ\0"}), True),
        })
        access_list = Path(scratch) / "access_list"
        access_list.write_text("# accounts\nuser benchpanel\nuser relay\ntopic read disp/#\npattern write disp/%u/up/#\n")
        wrong += [name for name, (path, should_find) in sites.items()
                  if bool(served_findings(path, secret_needles(names), account_names(access_list))) != should_find]
        devsite = site("devchannel", {**clean, "firmware/panel-ota-esp32s3-dev.bin": b"app"})
        if served_findings(devsite, [], dev_channel=True) or not served_findings(devsite, []):
            wrong.append("a dev channel's -dev copy")
        if not served_findings(site("devplanted", {**clean, "firmware/panel-ota-esp32s3-dev.bin": b"\0ota/approve\0"}), [], dev_channel=True):
            wrong.append("a dev channel's -dev copy with the receiver")
        if not findings(Path(build("account", image=b"\0benchpanel\0")), [], account_names(access_list)):
            wrong.append("check: an ACL account in a build")
        uri = b"\0mqtt://198.51.100.4:1883\0\1relay\0"
        if accounts_held(uri, account_names(access_list)) != 1:
            wrong.append("short account by a broker URI")
        os.environ["RELEASECHECK_SELFTEST_EMPTY"] = ""
        if unread_secrets([*names, "RELEASECHECK_SELFTEST_EMPTY"]) != ["RELEASECHECK_SELFTEST_EMPTY"]:
            wrong.append("a named secret with no value")
        wrong += quota_cases()
        for name in wrong:
            print(f"selftest: case {name} answered wrongly")
        print("selftest: ok" if not wrong else "selftest: FAILED")
        return 1 if wrong else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    check_parser = commands.add_parser("check")
    check_parser.add_argument("builds", nargs="+")
    check_parser.add_argument("--secret-env", action="append", default=[])
    check_parser.add_argument("--expect-found", action="store_true")
    check_parser.add_argument("--accounts")
    served_parser = commands.add_parser("served")
    served_parser.add_argument("site")
    served_parser.add_argument("--secret-env", action="append", default=[])
    served_parser.add_argument("--accounts")
    served_parser.add_argument("--dev-channel", action="store_true")
    commands.add_parser("selftest")
    arguments = parser.parse_args()
    if arguments.command == "selftest":
        return selftest()
    if arguments.command == "served":
        return served(arguments.site, arguments.secret_env, arguments.accounts, arguments.dev_channel)
    return check(arguments.builds, arguments.secret_env, arguments.expect_found, arguments.accounts)


if __name__ == "__main__":
    sys.exit(main())
