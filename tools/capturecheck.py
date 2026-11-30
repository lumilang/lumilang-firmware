#!/usr/bin/env python3
"""capturecheck - no unredacted device capture is committed. @req PLAB-9 BIZ-4

    python3 tools/capturecheck.py check      the tracked files of this tree and its initialised submodules
    python3 tools/capturecheck.py selftest   plant each kind of leak in a scratch repository and prove it is caught

1. Every directory under plugin/host/fixtures passes `.claude/skills/plugin/redact.py check`, and each image or binary
   file in it is listed with its sha256 under `stand_in_images` in recording.json: a cover shows what was playing.
2. No tracked file holds a device identity that is not redacted (a RINCON UUID, <MACAddress>, <serialNum>), a streaming
   account or track id, or an album art address.
3. No SOAP reply or UPnP device description is committed outside plugin/host/fixtures/<id>/, where rule 1 reads it.

A finding names the file and the kind, never the value: a CI log is a published place too.
"""
import argparse
import contextlib
import hashlib
import importlib.util
import io
import json
import re
import subprocess
import sys
from pathlib import Path

from vendorcheck import judge_cases

ROOT = Path(__file__).resolve().parent.parent
FIXTURES = "plugin/host/fixtures"
UUID = re.compile(r"RINCON_([0-9A-Fa-f]{12})")
ELEMENT = re.compile(r"(?:<|&lt;)(?:MACAddress|serialNum)(?:>|&gt;)((?:[0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2})")
STREAMING = re.compile(r"(?:spotify(?::|%3[Aa])track(?::|%3[Aa])([0-9A-Za-z]{22})|spotify(?::|%3[Aa])([0-9a-f]{32})"
                       r"|i\.scdn\.co/image/([0-9a-f]{40}))")
PROLOG = re.compile(r"\ufeff?\s*(?:<\?xml[^>]*\?>\s*)?(?:<!--.*?-->\s*)*", re.DOTALL)
REPLY = re.compile(r"<(?:[\w-]+:)?Envelope\b|<root[^>]*urn:schemas-upnp-org:device-1-0")
# A superset of what rules 2 and 3 can match, so git picks the files worth reading.
CANDIDATES = r"RINCON_|MACAddress|serialNum|spotify|i\.scdn\.co|Envelope|schemas-upnp-org:device-1-0"
IMAGES = {".bmp", ".gif", ".jpeg", ".jpg", ".png", ".webp"}


def redactor():
    module_specification = importlib.util.spec_from_file_location("redact", ROOT / ".claude/skills/plugin/redact.py")
    module = importlib.util.module_from_spec(module_specification)
    module_specification.loader.exec_module(module)
    return module


def git_names(root, *arguments, none_found=0):
    """The NUL-separated names a git command lists; a command that cannot answer raises, so it is never read as clean."""
    result = subprocess.run(["git", "-C", str(root), *arguments], capture_output=True)
    if result.returncode not in (0, none_found):
        raise RuntimeError(f"git {arguments[0]} in {root}: {result.stderr.decode(errors='replace').strip()}")
    return [name for name in result.stdout.decode(errors="surrogateescape").split("\0") if name]


def in_fixture_directory(name):
    return name.startswith(FIXTURES + "/") and name.count("/") > FIXTURES.count("/") + 1


def text_findings(redact, name, text, fixtures_allowed):
    """Rules 2 and 3 for one file."""
    found = []
    identities = [match.group(1) for pattern in (UUID, ELEMENT) for match in pattern.finditer(text)]
    if any(not redact.REDACTED_MAC_TAIL.match(redact.norm_mac(identity)) for identity in identities):
        found.append(f"{name}: a device identity that is not redacted")
    if any(next(group for group in match.groups() if group).strip("0") for match in STREAMING.finditer(text)):
        found.append(f"{name}: a streaming account, track or album art id")
    if not (fixtures_allowed and in_fixture_directory(name)) and REPLY.match(text, PROLOG.match(text).end()):
        found.append(f"{name}: a device reply outside {FIXTURES}/<id>/")
    return found


