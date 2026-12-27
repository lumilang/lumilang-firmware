#!/usr/bin/env python3
"""The firmware's derived headers are not committed (but i2c_ranked.h, ranked from the catalogue lumilang-boards keeps), come out byte-identical whatever the environment, and a
write leaves an unchanged file alone. @req CI-42

    python3 tools/test_firmware_headers.py
"""
import json
import os
import subprocess
import sys
import tempfile

import firmware_headers
import i2c_priors

ROOT = firmware_headers.ROOT
DIGESTS = ("import hashlib, json, sys; sys.path.insert(0, sys.argv[1]); import firmware_headers, i2c_priors; "
           "headers = {**firmware_headers.headers(['panel', 'probe']), i2c_priors.HEADER: i2c_priors.header_text(i2c_priors.load_buses())}; "
           "print(json.dumps({str(path): hashlib.sha256(text.encode()).hexdigest() for path, text in headers.items()}))")
failures = []


def check(what, ok):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    if not ok:
        failures.append(what)


def digests(directory, **environment):
    """{path: sha256} of every header, computed in a fresh interpreter run from `directory`."""
    result = subprocess.run([sys.executable, "-c", DIGESTS, str(ROOT / "tools")], cwd=directory, env={**os.environ, **environment},
                            capture_output=True, text=True, check=True)
    return json.loads(result.stdout)


def main():
    headers = {**firmware_headers.headers(["panel", "probe"]), i2c_priors.HEADER: i2c_priors.header_text(i2c_priors.load_buses())}
    names = [str(path.relative_to(ROOT)) for path in headers if path != i2c_priors.HEADER]
    ranked = str(i2c_priors.HEADER.relative_to(ROOT))
    committed = subprocess.run(["git", "ls-files", "--error-unmatch", "--", ranked], cwd=ROOT, capture_output=True, text=True).returncode == 0
    check(f"{ranked} is committed", committed)
    tracked = subprocess.run(["git", "ls-files", "--", *names], cwd=ROOT, capture_output=True, text=True, check=True).stdout.split()
    check(f"none of the {len(names)} headers is committed {tracked}", not tracked)
    ignore = subprocess.run(["git", "check-ignore", "--", *names], cwd=ROOT, capture_output=True, text=True)
    ignored = ignore.stdout.split() if ignore.returncode == 0 else []   # 1: none ignored, 128: git failed
    check("git ignores every one", sorted(ignored) == sorted(names))
    check("no header names the checkout it was written in", not any(str(ROOT) in text for text in headers.values()))
    with tempfile.TemporaryDirectory() as directory:
        first = digests(ROOT)
        second = digests(directory, LC_ALL="C", PYTHONHASHSEED="12345", TZ="Asia/Tokyo")
    check("two runs in other directories, locales, time zones and hash seeds give the same bytes", first == second and len(first) == len(headers))
    firmware_headers.write(["panel", "probe"])
    i2c_priors.main(["header"])
    before = {path: path.stat().st_mtime_ns for path in headers}
    check("a second write changes nothing", not firmware_headers.write(["panel", "probe"]) and i2c_priors.main(["header"]) == 0)
    check("and keeps every mtime, so nothing recompiles", before == {path: path.stat().st_mtime_ns for path in headers})
    stale = next(iter(headers))
    stale.write_text("/* stale */\n")
    check(f"a stale {stale.name} is written again", firmware_headers.write(["panel"]) == [stale] and stale.read_text() == headers[stale])
    print(f"\n{len(failures)} failed" if failures else "\nall passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
