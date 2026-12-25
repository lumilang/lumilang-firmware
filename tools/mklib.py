#!/usr/bin/env python3
"""Publish immutable versioned files to the firmware site: the LumiLang library (FMT-5) and the virtual panel (WEB-18).

@req FMT-5
@req WEB-18

`lumilanglib build` writes a library's canonical text; its sha256 is what a document pins as `ha@1.2.0#<sha256>`
and lumilang-ha pins as LIB_HA_VERSION. It is served at <store>/lib/ha/<version>/ha-<version>.lib.json,
beside an index.json (version -> sha256, bytes, and "pinned" for a pin) keeping the last KEEP versions and every tools/lib-pins.json
pin (docs/architecture/component-library.md §6), the way virtual-panel/ is.

  mklib.py check <built.lib.json> <site|git-ref> <dir> [prev]   PR time, against the served site (https://.../) or a git ref
  mklib.py publish <file> <dir> <version> <name> [pins.json]   in place, into the tree the pages job publishes;
                                                               <name> may hold {v}, the version
  mklib.py readback <path> <version> <name>   after a publish, from outside with no token

A version's bytes never change, and a library's new version is above every published one.
"""
import hashlib
import json
import re
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

KEEP = 20


class Refused(Exception):
    pass


def digest(blob):
    return hashlib.sha256(blob).hexdigest()


def semver(v):
    """(major, minor, patch) of a version; build metadata and pre-release are ignored."""
    m = re.match(r"(\d+)\.(\d+)\.(\d+)", v)
    if not m:
        raise Refused(f"refused: {v!r} is not a semantic version")
    return tuple(int(x) for x in m.groups())


def reused(published, version, sha):
    if published and published != sha:
        raise Refused(f"refused: version {version} is already published with sha256 {published}, and these "
                      f"bytes are {sha}. A version names its bytes: bump library.json's version.")


def publish(src, root, version, name, pins=(), keep=KEEP, strict=True, named=()):
    """Put `src` at <root>/<version>/<name> and rewrite <root>/index.json, in place.

    Order is publish order and never changes: a new version is appended, a republished one stays where it is.
    Kept: the last `keep` in that order, `pins` (marked "pinned" in the index: a consumer may rely on them)
    and `named`. `strict`: other bytes at a published version refuse; otherwise the published bytes stay and a warning says so (a build that is not reproducible)."""
    root = Path(root)
    place(Path(src).read_bytes(), root / version / name.format(v=version), version, strict)
    rewrite_index(root, version, name, set(pins), keep, set(named))
    return version


def place(blob, dest, version, strict):
    """Write `blob` at `dest` unless a version is there; there with other bytes, refuse or (not strict) warn."""
    if not dest.is_file():
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(blob)
    elif digest(dest.read_bytes()) != digest(blob):
        if strict:
            reused(digest(dest.read_bytes()), version, digest(blob))
        print(f"::warning::{version} is already published with other bytes, which stay", file=sys.stderr)


def rewrite_index(root, version, name, pins, keep, named=frozenset()):
    """index.json in publish order, pruned to the last `keep` plus `pins` and `named`; a pin is marked "pinned"."""
    listed = root / "index.json"
    order = list(json.loads(listed.read_text())) if listed.is_file() else []
    have = {p.name for p in root.iterdir() if (p / name.format(v=p.name)).is_file()}
    order = [v for v in order if v in have]
    order += sorted(have - set(order) - {version}) + ([] if version in order else [version])
    kept = set(order[-keep:]) | pins | named | {version}
    for v in sorted(set(pins) - have):
        print(f"::warning::pinned {v} is not published", file=sys.stderr)
    for v in [v for v in order if v not in kept]:
        shutil.rmtree(root / v)
        print(f"{v}: pruned", file=sys.stderr)
    files = {v: root / v / name.format(v=v) for v in order if v in kept}
    index = {kept_version: {"sha256": digest(file.read_bytes()), "bytes": file.stat().st_size,
                            **({"pinned": True} if kept_version in pins else {})}
             for kept_version, file in files.items()}
    listed.write_text(json.dumps(index, indent=1) + "\n")


