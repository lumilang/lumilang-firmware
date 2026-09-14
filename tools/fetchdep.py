#!/usr/bin/env python3
"""fetchdep - a third-party source tree, fetched at its pinned commit.

    python3 tools/fetchdep.py <pin.json>   print the patched tree's directory,
                                           fetching it first if not cached

A pin sits beside its consumer: {"url": ..., "commit": <40-hex sha>,
"patches": [<paths relative to the pin>]}. CMake builds read the same pin
through tools/fetchdep.cmake; this serves the tiers with no CMake, because
FetchContent_Declare refuses to run under `cmake -P`. The cache
($FETCHDEP_CACHE, default ~/.cache/fetchdep) is keyed on the commit and the
patches' bytes. Exit 0 printed a directory, 2 could not.

@req REG-7
"""
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PIN_CALL = re.compile(
    r"^\s*fetchdep\(\s*\$\{(?:HERE|CMAKE_CURRENT_LIST_DIR)\}/([^)\s]+)\s*\)", re.M)


class FetchError(Exception):
    pass


def _git(*args, cwd):
    r = subprocess.run(["git", *args], cwd=cwd, capture_output=True, text=True)
    if r.returncode:
        raise FetchError(f"git {' '.join(args)}: {r.stderr.strip()}")


def _read_pin(pin):
    """(url, commit, patch paths, sha256 over the patches' bytes)."""
    try:
        spec = json.loads(pin.read_text())
        url, commit = spec["url"], spec["commit"]
        patches = [pin.parent / p for p in spec.get("patches", [])]
        h = hashlib.sha256()
        for p in patches:
            h.update(p.read_bytes())
    except (OSError, ValueError, KeyError, TypeError) as e:
        raise FetchError(f"unreadable pin: {e!r}") from None
    if not isinstance(commit, str) or len(commit) != 40:
        raise FetchError(f"commit must be a full 40-hex sha, got {commit!r}")
    return url, commit, patches, h


def source_dir(pin):
    """The directory holding the pinned, patched tree; fetched if missing."""
    pin = Path(pin).resolve()
    url, commit, patches, h = _read_pin(pin)
    cache = Path(os.environ.get("FETCHDEP_CACHE",
                                Path.home() / ".cache" / "fetchdep"))
    dest = cache / f"{pin.stem}-{commit[:12]}-{h.hexdigest()[:12]}"
    if dest.is_dir():
        return dest

    cache.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix=f".{pin.stem}-", dir=cache))
    try:
        _git("init", "-q", cwd=tmp)
        try:
            _git("fetch", "-q", "--depth", "1", url, commit, cwd=tmp)
        except FetchError as e:
            raise FetchError(f"{e}\n(no egress to {url}?)") from None
        _git("checkout", "-q", "--detach", "FETCH_HEAD", cwd=tmp)
        for p in patches:
            _git("apply", str(p), cwd=tmp)
        shutil.rmtree(tmp / ".git")
        try:
            tmp.rename(dest)
        except OSError:
            if not dest.is_dir():   # not a concurrent fetch finishing first
                raise
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return dest


def expand_pins(cmake_text, here):
    """A CMakeLists.txt's text with each fetchdep() call's ${<name>_SOURCE_DIR}
    replaced by that pin's directory - what tools/fetchdep.cmake would set -
    for the Python readers of CMakeLists text. `here` is the file's directory."""
    for rel in PIN_CALL.findall(cmake_text):
        pin = Path(here).resolve() / rel
        cmake_text = cmake_text.replace("${%s_SOURCE_DIR}" % pin.stem,
                                        str(source_dir(pin)))
    return cmake_text


def main(argv):
    if argv[:1] in (["-h"], ["--help"]):
        print(__doc__)
        return 0
    if len(argv) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    try:
        print(source_dir(argv[0]))
    except (FetchError, OSError) as e:
        print(f"fetchdep: {argv[0]}: {e}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
