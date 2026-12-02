#!/usr/bin/env python3
"""The public update channel of the dev Android app: put it on the site, refuse a login in it, read it back (APP-22).

@req APP-22

  android_channel.py assemble ARTIFACT_DIR SITE      panel-dev-public.apk and .json (mkapk.py --public) into SITE/<store>/android/dev
  android_channel.py check SITE                      refuse an APK under SITE that carries the broker login or names another folder
  android_channel.py readback [URL] --like FILE      wait for the served latest.json to equal FILE, then check what is served
  android_channel.py fresh [URL] [--days N]          refuse a served latest.json more than N days (default 2) older than HEAD's commit

The site is public although the repository is not, so the APK holds no assets/broker.txt (the build's login); an
installed app already copied that login into its private files, which an update keeps. The APK's name carries its
versionCode, so a cached copy under a new manifest cannot be served. Stdlib only.
"""
import argparse
import hashlib
import io
import json
import subprocess
import sys
import time
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mklib import fetch  # noqa: E402

CHANNEL = "android/dev"
APK_NAME = "panel-dev-public"
LOGIN_ASSET = "broker"


class Refused(Exception):
    pass


def problems_of(apk_bytes, folder_url=None):
    """What stops this APK from being published: a login asset, or an update URL that is not its own folder."""
    try:
        archive = zipfile.ZipFile(io.BytesIO(apk_bytes))
    except zipfile.BadZipFile:
        return ["not a zip"]
    names = archive.namelist()
    found = [f"{name} is the build's login" for name in names if LOGIN_ASSET in Path(name).name.lower()]
    if folder_url is not None:
        written = archive.read("assets/update.txt").decode().strip() if "assets/update.txt" in names else None
        if written is None or written.rstrip("/") != folder_url:
            found.append(f"assets/update.txt is {written!r}, not the folder it is published in")
    return found


def assemble(artifacts, site):
    from mkstore import ORIGIN, SLUG
    apk, manifest = Path(artifacts) / f"{APK_NAME}.apk", Path(artifacts) / f"{APK_NAME}.json"
    if not apk.is_file() or not manifest.is_file():
        raise Refused(f"refused: {artifacts} holds no {APK_NAME}.apk with its .json")
    channel_url = f"{ORIGIN}{CHANNEL}"
    data = apk.read_bytes()
    if bad := problems_of(data, channel_url):
        raise Refused(f"refused: {apk}: " + "; ".join(bad))
    made = json.loads(manifest.read_text())
    folder = Path(site) / SLUG / CHANNEL
    folder.mkdir(parents=True, exist_ok=True)
    name = f"panel-dev-{made['versionCode']}.apk"
    for old in folder.glob("panel-dev-*.apk"):
        old.unlink()
    (folder / name).write_bytes(data)
    served = {**made, "file": name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
    (folder / "latest.json").write_text(json.dumps(served, indent=1) + "\n")
    return f"{channel_url}/latest.json offers {name}, {len(data):,} B"


def check(site):
    from mkstore import ORIGIN, SLUG
    apks = sorted(Path(site).rglob("*.apk"))
    channel = Path(site) / SLUG / CHANNEL
    for apk in apks:
        bad = problems_of(apk.read_bytes(), f"{ORIGIN}{CHANNEL}" if apk.parent == channel else None)
        if bad:
            raise Refused(f"refused: {apk}: " + "; ".join(bad))
    if (channel / "latest.json").is_file():
        offered = json.loads((channel / "latest.json").read_text())
        data = (channel / offered["file"]).read_bytes() if (channel / offered["file"]).is_file() else b""
        if len(data) != offered["size"] or hashlib.sha256(data).hexdigest() != offered["sha256"]:
            raise Refused(f"refused: {channel / 'latest.json'} does not describe {offered['file']}")
    return f"{len(apks)} APK under {site}, none with the login"


def readback(url, like, tries=30, pause=10):
    wanted = json.loads(Path(like).read_text())
    served = None
    for attempt in range(tries):
        blob = fetch(f"{url}/latest.json")
        served = json.loads(blob) if blob else None
        if served == wanted:
            break
        print(f"  attempt {attempt + 1}: {url}/latest.json is {served and served.get('versionCode')}, want {wanted['versionCode']}")
        time.sleep(pause)
    else:
        raise Refused(f"refused: {url}/latest.json never served {wanted['versionCode']}")
    data = fetch(f"{url}/{served['file']}")
    if data is None or len(data) != served["size"] or hashlib.sha256(data).hexdigest() != served["sha256"]:
        raise Refused(f"refused: {url}/{served['file']} is not what latest.json says")
    if bad := problems_of(data, url):
        raise Refused("refused: the served APK: " + "; ".join(bad))
    return f"{url}: {served['file']} {served['size']:,} B, sha256 as latest.json says, no login"


def fresh(url, head_minutes, days):
    """The served versionCode is HEAD's commit time in minutes (mkapk.py), so a channel behind HEAD by days is stale."""
    blob = fetch(f"{url}/latest.json")
    served = json.loads(blob)["versionCode"] if blob else None
    if served is None:
        raise Refused(f"refused: {url}/latest.json is not served")
    behind = (head_minutes - served) / (24 * 60)
    if behind > days:
        raise Refused(f"refused: {url}/latest.json offers versionCode {served}, {behind:.1f} days behind HEAD's {head_minutes}; the limit is {days}")
    return f"{url}/latest.json offers versionCode {served}, {max(behind, 0):.1f} days behind HEAD (limit {days})"


def head_commit_minutes():
    return int(subprocess.run(["git", "-C", str(Path(__file__).resolve().parent), "log", "-1", "--format=%ct"],
                              check=True, capture_output=True, text=True).stdout) // 60


def main(arguments):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    verbs = parser.add_subparsers(dest="verb", required=True)
    assembled = verbs.add_parser("assemble")
    assembled.add_argument("artifacts")
    assembled.add_argument("site")
    verbs.add_parser("check").add_argument("site")
    read = verbs.add_parser("readback")
    read.add_argument("url", nargs="?")
    read.add_argument("--like", required=True)
    stale = verbs.add_parser("fresh")
    stale.add_argument("url", nargs="?")
    stale.add_argument("--days", type=float, default=2)
    chosen = parser.parse_args(arguments)
    if chosen.verb == "assemble":
        return assemble(chosen.artifacts, chosen.site)
    if chosen.verb == "check":
        return check(chosen.site)
    from mkstore import ORIGIN
    if chosen.verb == "fresh":
        return fresh(chosen.url or f"{ORIGIN}{CHANNEL}", head_commit_minutes(), chosen.days)
    return readback(chosen.url or f"{ORIGIN}{CHANNEL}", chosen.like)


if __name__ == "__main__":
    try:
        print(main(sys.argv[1:]))
    except Refused as why:
        raise SystemExit(str(why)) from None