def git_show(ref, path):
    """The bytes of `path` at `ref`, or None when it is not there."""
    r = subprocess.run(["git", "show", f"{ref}:{path}"], capture_output=True)
    if r.returncode == 0:
        return r.stdout
    if b"does not exist" in r.stderr or b"exists on disk, but not in" in r.stderr:
        return None
    raise Refused(f"infra: git show {ref}:{path} failed: {r.stderr.decode(errors='replace').strip()}")


def published_file(source, path):
    """The bytes of `path` on the served site `source` (https://.../) or at git ref `source`, or None when it is not there."""
    if not source.startswith(("https://", "http://")):
        return git_show(source, path)
    try:
        return fetch(source + path)
    except (urllib.error.URLError, OSError) as problem:
        raise Refused(f"infra: reading {source}{path} failed: {problem}") from None


def check(built, ref, lib_dir, prev=None):
    """PR time, against the site or git ref `ref`: bytes unchanged at a published version, or a version above every
    published one; `prev` gets the highest published version of the same major, for lumilanglib check --against."""
    blob = Path(built).read_bytes()
    lib = json.loads(blob)
    name, version, sha = lib["lib"], lib["version"], digest(blob)
    raw = published_file(ref, f"{lib_dir}/index.json")
    index = json.loads(raw) if raw else {}
    if version in index:
        reused(index[version]["sha256"], version, sha)
        return f"{name}@{version}: already published, unchanged"
    top = max(index, key=semver, default=None)
    if top and semver(version) <= semver(top):
        raise Refused(f"refused: {name}@{version} is not above {top}, the highest published; bump library.json")
    same = [v for v in index if semver(v)[0] == semver(version)[0]]
    if not (prev and same):
        return f"{name}@{version}: new" + (f", a new major above {top}" if top else ", the first published")
    best = max(same, key=semver)
    old = published_file(ref, f"{lib_dir}/{best}/{name}-{best}.lib.json")
    if old is None:
        raise Refused(f"refused: {lib_dir}/index.json lists {best}, which {ref} does not hold")
    Path(prev).write_bytes(old)
    return f"{name}@{version}: new, checked against {best}"


def fetch(url):
    """Bytes at url, or None on a 404; any other failure raises."""
    try:
        with urllib.request.urlopen(url, timeout=30) as r:
            return r.read()
    except urllib.error.HTTPError as e:
        if e.code != 404:
            raise
    return None


def readback(base, path, ver, name, tries=30, pause=10):
    """Wait for the site to list `ver`, then refuse unless the served file is the one index.json names."""
    root = f"{base}{path.strip('/')}/"
    entry = None
    for attempt in range(tries):
        try:
            entry = json.loads(fetch(f"{root}index.json?{ver}.{attempt}") or b"{}").get(ver)
        except OSError as e:
            print(f"  attempt {attempt + 1}: {e}")
        if entry:
            break
        time.sleep(pause)
    if not entry:
        raise Refused(f"refused: {root}index.json does not list {ver} after {tries} tries")
    file = name.format(v=ver)
    blob = fetch(f"{root}{ver}/{file}?{entry['sha256'][:12]}") or b""
    if digest(blob) != entry["sha256"] or len(blob) != entry["bytes"]:
        raise Refused(f"refused: {root}{ver}/{file} is not the file index.json names")
    return f"{root}{ver}/{file}: {len(blob):,} B, sha256 {entry['sha256']}"


def main(verb, *args):
    if verb == "check":
        return check(*args)
    if verb == "publish":
        src, root, version, name, *pins = args
        pinned = json.loads(Path(pins[0]).read_text()) if pins and Path(pins[0]).is_file() else []
        return publish(src, root, version, name, pinned)
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from mkstore import ORIGIN
    return readback(ORIGIN, *args)


if __name__ == "__main__":
    if len(sys.argv) < 3 or sys.argv[1] not in ("check", "publish", "readback"):
        raise SystemExit(__doc__)
    try:
        print(main(*sys.argv[1:]))
    except Refused as e:
        raise SystemExit(str(e)) from None