def recording_findings(redact, root):
    """Rule 1 for each fixture directory."""
    tracked = [name for name in git_names(root, "ls-files", "-z", "--", FIXTURES) if in_fixture_directory(name)]
    found = []
    for directory in sorted({name.rsplit("/", 1)[0] for name in tracked}):
        path = root / directory
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                refused = redact.check_one(path)
            manifest = path / "recording.json"
            declared = json.loads(manifest.read_text()).get("stand_in_images", {}) if manifest.exists() else {}
        except (OSError, ValueError, KeyError, TypeError, AttributeError) as error:
            found.append(f"{directory}: could not be checked ({type(error).__name__})")
            continue
        if refused:
            found.append(f"{directory}: redact.py check refuses it (run `redact.py check {directory}` to see why)")
        for file in sorted(item for item in path.iterdir() if item.is_file()):
            data = file.read_bytes()
            picture = file.suffix.lower() in IMAGES or data.decode("utf-8", errors="ignore").encode() != data
            if picture and declared.get(file.name) != hashlib.sha256(data).hexdigest():
                found.append(f"{directory}/{file.name}: not the stand-in image recording.json declares")
    return found


def findings(root, redact):
    """Every finding in `root` and its initialised submodules."""
    if not git_names(root, "ls-files", "-z"):
        raise RuntimeError(f"no tracked file in {root}")
    found = recording_findings(redact, root)
    modules = root / ".gitmodules"
    paths = re.findall(r"^\s*path\s*=\s*(\S+)", modules.read_text(), re.MULTILINE) if modules.exists() else []
    for directory in (root, *(root / path for path in paths if (root / path / ".git").exists())):
        # git grep exits 1 when nothing matches.
        for name in git_names(directory, "grep", "-z", "-I", "-l", "-E", CANDIDATES, none_found=1):
            if (directory / name).is_symlink():
                continue
            text = (directory / name).read_text(encoding="utf-8", errors="replace")
            shown = name if directory == root else f"{directory.name}/{name}"
            found += text_findings(redact, shown, text, directory == root)
    return found


def check(root):
    try:
        found = findings(root, redactor())
    except (OSError, RuntimeError) as error:
        print(f"capturecheck: cannot check: {error}", file=sys.stderr)
        return 2
    for finding in found:
        print(finding)
    print(f"capturecheck: {len(found)} finding(s)" if found else "capturecheck: no unredacted capture is committed")
    return 1 if found else 0


def cases():
    """(what, {path: content}, "clean" | "finding"), each finding one that only its own rule can see. The planted values
    are put together here, so this file holds none."""
    made_up, zeroed = "0A1B2C" + "3D4E5F", "0A1B2C" + "000001"
    serial = "-".join(made_up[at:at + 2] for at in range(0, 12, 2)) + ":B"
    reply = "<s:Envelope><CurrentZoneName>Study</CurrentZoneName></s:Envelope>"
    description = '<?xml version="1.0"?>\n<root xmlns="urn:schemas-upnp-org:device-1-0"></root>'
    synthetic = {"recording": 1, "recorded_from": None}
    declared = json.dumps(dict(synthetic, stand_in_images={"cover.jpg": hashlib.sha256(b"drawn").hexdigest()}))
    manifest, cover = FIXTURES + "/pictures/recording.json", FIXTURES + "/pictures/cover.jpg"
    return (
        ("a redacted UUID in a document", {"notes.md": f"RINCON_{zeroed}01400\n"}, "clean"),
        ("a UUID of a real shape in a comment", {"a.c": f"/* RINCON_{made_up}01400 */\n"}, "finding"),
        ("a serial of a real shape in a document", {"a.md": f"<serialNum>{serial}</serialNum>\n"}, "finding"),
        ("a streaming account id", {"a.md": "spotify:" + "ab" * 16 + "\n"}, "finding"),
        ("a zeroed account id", {"a.md": "spotify:" + "0" * 32 + "\n"}, "clean"),
        ("a reply holding only a room name, outside the root", {"plugin/test/fixtures/x/a.xml": reply}, "finding"),
        ("a device description outside the root", {"captures/d.xml": description}, "finding"),
        ("a reply loose in the fixture root", {FIXTURES + "/a.xml": reply}, "finding"),
        ("a capture directory without rules or manifest", {FIXTURES + "/x/a.xml": reply}, "finding"),
        ("a declared stand-in image", {manifest: declared, cover: "drawn"}, "clean"),
        ("an image nobody declared", {manifest: json.dumps(synthetic), cover: "drawn"}, "finding"),
        ("an image put back over its stand-in", {manifest: declared, cover: "photographed"}, "finding"),
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("check", "selftest"))
    if parser.parse_args().command == "check":
        return check(ROOT)
    redact = redactor()
    return judge_cases(cases(), lambda root: findings(root, redact), "capturecheck-", RuntimeError, "cannot ask")


if __name__ == "__main__":
    sys.exit(main())
